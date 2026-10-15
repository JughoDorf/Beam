#include "src/beam/audio_exclusion.h"
#include "src/beam/audio_route.h"
#include "src/beam/process_audio_version.h"
#include <cstdio>
#include <cstdlib>
#include <iostream>
using namespace beam::audio_exclusion;

// Plain checks that stay active in release builds (assert would vanish under /DNDEBUG).
static void require(bool ok, const char *what) {
  if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); }
}

int main() {
  require(!beam::process_audio_version::eligible(6, 7601), "Windows 7 is not native-loopback eligible");
  require(!beam::process_audio_version::eligible(10, 18363), "Windows 10 1909 uses split devices");
  for (auto build : {19041u, 19042u, 19043u, 19044u, 19045u, 20348u, 22000u, 26100u})
    require(beam::process_audio_version::eligible(10, build), "updated Windows 10 and Windows 11 eligible");
  for (const auto *name : {"", "Beam.exe", "Discord.exe", "Telegram.exe", "My Chat.exe"}) require(valid(name), name);
  for (const auto *name : {"exe", ".exe", "app", "../App.exe", "C:\\App.exe", "App.exe\nfoo=bar", "App;exe.exe", " App.exe",
                           "C#App.exe", "App.exe ", "App\t.exe"})
    require(!valid(name), "invalid name rejected");
  require(!valid(std::string(129, 'x') + ".exe"), "length limit");
  require(!valid(std::string("App\0.exe", 8)) && !valid("App\x01.exe"), "control characters");

  std::vector<process> p {{1, 0, 1, "explorer.exe"}, {2, 1, 2, "Discord.exe"},
    {3, 2, 3, "discord.exe"}, {4, 3, 4, "Discord.exe"}, {5, 2, 5, "helper.exe"}};
  require(roots(p, "DISCORD.EXE").size() == 1 && roots(p, "discord.exe")[0].id == 2, "one Discord tree");
  require(roots(p, "Beam.exe").empty(), "absent app");
  require(in_tree(p, p[1], 4) && in_tree(p, p[1], 5) && !in_tree(p, p[1], 1), "descendants belong to the tree");
  const auto none = [] { return std::vector<std::uint32_t> {}; };
  require(choose(p, "Discord.exe", {}, none) == choice {2, 2, false}, "single tree chosen without audio query");
  require(choose(p, "Beam.exe", {}, none) == choice {}, "absent app keeps the original capture");

  // Two independent instances: the one with an audio session (directly or via a child) is excluded.
  p.push_back({6, 1, 6, "Discord.exe"});
  p.push_back({7, 6, 7, "renderer.exe"});
  require(roots(p, "Discord.exe").size() == 2, "independent instances are separate roots");
  int queries = 0;
  const auto child_plays = [&] { ++queries; return std::vector<std::uint32_t> {7}; };
  require(choose(p, "Discord.exe", {}, child_plays) == choice {6, 6, false} && queries == 1, "sounding instance chosen");
  require(choose(p, "Discord.exe", {}, [] { return std::vector<std::uint32_t> {5}; }) == choice {2, 2, false},
          "a helper child marks its root as sounding");
  require(choose(p, "Discord.exe", {}, [] { return std::vector<std::uint32_t> {4, 7}; }).blocked,
          "two sounding instances pause audio instead of leaking one");
  require(choose(p, "Discord.exe", {6, 6, false}, none) == choice {6, 6, false}, "silent instances keep the current target");
  require(choose(p, "Discord.exe", {9, 9, false}, none) == choice {2, 2, false}, "stale target replaced");
  require(choose(p, "Discord.exe", {}, [] { return std::vector<std::uint32_t> {1}; }) == choice {2, 2, false},
          "an unrelated parent's sound does not count");

  // Reused parent IDs must not merge an old independent process into a new tree.
  p = {{7, 8, 10, "Beam.exe"}, {8, 1, 20, "Beam.exe"}};
  require(roots(p, "Beam.exe").size() == 2, "reused parent ID");
  require(!in_tree(p, p[1], 7), "a younger 'parent' is not an ancestor");
  p = {{9, 9, 10, "Beam.exe"}};
  require(roots(p, "Beam.exe").size() == 1 && in_tree(p, p[0], 9), "self-parented process");
  p = {{10, 1, 0, "Beam.exe"}};
  require(choose(p, "Beam.exe", {}, none).blocked, "unknown creation time is never trusted");
  using beam::audio_route::status;
  const char *device = "{0.0.0.00000000}.{11111111-2222-3333-4444-555555555555}";
  require(beam::audio_route::valid_device(device) && !beam::audio_route::valid_device("Speakers"), "exact endpoint ID");
  require(!beam::audio_route::valid_device(std::string(device) + "\nstream_audio = false"), "route config injection rejected");
  p = {{1, 0, 1, "explorer.exe"}, {2, 1, 2, "Beam.exe"}, {3, 2, 3, "helper.exe"}, {4, 1, 4, "Beam.exe"}};
  require(beam::audio_route::classify(p, "Beam.exe", {1}) == status::ready, "unrelated game session remains audible");
  require(beam::audio_route::classify(p, "Beam.exe", {3}) == status::application_on_capture, "child on capture endpoint blocked");
  require(beam::audio_route::classify(p, "Beam.exe", {4}) == status::application_on_capture, "all independent instances checked");
  require(beam::audio_route::classify(p, "Discord.exe", {1, 2}) == status::ready, "absent excluded application permits original audio");
  p[1].created = 0;
  require(beam::audio_route::classify(p, "Beam.exe", {}) == status::unavailable, "unknown identity never enables routed capture");
  std::cout << "AUDIO EXCLUSION POLICY PASS\n";
}
