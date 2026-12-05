#include <windows.h>
#include <iostream>
#include <set>
#include <utility>
#include <vector>
#include <setupapi.h>
#include <initguid.h>
#include <combaseapi.h>
#include <thread>
#ifndef BEAM_RUST_HOST
#include <array>
#include <condition_variable>
#include <limits>
#include <mutex>
#endif

#include <wrl/client.h>
#include <dxgi.h>
#include <dxgi1_6.h>
#include <display_device/windows/win_api_layer.h>
#include <display_device/windows/win_api_utils.h>

#include "virtual_display.h"
#include "src/beam/virtual_display_rust.h"

using namespace SUDOVDA;

namespace VDISPLAY {
namespace {
	namespace bridge = beam::virtual_display;

	int open_driver(bridge::Opened* opened) noexcept {
		const auto handle = OpenDevice(&SUVDA_INTERFACE_GUID);
		if (!handle || handle == INVALID_HANDLE_VALUE) {
			return int(DRIVER_STATUS::FAILED);
		}
		if (!CheckProtocolCompatible(handle)) {
			printf("[SUDOVDA] SUDOVDA protocol not compatible with driver!\n");
			CloseHandle(handle);
			return int(DRIVER_STATUS::VERSION_INCOMPATIBLE);
		}
		VIRTUAL_DISPLAY_GET_WATCHDOG_OUT watchdog {};
		if (!GetWatchdogTimeout(handle, watchdog)) {
			CloseHandle(handle);
			return int(DRIVER_STATUS::WATCHDOG_FAILED);
		}
		printf("[SUDOVDA] Watchdog: Timeout %u, Countdown %u\n", watchdog.Timeout, watchdog.Countdown);
		*opened = {reinterpret_cast<std::uintptr_t>(handle), std::uint64_t(watchdog.Timeout) * 1000 / 3};
		return int(DRIVER_STATUS::OK);
	}

#ifdef BEAM_RUST_HOST
	template <class Action>
	bool with_driver(Action action) {
		return bridge::beam_vdisplay_with_handle(&action, [](void* context, std::uintptr_t handle) noexcept {
			try {
				return (*static_cast<Action*>(context))(reinterpret_cast<HANDLE>(handle));
			} catch (...) {
				return false;
			}
		});
	}
#else
	std::mutex driver_mutex;
	std::chrono::steady_clock::time_point next_open;
	HANDLE driver_handle = nullptr;
	DRIVER_STATUS driver_status = DRIVER_STATUS::UNKNOWN;
	bool driver_stopped = false;
	std::jthread watchdog_worker;

	void close_driver() {
		if (driver_handle) {
			CloseHandle(driver_handle);
			driver_handle = nullptr;
		}
	}

	template <class Action>
	bool with_driver(Action action) {
		std::lock_guard lock {driver_mutex};
		return driver_handle && action(driver_handle);
	}
#endif
}

DRIVER_STATUS driverStatus() {
#ifdef BEAM_RUST_HOST
	return static_cast<DRIVER_STATUS>(bridge::beam_vdisplay_status());
#else
	std::lock_guard lock {driver_mutex};
	return driver_status;
#endif
}

DRIVER_STATUS ensureDriver() {
#ifdef BEAM_RUST_HOST
	static constexpr bridge::Operations ops {
		.open = open_driver,
		.ping = [](std::uintptr_t handle) noexcept { return PingDriver(reinterpret_cast<HANDLE>(handle)); },
		.close = [](std::uintptr_t handle) noexcept { CloseHandle(reinterpret_cast<HANDLE>(handle)); },
	};
	return static_cast<DRIVER_STATUS>(bridge::beam_vdisplay_ensure(&ops));
#else
	std::lock_guard lock {driver_mutex};
	if (driver_stopped || driver_handle || std::chrono::steady_clock::now() < next_open) return driver_status;
	bridge::Opened opened {};
	driver_status = static_cast<DRIVER_STATUS>(open_driver(&opened));
	if (driver_status != DRIVER_STATUS::OK) {
		next_open = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		return driver_status;
	}
	driver_handle = reinterpret_cast<HANDLE>(opened.handle);
	if (opened.watchdog_ms) {
		try {
			const int initial_failures = PingDriver(driver_handle) ? 0 : 1;
			watchdog_worker = std::jthread([period = std::chrono::milliseconds(opened.watchdog_ms), initial_failures](std::stop_token stop) {
				std::condition_variable_any wake;
				std::unique_lock lock {driver_mutex};
				int failures = initial_failures;
				while (!stop.stop_requested() && driver_handle) {
					wake.wait_for(lock, stop, period, [] { return false; });
					if (stop.stop_requested() || !driver_handle) return;
					failures = PingDriver(driver_handle) ? 0 : failures + 1;
					if (failures >= 4) {
						close_driver();
						driver_status = DRIVER_STATUS::WATCHDOG_FAILED;
						return;
					}
				}
			});
		} catch (...) {
			close_driver();
			driver_status = DRIVER_STATUS::WATCHDOG_FAILED;
			next_open = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		}
	}
	return driver_status;
#endif
}

void shutdownDriver() {
#ifdef BEAM_RUST_HOST
	bridge::beam_vdisplay_shutdown();
#else
	std::jthread worker;
	{
		std::lock_guard lock {driver_mutex};
		driver_stopped = true;
		close_driver();
		driver_status = DRIVER_STATUS::UNKNOWN;
		worker = std::move(watchdog_worker);
	}
#endif
}

bool setRenderAdapterByName(const std::wstring& adapterName) {
	Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
	if (!SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
		return false;
	}

	Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
	DXGI_ADAPTER_DESC desc;
	int i = 0;
	while (SUCCEEDED(factory->EnumAdapters(i, &adapter))) {
		i += 1;

		if (!SUCCEEDED(adapter->GetDesc(&desc))) {
			continue;
		}

		if (std::wstring_view(desc.Description) != adapterName) {
			continue;
		}

		if (with_driver([&](HANDLE handle) { return SetRenderAdapter(handle, desc.AdapterLuid); })) {
			return true;
		}
	}

	return false;
}

namespace {
	bool same_adapter(const LUID& left, const LUID& right) {
		return left.LowPart == right.LowPart && left.HighPart == right.HighPart;
	}

