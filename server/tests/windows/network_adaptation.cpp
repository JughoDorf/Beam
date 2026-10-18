#include "src/beam/network_adaptation.h"
#include <cstdio>
#include <cstdlib>
#include <thread>

using beam::network::controller_t;
using beam::network::sample_t;
static void require(bool ok, const char *reason) {
  if (!ok) { std::fprintf(stderr, "FAIL: %s\n", reason); std::exit(1); }
}
static sample_t good(int rtt = 10) { return {rtt, 60, 0, 1000, false}; }
static void cadence_cases() {
  using beam::network::cadence_controller_t;
  cadence_controller_t healthy(120), above_floor(120), sporadic(120), sparse(120), moderate(120);
  for (uint64_t t=0;t<300000;t+=1000) {
    healthy.update(120,0,true,t); above_floor.update(0,120,false,t);
    sporadic.update(t%5000==0?0:120,t%5000==0?120:0,true,t);
    sparse.update(0,7,true,t); moderate.update(90,30,true,t);
    require(healthy.limit()==0 && above_floor.limit()==0 && sporadic.limit()==0 && sparse.limit()==0 && moderate.limit()==0,
            "healthy, above-floor, isolated, sparse and moderate loss cannot limit FPS");
  }
  cadence_controller_t emergency(120);
  emergency.update(0,120,true,0);
  require(emergency.limit()==0,"one heavy loss observation cannot start the cadence fallback");
  emergency.update(0,120,true,300);
  require(emergency.limit()==0,"flooding cannot accelerate cadence decisions");
  emergency.update(0,120,true,1000);
  require(emergency.limit()==60,"two eligible floor observations start the emergency cap");
  for(uint64_t t=2000;t<20000;t+=1000) emergency.update(0,30,true,t);
  require(emergency.limit()==15,"persistent emergency has a bounded 15 FPS floor");
  for(uint64_t t=20000;t<30000;t+=1000) emergency.update(0,0,true,t);
  require(emergency.limit()==15,"idle windows are not recovery evidence");
  for(int fps:{1,5,15}) {
    cadence_controller_t low(fps);
    for(uint64_t t=0;t<20000;t+=1000)low.update(0,120,true,t);
    require(low.limit()==0,"fallback never raises or lowers an already low requested FPS");
  }
  cadence_controller_t probe(60);
  probe.update(0,60,true,0);probe.update(0,60,true,1000);
  require(probe.limit()==30,"60 FPS emergency starts at 30");
  for(uint64_t t=2000;t<=16000;t+=1000)probe.update(30,0,true,t);
  require(probe.limit()==36,"recovery probes one bounded FPS step after sustained health");
  probe.update(15,5,true,17000);
  require(probe.limit()==30,"a lossy recovery probe returns to the previous safe cadence");
  for(uint64_t t=18000;t<47000;t+=1000)probe.update(30,0,true,t);
  require(probe.limit()==30,"a failed probe postpones the next attempt");
  probe.update(30,0,true,47000);
  require(probe.limit()==36,"recovery resumes after the hold");
  probe.update(30,0,true,55000);
  require(probe.limit()==30,"feedback silence cannot certify an unverified FPS probe");
  for(uint64_t t=56000;t<180000;t+=1000)probe.update(30,0,true,t);
  require(probe.limit()==0,"sustained health restores the original admission path");

  beam::network::state_t state(14000,60,20,192,"cadence-test");state.backend=1;
  for(uint64_t t=0;t<=6000;t+=1000)state.feedback({1,0,60,0,true},t);
  require(state.frame_limit_fps>0 && state.budget_kbps==2000,"cadence waits until bitrate has reached its floor");
  for(uint64_t t=7000;t<180000;t+=1000) {
    const int before=state.frame_limit_fps;
    state.feedback(good(),t);
    if(before>0)require(state.budget_kbps==2000,"FPS and bitrate do not probe upward simultaneously");
  }
  require(state.frame_limit_fps==0 && state.budget_kbps>2000,"both controls recover in sequence");

  beam::network::frame_admission_t gate;
  for(uint64_t n=0;n<1000;n++)require(gate.ready(n,0),"disabled cadence always admits without a clock dependency");
  int admitted=0;
  for(uint64_t n=0;n<600;n++) {
    const auto now=n*1000000000ull/60;
    if(gate.ready(now,15)) {
      require(gate.ready(now,15),"pre-conversion and pre-encode checks do not consume the same deadline twice");
      gate.sent(now);admitted++;
    }
  }
  require(admitted>=149 && admitted<=151,"60 FPS raw input admits approximately 15 FPS with no frame queue");
  require(gate.ready(20000000000ull,15),"late capture can emit the newest image");
  gate.sent(20000000000ull);
  for(int i=0;i<100;i++)require(!gate.ready(20000000000ull,15),"late capture cannot accumulate a catch-up burst");
  require(gate.ready(20000000000ull,60),"a changed limit starts from the current frame");
  gate.sent(20000000000ull);
  require(gate.ready(20000000000ull,0) && gate.ready(20000000000ull,15),"disable and re-enable clear obsolete deadlines");
}
int main() {
  cadence_cases();
  controller_t stable(50000, 60), geographic(50000, 60), jitter(50000, 60), idle(50000, 60), cpu(50000, 60);
  for (uint64_t t = 0; t < 300000; t += 1000) {
    require(stable.update(good(), t) == 50000, "healthy link keeps requested image quality");
    require(geographic.update(good(190), t) == 50000, "high absolute RTT is not congestion");
    require(jitter.update(good(t % 13000 == 6000 ? 300 : 10), t) == 50000, "isolated jitter is ignored");
    require(idle.update({10, 0, 0, 0, true}, t) == 50000, "idle desktop cannot reduce quality");
    require(cpu.update({10, 60, 0, 35000, true}, t) == 50000, "slow decoder is not a network fault");
  }
  // Anonymized interval from the user's 120 FPS / 14 Mbps trace. This is
  // policy replay, not a simulation of the radio/network or proof of lower latency.
  controller_t recorded(14000,120);
  for (uint64_t t=0;t<121000;t+=1000) recorded.update({1,90,0,800,false},t);
  require(recorded.update({7,67,23,1168,false},121000)<14000,
          "recorded heavy frame loss reduces the budget even without a warning callback");
  controller_t blocked(50000, 60);
  for (uint64_t t=0;t<5000;t+=1000) blocked.update(good(), t);
  require(blocked.update({100, 1, 59, 1000, true},5000) < 50000, "almost no received frames still signals active congestion");
  controller_t startup_blackout(14000, 60), startup_jitter(14000, 60), startup_sparse(14000, 60);
  require(startup_blackout.update({0, 0, 60, 0, false}, 0) == 7000,
          "confirmed startup blackout must not wait through the ordinary warmup");
  require(startup_blackout.update({1, 0, 30, 0, true}, 300) == 7000,
          "startup emergency retains the minimum report interval");
  require(startup_blackout.update({1, 0, 30, 0, true}, 1000) == 3500,
          "pending early losses remain evidence during startup recovery");
  for (uint64_t t=0; t<4000; t+=1000) {
    require(startup_jitter.update({150, 45, 15, 0, true}, t) == 14000,
            "ordinary startup loss/RTT keeps the original warmup");
    require(startup_sparse.update({150, 0, 7, 0, true}, t) == 14000,
            "too few startup frames cannot cause an emergency quality cut");
  }
  controller_t resumed_blackout(14000, 60), resumed_jitter(14000, 60);
  for (uint64_t t=0; t<5000; t+=1000) {
    resumed_blackout.update(good(),t); resumed_jitter.update(good(),t);
  }
  require(resumed_blackout.update({1, 0, 60, 0, true}, 15000) == 7000,
          "a confirmed blackout after feedback silence must not restart a blind warmup");
  require(resumed_jitter.update({150, 45, 15, 0, true}, 15000) == 14000,
          "ordinary loss after feedback silence still rearms warmup");
  controller_t blackout(14000, 60);
  for (uint64_t t=0;t<5000;t+=1000) blackout.update(good(), t);
  require(blackout.update({1, 0, 60, 0, true}, 5000) == 7000,
          "near-total observed frame loss needs emergency backoff");
  require(blackout.update({1, 0, 60, 0, true}, 6000) == 3500 &&
          blackout.update({1, 0, 60, 0, true}, 7000) == 2000,
          "blackout recovery must not wait four seconds per step or cross the quality floor");
  controller_t compressed(24000, 90);
  for (uint64_t t=0;t<6000;t+=1000) compressed.update(good(1), t);
  require(compressed.update({43, 40, 20, 1000, true}, 5500) == 24000,
          "an early report must retain the minimum decision interval");
  require(compressed.update(good(1), 6000) < 24000,
          "an acknowledged early loss window must survive until the next decision");
  controller_t loss(50000, 60);
  for (uint64_t t = 0; t < 5000; t += 1000) loss.update(good(), t);
  int reduced = loss.update({50, 45, 15, 1000, true}, 5000);
  require(reduced < 50000 && reduced >= 2000, "sustained/severe frame loss reduces load");
  require(loss.update({50, 45, 15, 1000, true}, 5000) == reduced, "duplicate feedback cannot cause another cut");
  require(loss.update({50, 45, 15, 1000, true}, 5200) == reduced, "request flooding cannot accelerate feedback");
  for (uint64_t t = 6000; t < 20000; t += 1000) loss.update({70, 20, 40, 1000, true}, t);
  const int low = loss.current();
  require(low >= 2000 && low < reduced, "congested link has a bounded floor");
  for (uint64_t t = 20000; t < 33000; t += 1000) require(loss.update(good(), t) == low, "recovery waits for sustained health");
  for (uint64_t t = 33000; t < 900000; t += 1000) {
    const auto next = loss.update(good(), t);require(next >= low && next <= 50000, "recovery stays inside user ceiling");
  }
  require(loss.current() == 50000, "good connection eventually restores chosen quality");
  controller_t route(50000, 60);
  for (uint64_t t = 0; t < 5000; t += 1000) route.update(good(), t);
  for (uint64_t t = 5000; t < 60000; t += 1000) route.update(good(80), t);
  require(route.current() >= 32500, "RTT-only route changes cannot collapse bitrate");
  const auto before = route.current();
  require(route.update({80, 30, 30, 1000, true}, 90000) == before, "stale feedback rearms warmup");
  for (uint64_t t=91000;t<300000;t+=1000) route.update(good(80),t);
  require(route.current()==50000,"a healthy longer route eventually relearns its base RTT and restores quality");
  controller_t uptime(50000,60);
  for(uint64_t t=1000000000000;t<1000000300000;t+=1000)
    require(uptime.update(good(),t)==50000,"large monotonic clock values preserve a healthy budget");
  for (int fec : {0, 20, 80, 90}) for (int audio : {192, 512, 2048}) for (int rate : {1000, 2000, 10000, 50000, 100000}) {
    const int encoded = beam::network::encoder_kbps(rate, fec, audio);
    require(encoded > 0 && encoded <= rate, "encoder budget accounts for audio/FEC without overflow");
  }
  beam::network::state_t state(50000, 60, 20, 512, "isolated-test");
  require(!state.feedback(good(), 0) && state.target_kbps == 0, "legacy/preparing sessions retain original encoder");
  state.backend = 1;
  std::thread a([&]{ for (int i=0;i<1000;++i) state.feedback(good(), i*1000); });
  std::thread b([&]{ for (int i=0;i<1000;++i) require(state.target_kbps.load() >= 0, "atomic target publication"); });
  a.join();b.join();
  require(state.target_kbps == beam::network::encoder_kbps(50000,20,512), "original budget retained on a good link");
  state.backend = -1;const int old=state.target_kbps;
  require(!state.feedback({500, 20, 40, 1, true}, 99999999) && state.target_kbps == old, "unsupported backend remains fixed");
  std::puts("PASS: network policy, healthy/high-RTT/jitter/idle/CPU cases, congestion, recovery, rate limits, budgets and concurrent state");
}
