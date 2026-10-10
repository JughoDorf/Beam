/** @file Audio exclusion selection; one executable tree, never a shared launcher. */
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace beam::audio_exclusion {
  inline std::string normalize(std::string_view name) {
    std::string result(name);
    for (auto &c : result) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return result;
  }

  /** Accept an executable basename only, not a path, command or config fragment ('#' starts a config comment). */
  inline bool valid(std::string_view name) {
    if (name.empty()) return true;
    const auto lower = normalize(name);
    return name.size() > 4 && name.size() <= 128 && lower.ends_with(".exe") &&
      std::all_of(name.begin(), name.end(), [](unsigned char c) { return c >= 32 && c != 127; }) &&
      name.find_first_of("/\\\r\n\t:;=\"<>|*?#") == std::string_view::npos &&
      name.front() != ' ' && name.back() != ' ';
  }

  struct process {
    std::uint32_t id, parent;
    std::uint64_t created;
    std::string executable;
  };

  /** A null result means no matching app; >1 means independent instances, not one tree. */
  inline std::vector<process> roots(const std::vector<process> &snapshot, std::string_view executable) {
    const auto wanted = normalize(executable);
    std::vector<process> result;
    for (const auto &p : snapshot) {
      if (normalize(p.executable) != wanted) continue;
      const bool child = std::any_of(snapshot.begin(), snapshot.end(), [&](const auto &parent) {
        return parent.id == p.parent && parent.id != p.id && parent.created < p.created &&
          normalize(parent.executable) == wanted;
      });
      if (!child) result.push_back(p);
    }
    return result;
  }

  /** True when @p id is @p root or one of its descendants (parents must be older, so reused IDs never link). */
  inline bool in_tree(const std::vector<process> &snapshot, const process &root, std::uint32_t id) {
    for (int depth = 0; depth < 64; ++depth) {
      const auto it = std::find_if(snapshot.begin(), snapshot.end(), [&](const auto &p) { return p.id == id; });
      if (it == snapshot.end()) return false;
      if (it->id == root.id) return it->created == root.created;
      const auto parent = std::find_if(snapshot.begin(), snapshot.end(), [&](const auto &p) { return p.id == it->parent; });
      if (parent == snapshot.end() || parent->id == it->id || parent->created >= it->created) return false;
      id = parent->id;
    }
    return false;
  }

  /** What the capture should exclude now. */
  struct choice {
    std::uint32_t id = 0;  ///< Root process to exclude; 0 when the application is not running.
    std::uint64_t created = 0;  ///< Creation time of @ref id, guards against reused process IDs.
    bool blocked = false;  ///< Several instances play audio at once: no single tree can be excluded.

    bool operator==(const choice &) const = default;
  };

  /**
   * Choose the one process tree to exclude. Several independent instances are allowed while at most
   * one of them has an audio session; @p audible (the IDs of processes with audio sessions) is only
   * queried in that case. The current target is kept when it is still valid, so idle instances do not
   * restart the capture.
   */
  template <class Audible>
  choice choose(const std::vector<process> &snapshot, std::string_view executable, const choice &current, Audible &&audible) {
    const auto found = roots(snapshot, executable);
    if (found.empty()) return {};
    if (std::any_of(found.begin(), found.end(), [](const auto &p) { return p.created == 0; })) return {0, 0, true};
    if (found.size() == 1) return {found.front().id, found.front().created, false};
    const std::vector<std::uint32_t> playing = audible();
    std::vector<process> sounding;
    for (const auto &root : found)
      if (std::any_of(playing.begin(), playing.end(), [&](auto id) { return in_tree(snapshot, root, id); }))
        sounding.push_back(root);
    if (sounding.size() > 1) return {0, 0, true};
    if (sounding.size() == 1) return {sounding.front().id, sounding.front().created, false};
    const auto kept = std::find_if(found.begin(), found.end(), [&](const auto &p) {
      return p.id == current.id && p.created == current.created;
    });
    const auto &target = kept != found.end() ? *kept : found.front();
    return {target.id, target.created, false};
  }
}