	auto find_target(auto& paths, const VIRTUAL_DISPLAY_ADD_OUT& target) {
		return std::find_if(paths.begin(), paths.end(), [&](const auto& path) {
			return path.targetInfo.id == target.TargetId && same_adapter(path.targetInfo.adapterId, target.AdapterLuid);
		});
	}

	bool plan_layout(const bridge::DisplayRect& original, bridge::DisplayRect& requested,
	                 std::vector<bridge::DisplayRect> others, bool isolated) {
#ifdef BEAM_RUST_HOST
		return bridge::beam_vdisplay_layout(&original, &requested, others.data(), others.size(), isolated);
#else
		const auto edges = [](const bridge::DisplayRect& screen) {
			const std::int64_t x = screen.x, y = screen.y;
			return std::array {x, y, x + screen.width, y + screen.height};
		};
		if (isolated && (original.x || original.y) && !others.empty()) {
			const auto anchor = std::max_element(others.begin(), others.end(), [&](const auto& l, const auto& r) {
				const auto left = edges(l), right = edges(r);
				return std::pair {left[2], left[3]} < std::pair {right[2], right[3]};
			});
			const auto position = edges(*anchor);
			if (position[2] > std::numeric_limits<std::int32_t>::max() || position[3] - 1 > std::numeric_limits<std::int32_t>::max()) return false;
			requested.x = static_cast<std::int32_t>(position[2]);
			requested.y = static_cast<std::int32_t>(position[3] - 1);
		}
		if (requested == original || others.empty()) return true;
		const auto [left, top, right, bottom] = edges(requested);
		for (const auto& screen : others) {
			const auto [x, y, r, b] = edges(screen);
			if (std::max(left, x) < std::min(right, r) && std::max(top, y) < std::min(bottom, b)) return false;
		}
		std::vector connected {requested};
		for (std::size_t i = 0; i < connected.size(); ++i) {
			const auto [l, t, r, b] = edges(connected[i]);
			std::erase_if(others, [&](const auto& screen) {
				const auto [x, y, right, bottom] = edges(screen);
				const bool neighbors = ((r == x || right == l) && std::max(t, y) < std::min(b, bottom)) ||
				                       ((b == y || bottom == t) && std::max(l, x) < std::min(r, right));
				if (neighbors) connected.push_back(screen);
				return neighbors;
			});
		}
		return others.empty();
#endif
	}

	void remove_display(const GUID* guid) noexcept {
		if (ensureDriver() == DRIVER_STATUS::OK &&
		    with_driver([&](HANDLE handle) { return RemoveVirtualDisplay(handle, *guid); })) {
			printf("[SUDOVDA] Virtual Display removed successfully\n");
		} else {
			printf("[SUDOVDA] Virtual Display removal failed\n");
		}
	}

	struct MonitorRequest {
		const char* serial;
		const char* name;
		uint32_t width;
		uint32_t height;
		uint32_t fps;
		const GUID& guid;
		std::wstring& display_name;
		VIRTUAL_DISPLAY_ADD_OUT& added;
	};

	bool add_display(void* context) noexcept {
		const auto result = with_driver([&](HANDLE handle) {
			auto& request = *static_cast<MonitorRequest*>(context);
			return AddVirtualDisplay(handle, request.width, request.height, request.fps,
			                         request.guid, request.name, request.serial, request.added);
		});
		if (!result) printf("[SUDOVDA] Failed to add virtual display.\n");
		return result;
	}

