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
static void latched_warning_cases() {
  controller_t clean(14000, 60), rtt_only(14000, 60), stale_warning(14000, 60);
  for (uint64_t t=0;t<=5000;t+=1000) {
    clean.update(good(),t);rtt_only.update(good(),t);stale_warning.update(good(),t);
  }
  // The warning's source window can still cover an earlier outage even though
  // every frame in these newly acknowledged intervals arrived successfully.
  for (uint64_t t=6000;t<=9000;t+=1000)
    require(clean.update({10,60,0,1000,true},t)==14000,
            "a latched warning cannot lower quality on fresh loss-free frames");
  for (uint64_t t=6000;t<=29000;t+=1000) {
    const int expected=rtt_only.update({50,60,0,1000,false},t);
    require(stale_warning.update({50,60,0,1000,true},t)==expected,
            "a stale warning cannot bypass the RTT-only quality safeguard");
  }
  require(stale_warning.current()>=14000*65/100,"RTT-only congestion keeps its existing quality floor");
  controller_t after_loss(14000,60);
  for(uint64_t t=0;t<=5000;t+=1000)after_loss.update(good(),t);
  const int reduced=after_loss.update({10,40,20,1000,true},6000);
  require(reduced<14000,"real-loss recovery case starts below the requested bitrate");
  for(uint64_t t=7000;t<=12000;t+=1000)
    require(after_loss.update({10,60,0,1000,true},t)==reduced,
            "an old warning cannot cause another cut after actual loss has stopped");
  for(uint64_t t=13000;t<=60000;t+=1000)after_loss.update(good(),t);
  require(after_loss.current()==14000,"quality returns after a loss episode and a lingering warning");
  controller_t corroborated(14000,120);
  for(uint64_t t=0;t<=5000;t+=1000)corroborated.update({10,120,0,1000,false},t);
  for(uint64_t t=6000;t<=7000;t+=1000)corroborated.update({10,119,1,1000,true},t);
  require(corroborated.current()<14000,"a warning with fresh losses still triggers backoff");
}
static void recovery_cases() {
  const auto drive_to_normal_floor = [](controller_t &controller) {
    for (uint64_t time = 0; time <= 2000; time += 1000) controller.update({1,0,60,0,true}, time);
    for (uint64_t time = 3000; time <= 7000; time += 1000) controller.update({1,54,6,1000,false}, time);
  };
  controller_t restored(14000,60);
  drive_to_normal_floor(restored);
  require(restored.current()==2000,"restoration test starts at the existing congestion floor");
  for(uint64_t t=8000;t<=68000;t+=1000)restored.update(good(1),t);
  require(restored.current()==14000,"healthy restored link regains 14 Mbps within 60 seconds");

  const auto at_probe = [&] {
    controller_t c(14000,60);
    drive_to_normal_floor(c);
    for(uint64_t t=8000;t<=22000;t+=1000)c.update(good(1),t);
    require(c.current()==2500,"first upward probe follows 15 seconds of active health");
    return c;
  };
  auto relapse=at_probe();
  for(const auto fail: {23000ull,39000ull,70000ull}) {
    require(relapse.update({1,45,15,1000,true},fail)==2000,"failed probe immediately returns to the safe floor");
    const uint64_t hold=fail==23000?15000:fail==39000?30000:60000;
    for(uint64_t t=fail+1000;t<fail+hold;t+=1000)
      require(relapse.update(good(1),t)==2000,"repeated failed probes have bounded increasing cooldowns");
    require(relapse.update(good(1),fail+hold)==2500,"retry uses a bounded step after cooldown");
  }
  auto silence=at_probe(), idle=at_probe(), decode=at_probe(), unconfirmed=at_probe(), capped=at_probe();
  require(silence.update(good(1),31000)==2000,"feedback silence rolls back an unconfirmed budget increase");
  require(idle.update({1,0,0,0,false},23000)==2000,"idle windows cannot certify extra bandwidth");
  require(decode.update({1,60,0,35000,true},23000)==2000,"decoder-bound intervals cannot certify extra bandwidth");
  require(capped.update(good(1),23000,false)==2000,"a cadence cap cancels an unconfirmed bitrate probe");
  for(uint64_t t=23000;t<=32000;t+=1000)unconfirmed.update({1,59,1,1000,false},t);
  require(unconfirmed.current()==2000,"minor ongoing losses cannot leave a probe unconfirmed indefinitely");
  auto slow=at_probe();slow.update({1,60,0,35000,true},23000);
  for(uint64_t t=24000;t<180000;t+=1000)
    require(slow.update({1,60,0,35000,true},t)==2000,"slow decoding alone does not justify an upward rate probe");

  // Closed-loop policy model, not a Wi-Fi simulation: every over-capacity
  // second reports actual frame loss. Permanent constraints must not cause
  // aggressive repeated upward ramps; restored capacity must release the budget.
  controller_t narrow(14000,60);
  unsigned narrow_cuts=0;int previous=narrow.current();
  for(uint64_t t=0;t<300000;t+=1000) {
    const bool overloaded=narrow.current()>6000;
    const int next=narrow.update(overloaded?sample_t{40,45,15,1000,true}:good(1),t);
    if(next<previous)++narrow_cuts;
    require(next>=2000 && next<=14000,"capacity model respects requested bounds");
    if(t>30000)require(next<=7200,"permanently narrow channel cannot repeatedly ramp to the nominal ceiling");
    previous=next;
  }
  require(narrow_cuts<20,"failed capacity probes do not create rapid rate oscillation");
  for(uint64_t t=300000;t<=390000;t+=1000)narrow.update(good(1),t);
  require(narrow.current()==14000,"a previously constrained channel still recovers after capacity returns");
}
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

  cadence_controller_t encoder_recovered(60), encoder_busy(60);
  for (uint64_t t = 0; t <= 1000; t += 1000) {
    encoder_recovered.update(40,20,false,t,true);
    encoder_busy.update(40,20,false,t,true);
  }
  require(encoder_recovered.limit()==30 && encoder_busy.limit()==30,
          "above-floor FPS limit requires measured encoder overshoot and losses");
  for (uint64_t t = 2000; t < 9000; t += 1000) {
    encoder_recovered.update(30,0,false,t);
    encoder_busy.update(30,0,false,t,true);
    require(encoder_recovered.limit()==30,"early probe needs eight clean seconds");
  }
  encoder_recovered.update(30,0,false,9000);
  encoder_busy.update(30,0,false,9000,true);
  require(encoder_recovered.limit()==36 && encoder_busy.limit()==30,
          "early FPS recovery waits for encoder overshoot to end");
  encoder_recovered.update(27,9,false,10000);
  require(encoder_recovered.limit()==30,"early probe rolls back immediately on heavy loss");

  beam::network::state_t state(14000,60,20,192,"cadence-test");state.backend=1;
  for(uint64_t t=0;t<=10000;t+=1000)state.feedback({1,0,60,0,true},t);
  const int emergency_budget = state.budget_kbps;
  require(state.frame_limit_fps > 0 && emergency_budget == 1400,
          "persistent blackout reduces rate and admits fewer raw frames");
  for(uint64_t t=11000;t<180000;t+=1000) {
    const int before_fps = state.frame_limit_fps ? state.frame_limit_fps.load() : 60;
    const int before_budget = state.budget_kbps;
    state.feedback(good(),t);
    const int after_fps = state.frame_limit_fps ? state.frame_limit_fps.load() : 60;
    require(after_fps <= before_fps || state.budget_kbps <= before_budget,
            "FPS and bitrate do not probe upward simultaneously");
  }
  require(state.frame_limit_fps==0 && state.budget_kbps>2000,"both controls recover in sequence");

  beam::network::state_t uneven(14000,60,20,192,"cadence-recovery-test");
  uneven.backend = 1;
  for (uint64_t t = 0; t <= 15000; t += 1000) {
    uneven.feedback({1,0,60,0,true}, t);
  }
  const int reduced_budget = uneven.budget_kbps;
  require(reduced_budget == 1000 && uneven.frame_limit_fps == 10, "test requires a deep cut");
  bool restored_bitrate_at_capped_fps = false;
  for (uint64_t t = 16000; t < 180000; t += 1000) {
    const int before_fps = uneven.frame_limit_fps ? uneven.frame_limit_fps.load() : 60;
    const int before_budget = uneven.budget_kbps;
    const int lost = before_fps > 30 && (t / 1000) % 3 == 0 ? 1 : 0;
    uneven.feedback({1,before_fps-lost,lost,1000,false}, t);
    const int after_fps = uneven.frame_limit_fps ? uneven.frame_limit_fps.load() : 60;
    require(after_fps <= before_fps || uneven.budget_kbps <= before_budget,
            "a capped session can only try one upward step per report");
    restored_bitrate_at_capped_fps |= after_fps <= 30 && uneven.budget_kbps >= 2000;
  }
  require(restored_bitrate_at_capped_fps, "bitrate recovers while higher FPS probes cannot settle");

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
  beam::network::frame_admission_t deadline;
  require(deadline.ready(100000000,20),"first capped frame can be submitted immediately");
  deadline.sent(100000000);
  require(deadline.wait_ns(100000000,20)==37500000 &&
          deadline.wait_ns(137499999,20)==1 &&
          deadline.wait_ns(137500000,20)==0,"an empty queue can wait until the first admissible instant");
}
static void keyframe_recovery_cases() {
  using beam::network::keyframe_recovery_t;
  using namespace std::chrono_literals;
  keyframe_recovery_t recovery;
  const keyframe_recovery_t::clock::time_point start{};
  require(!recovery.ready(start), "ordinary frames need no recovery");
  recovery.request();
  require(recovery.ready(start), "first request is immediate");
  require(recovery.ready(start + 16ms), "discarding a captured frame keeps the request pending");
  recovery.submitted(start + 16ms);
  for (auto t = 32ms; t < 166ms; t += 16ms) {
    recovery.request();
    require(!recovery.ready(start + t), "repeated requests do not start a keyframe burst");
  }
  require(recovery.ready(start + 166ms), "deferred recovery survives without another request");
  recovery.submitted(start + 166ms);
  require(!recovery.ready(start + 400ms), "duplicate requests were coalesced into one keyframe");
}
int main() {
  latched_warning_cases();
  recovery_cases();
  cadence_cases();
  keyframe_recovery_cases();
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
