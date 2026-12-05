#pragma once

#include <algorithm>
#include <display_device/windows/settings_manager.h>
#include <display_device/windows/settings_utils.h>
#include <display_device/windows/win_api_layer_interface.h>
#include <display_device/windows/win_api_utils.h>

#include "display_state_rust.h"

namespace beam::display_state {
  class CheckpointSettings final: public ::display_device::SettingsManager {
  public:
    CheckpointSettings(std::shared_ptr<::display_device::WinDisplayDeviceInterface> device,
      std::shared_ptr<::display_device::WinApiLayerInterface> api,
      std::shared_ptr<::display_device::AudioContextInterface> audio,
      const std::filesystem::path &filepath, ::display_device::WinWorkarounds workarounds):
        SettingsManager(std::move(device), std::move(audio),
          std::make_unique<::display_device::PersistentState>(std::make_shared<File>(filepath)), workarounds),
        api_(std::move(api)),
        checkpoint_path_(pending_path(filepath)),
        checkpoint_file_(std::make_shared<File>(checkpoint_path_)),
        snapshot_(checkpoint_file_) {}

    void begin_app() { headless_settings_.reset(); }

    bool before_virtual_display() {
      const auto topology = m_dd_api->getCurrentTopology();
      if (topology.empty()) {
        const auto active = api_->queryDisplayConfig(::display_device::QueryType::Active);
        if (active) {
          if (!active->m_paths.empty()) return false;
        } else {
          const auto available = api_->queryDisplayConfig(::display_device::QueryType::All);
          if (!available || std::ranges::any_of(available->m_paths, ::display_device::win_utils::isActive)) return false;
        }
        if (!snapshot_.getState() && !checkpoint_available()) return false;
        // A temporary monitor is the only usable target. Keep its temporary
        // changes in memory without replacing any earlier physical baseline.
        headless_settings_ = std::make_unique<SettingsManager>(m_dd_api, nullptr,
          std::make_unique<::display_device::PersistentState>(nullptr), m_workarounds);
        return true;
      }
      if (m_persistence_state->getState() || snapshot_.getState()) {
        return revertSettings() == RevertResult::Ok && checkpoint(m_dd_api->getCurrentTopology());
      }
      return checkpoint(topology);
    }

    ApplyResult applySettings(const ::display_device::SingleDisplayConfiguration &config) override {
      if (headless_settings_) return headless_settings_->applySettings(config);
      if (!snapshot_.getState()) {
        if (!m_dd_api->isApiAccessAvailable()) return ApplyResult::ApiTemporarilyUnavailable;
        const auto previous = SettingsManager::revertSettings();
        if (previous == RevertResult::ApiTemporarilyUnavailable) return ApplyResult::ApiTemporarilyUnavailable;
        if (previous != RevertResult::Ok || !checkpoint(m_dd_api->getCurrentTopology())) {
          DD_LOG(error) << "Beam: could not secure the display state before applying settings";
          return ApplyResult::PersistenceSaveFailed;
        }
      }
      return SettingsManager::applySettings(config);
    }

    RevertResult revertSettings() override {
      if (headless_settings_) {
        const auto temporary = headless_settings_->revertSettings();
        if (temporary != RevertResult::Ok) return temporary;
        headless_settings_.reset();
      }
      if (const auto &baseline = snapshot_.getState(); baseline && m_dd_api->getCurrentTopology().empty()) {
        const auto activated = reactivate(baseline->m_initial.m_topology);
        if (activated != RevertResult::Ok) return activated;
      }
      const auto result = SettingsManager::revertSettings();
      if (!snapshot_.getState() || result == RevertResult::ApiTemporarilyUnavailable) return result;

      // The library updates its journal while restoring. Keep the durable baseline
      // intact until both restoration and removal of the regular state succeed.
      auto working = std::make_unique<::display_device::PersistentState>(nullptr);
      if (!working->persistState(snapshot_.getState())) return RevertResult::PersistenceSaveFailed;
      SettingsManager recovery(m_dd_api, nullptr, std::move(working), m_workarounds);
      const auto restored = recovery.revertSettings();
      if (restored != RevertResult::Ok) return restored;
      if (result != RevertResult::Ok && !SettingsManager::resetPersistence()) return RevertResult::PersistenceSaveFailed;
      return snapshot_.persistState(std::nullopt) ? RevertResult::Ok : RevertResult::PersistenceSaveFailed;
    }

