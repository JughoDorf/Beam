#include "setup.h"
#include <cassert>
#include <iostream>
using namespace beam::easytier;
int main() {
  const std::vector<SetupNode> nodes {
    {"tcp://slow.example:11010", true, 150}, {"udp://unknown.example:11010", true, 0},
    {"udp://dead.example:11010", false, 1}, {"udp://fast.example:11010", true, 12},
    {"udp://fast.example:11010", true, 25}, {"tcp://backup.example:11010", true, 30},
    {"udp://invalid.example:11010", true, std::numeric_limits<double>::quiet_NaN()}
  };
  assert(ranked_nodes(nodes) == "udp://fast.example:11010 tcp://backup.example:11010 tcp://slow.example:11010");
  assert(ranked_nodes({nodes[1], nodes[6], nodes[3]}) == "udp://fast.example:11010 udp://unknown.example:11010 udp://invalid.example:11010");
  // An ID host keeps every reachable node; still no duplicates or dead nodes.
  assert(ranked_nodes(nodes, 8) == "udp://fast.example:11010 tcp://backup.example:11010 tcp://slow.example:11010 "
                                   "udp://unknown.example:11010 udp://invalid.example:11010");
  SetupProgress progress {SetupPhase::checking, {}, {}};
  SetupInput input; input.checking = true; input.nodes = nodes;
  assert(advance_setup(progress, input) == SetupAction::none && progress.selected.empty() && progress.busy());
  input.checking = false;
  assert(advance_setup(progress, input) == SetupAction::configure_start && progress.phase == SetupPhase::starting);
  const auto chosen = progress.selected;
  assert(advance_setup(progress, input) == SetupAction::none && progress.busy() && progress.selected == chosen);
  input.ready = true;
  assert(advance_setup(progress, input) == SetupAction::none && progress.phase == SetupPhase::ready && !progress.busy());
  input.cancelled = true;
  assert(advance_setup(progress, input) == SetupAction::none && progress.phase == SetupPhase::ready);
  for (const auto phase : {SetupPhase::checking, SetupPhase::starting}) {
    progress = {phase, {}, {}}; input = {}; input.cancelled = true; input.ready = true; input.nodes = nodes;
    assert(advance_setup(progress, input) == SetupAction::none && progress.phase == SetupPhase::cancelled && progress.error.empty());
    progress = {phase, {}, {}}; input = {}; input.timed_out = true;
    assert(advance_setup(progress, input) == SetupAction::none && progress.phase == SetupPhase::failed && !progress.error.empty());
  }
  progress = {SetupPhase::checking, {}, {}}; input = {}; input.nodes = {{"udp://dead.example:1", false, 1}};
  assert(advance_setup(progress, input) == SetupAction::none && progress.phase == SetupPhase::failed && progress.selected.empty());
  progress = {SetupPhase::checking, {}, {}}; input = {}; input.probe_failed = true; input.nodes = nodes;
  assert(advance_setup(progress, input) == SetupAction::none && progress.phase == SetupPhase::failed && progress.selected.empty());
  progress = {SetupPhase::starting, {}, chosen}; input = {}; input.runtime_failed = true;
  assert(advance_setup(progress, input) == SetupAction::none && progress.phase == SetupPhase::failed && progress.selected == chosen);
  std::cout << "EasyTier node ranking, complete probe, one-shot startup, cancellation and failure checks passed\n";
}
