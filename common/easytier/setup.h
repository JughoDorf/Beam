#pragma once
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace beam::easytier {
struct SetupNode { std::string uri; bool reachable = false; double latency_ms = 0; };
// Reachable nodes, fastest first. An invitation carries up to three; an ID network has no
// invitation, so its host keeps every reachable common node a client may also try.
inline std::string ranked_nodes(std::vector<SetupNode> nodes, size_t limit = 3) {
  const auto latency = [](const SetupNode &node) {
    return std::isfinite(node.latency_ms) && node.latency_ms > 0 ? node.latency_ms : std::numeric_limits<double>::infinity();
  };
  std::stable_sort(nodes.begin(), nodes.end(), [&](const auto &a, const auto &b) { return latency(a) < latency(b); });
  std::string result;
  std::vector<std::string> chosen;
  for (const auto &node : nodes) {
    if (!node.reachable || std::find(chosen.begin(), chosen.end(), node.uri) != chosen.end()) continue;
    if (chosen.size() == limit) break;
    chosen.push_back(node.uri);
    if (!result.empty()) result += ' ';
    result += node.uri;
  }
  return result;
}
enum class SetupPhase { idle, checking, starting, ready, cancelled, failed };
enum class SetupAction { none, configure_start };
struct SetupProgress {
  SetupPhase phase = SetupPhase::idle;
  std::string error, selected;
  bool busy() const { return phase == SetupPhase::checking || phase == SetupPhase::starting; }
};
struct SetupInput {
  bool cancelled = false, checking = false, probe_failed = false, ready = false, runtime_failed = false, timed_out = false;
  std::vector<SetupNode> nodes;
  size_t node_limit = 3;
};
inline SetupAction advance_setup(SetupProgress &progress, const SetupInput &input) {
  if (!progress.busy()) return SetupAction::none;
  if (input.cancelled) { progress.phase = SetupPhase::cancelled; progress.error.clear(); return SetupAction::none; }
  if (progress.phase == SetupPhase::checking) {
    if (input.probe_failed || input.timed_out) {
      progress.phase = SetupPhase::failed;
      progress.error = "Не удалось проверить узлы. Проверьте интернет и установку модуля, затем повторите.";
    } else if (!input.checking) {
      progress.selected = ranked_nodes(input.nodes, input.node_limit);
      if (progress.selected.empty()) {
        progress.phase = SetupPhase::failed;
        progress.error = "Доступные узлы не найдены. Проверьте интернет и повторите либо укажите свою ноду в дополнительных настройках.";
      } else {
        progress.phase = SetupPhase::starting;
        return SetupAction::configure_start;
      }
    }
  } else if (input.ready) {
    progress.phase = SetupPhase::ready;
  } else if (input.runtime_failed || input.timed_out) {
    progress.phase = SetupPhase::failed;
    progress.error = "Сеть не запустилась. Проверьте модуль EasyTier и разрешение на создание адаптера, затем повторите.";
  }
  return SetupAction::none;
}
inline const char *setup_phase_name(SetupPhase phase) {
  switch (phase) {
    case SetupPhase::checking: return "checking";
    case SetupPhase::starting: return "starting";
    case SetupPhase::ready: return "ready";
    case SetupPhase::cancelled: return "cancelled";
    case SetupPhase::failed: return "failed";
    default: return "idle";
  }
}
}