    bool resetPersistence() override {
      headless_settings_.reset();
      if (!SettingsManager::resetPersistence()) return false;
      return snapshot_.getState() ? snapshot_.persistState(std::nullopt) : checkpoint_file_->clear();
    }

  private:
    RevertResult reactivate(const ::display_device::ActiveTopology &topology) {
      namespace paths = ::display_device::win_utils;
      if (!m_dd_api->isTopologyValid(topology)) return RevertResult::TopologyIsInvalid;
      const auto available = api_->queryDisplayConfig(::display_device::QueryType::All);
      if (!available || std::ranges::any_of(available->m_paths, paths::isActive)) {
        // Windows could not confirm an empty desktop, or an output appeared
        // during enumeration. Retry through normal restoration.
        return RevertResult::ApiTemporarilyUnavailable;
      }
      const auto sources = paths::collectSourceDataForMatchingPaths(*api_, available->m_paths);
      const auto restored = paths::makePathsForNewTopology(topology, sources, available->m_paths);
      if (restored.empty()) return RevertResult::TopologyIsInvalid;

      LONG result = api_->setDisplayConfig(restored, {},
        SDC_APPLY | SDC_TOPOLOGY_SUPPLIED | SDC_ALLOW_PATH_ORDER_CHANGES | SDC_VIRTUAL_MODE_AWARE);
      if (result == ERROR_GEN_FAILURE || result == ERROR_BAD_CONFIGURATION) {
        result = api_->setDisplayConfig(restored, {},
          SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_VIRTUAL_MODE_AWARE);
      }
      if (result == ERROR_ACCESS_DENIED) return RevertResult::ApiTemporarilyUnavailable;
      if (result != ERROR_SUCCESS) {
        DD_LOG(warning) << "Beam: could not reactivate the saved displays: " << api_->getErrorString(result);
        return RevertResult::SwitchingTopologyFailed;
      }
      if (!m_dd_api->isTopologyTheSame(m_dd_api->getCurrentTopology(), topology)) {
        return RevertResult::SwitchingTopologyFailed;
      }
      DD_LOG(info) << "Beam: reactivated the saved displays for recovery";
      return RevertResult::Ok;
    }

    static std::filesystem::path pending_path(std::filesystem::path path) {
      path += ".pending";
      return path;
    }

    bool checkpoint_available() const {
      // An existing file with no cached state could not be read or decoded.
      std::error_code error;
      if (!std::filesystem::exists(checkpoint_path_, error) && !error) return true;
      DD_LOG(error) << "Beam: an unreadable display recovery checkpoint was left intact";
      return false;
    }

    bool checkpoint(const ::display_device::ActiveTopology &topology) {
      if (!checkpoint_available() || !m_dd_api->isTopologyValid(topology)) return false;
      ::display_device::SingleDisplayConfigState baseline;
      baseline.m_initial.m_topology = topology;
      baseline.m_modified.m_topology = topology;
      const auto active = ::display_device::win_utils::flattenTopology(topology);
      const auto devices = m_dd_api->enumAvailableDevices();
      for (const auto &device : devices) {
        if (!device.m_info) continue;
        if (!active.contains(device.m_device_id)) return false;
        baseline.m_modified.m_original_hdr_states.emplace(device.m_device_id, device.m_info->m_hdr_state);
        if (device.m_info->m_primary) baseline.m_initial.m_primary_devices.insert(device.m_device_id);
      }
      if (baseline.m_initial.m_primary_devices.empty() ||
          baseline.m_modified.m_original_hdr_states.size() != active.size()) return false;
      baseline.m_modified.m_original_primary_device = *baseline.m_initial.m_primary_devices.begin();
      baseline.m_modified.m_original_modes = m_dd_api->getCurrentDisplayModes(active);
      if (baseline.m_modified.m_original_modes.size() != active.size() ||
          !m_dd_api->isTopologyTheSame(topology, m_dd_api->getCurrentTopology())) return false;
      if (!snapshot_.persistState(baseline)) return false;
      DD_LOG(debug) << "Beam: display recovery checkpoint saved before applying settings";
      return true;
    }

    std::shared_ptr<::display_device::WinApiLayerInterface> api_;
    const std::filesystem::path checkpoint_path_;
    std::shared_ptr<File> checkpoint_file_;
    ::display_device::PersistentState snapshot_;
    std::unique_ptr<SettingsManager> headless_settings_;
  };
}