	bool resolve_display(void* context) noexcept {
		try {
			auto& request = *static_cast<MonitorRequest*>(context);
			const auto devices = display_device::WinApiLayer {}.queryDisplayConfig(display_device::QueryType::Active);
			if (!devices) return false;
			const auto &paths = devices->m_paths;
			const auto found = find_target(paths, request.added);
			if (found == paths.end()) return false;
			DISPLAYCONFIG_SOURCE_DEVICE_NAME source {};
			source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
			source.header.size = sizeof(source);
			source.header.adapterId = found->sourceInfo.adapterId;
			source.header.id = found->sourceInfo.id;
			if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) return false;
			request.display_name = source.viewGdiDeviceName;
			return !request.display_name.empty();
		} catch (...) {
			return false;
		}
	}
}

struct monitor_t {
	std::wstring name;
	VIRTUAL_DISPLAY_ADD_OUT target {};
#ifdef BEAM_RUST_HOST
	bridge::DisplayLease* lease = nullptr;
	~monitor_t() { bridge::beam_vdisplay_remove(lease); }
#else
	GUID guid {};
	bool added = false;
	~monitor_t() { if (added) remove_display(&guid); }
#endif
};

void release_monitor_t::operator()(monitor_t* monitor) const noexcept {
	delete monitor;
}

const std::wstring& displayName(const monitor_t& monitor) {
	return monitor.name;
}

LONG configureMonitor(const monitor_t& monitor, uint32_t width, uint32_t height, uint32_t refresh_millihz, bool isolated) {
	const bool set_mode = width && height && refresh_millihz;
	if (!set_mode && !isolated) return ERROR_SUCCESS;
	display_device::WinApiLayer api;
	auto devices = api.queryDisplayConfig(display_device::QueryType::Active);
	if (!devices) return ERROR_DEVICE_NOT_CONNECTED;
	auto& [paths, modes] = *devices;
	const auto found = find_target(paths, monitor.target);
	if (found == paths.end()) return ERROR_DEVICE_NOT_CONNECTED;
	namespace win = display_device::win_utils;
	const auto index = win::getSourceIndex(*found, modes);
	auto* source = win::getSourceMode(index, modes);
	if (!source || !source->width || !source->height) return ERROR_INVALID_DATA;

	std::vector<bridge::DisplayRect> others;
	std::set<UINT32> sources;
	for (auto path = paths.begin(); path != paths.end(); ++path) {
		if (path == found) continue;
		const auto other_index = win::getSourceIndex(*path, modes);
		if (other_index == index || (path->sourceInfo.id == found->sourceInfo.id &&
		    same_adapter(path->sourceInfo.adapterId, found->sourceInfo.adapterId))) return ERROR_NOT_SUPPORTED;
		const auto* other = win::getSourceMode(other_index, modes);
		if (!other || !other->width || !other->height) return ERROR_INVALID_DATA;
		if (sources.insert(*other_index).second) {
			others.push_back({other->position.x, other->position.y, other->width, other->height});
		}
	}
	const bridge::DisplayRect original {source->position.x, source->position.y, source->width, source->height};
	bridge::DisplayRect requested = original;
	if (set_mode) {
		requested.width = width;
		requested.height = height;
	}
	if (!plan_layout(original, requested, std::move(others), isolated)) return ERROR_INVALID_DATA;
	const auto rate = found->targetInfo.refreshRate;
	const bool refresh_changed = set_mode && (!rate.Denominator ||
		std::uint64_t(rate.Numerator) * 1000 != std::uint64_t(rate.Denominator) * refresh_millihz);
	if (requested == original && !refresh_changed) return ERROR_SUCCESS;

	source->position = {requested.x, requested.y};
	source->width = requested.width;
	source->height = requested.height;
	if (refresh_changed) found->targetInfo.refreshRate = {refresh_millihz, 1000};
	if (refresh_changed || requested.width != original.width || requested.height != original.height) {
		win::setTargetIndex(*found, std::nullopt);
		win::setDesktopIndex(*found, std::nullopt);
	}
	return api.setDisplayConfig(std::move(paths), std::move(modes),
	                            SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_VIRTUAL_MODE_AWARE);
}

monitor_ptr createVirtualDisplay(
	const char* s_client_uid,
	const char* s_client_name,
	uint32_t width,
	uint32_t height,
	uint32_t fps,
	const GUID& guid
) {
	monitor_ptr monitor {new monitor_t};
	MonitorRequest request {s_client_uid, s_client_name, width, height, fps, guid, monitor->name, monitor->target};
#ifdef BEAM_RUST_HOST
	static constexpr bridge::DisplayOperations operations {add_display, resolve_display, remove_display};
	monitor->lease = bridge::beam_vdisplay_create(&guid, &operations, &request);
	if (!monitor->lease) return {};
#else
	monitor->guid = guid;
	monitor->added = add_display(&request);
	if (!monitor->added) return {};
	for (const auto delay : {0, 20, 40, 80, 160, 320, 640}) {
		if (delay) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
		if (resolve_display(&request)) break;
	}
	if (monitor->name.empty()) return {};
#endif
	wprintf(L"[SUDOVDA] Virtual display added successfully: %ls\n", monitor->name.c_str());
	printf("[SUDOVDA] Configuration: W: %d, H: %d, FPS: %d\n", width, height, fps);
	return monitor;
}

} // namespace VDISPLAY
