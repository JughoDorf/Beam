#include "src/beam/network_adaptation.h"
#include <cstdio>
#include <stdexcept>
#include <utility>

static void require(bool value,const char* reason) { if(!value)throw std::runtime_error(reason); }
static void sparse_loss() {
  for(int fps:{1,5,10,15,20}) {
    beam::network::controller_t c(14000,fps);
    for(uint64_t t=0;t<30000;t+=1000)c.update({1,0,fps,0,false},t);
    require(c.current()<14000,"negotiated low FPS cannot make complete loss invisible");
  }
}
static void rare_loss() {
  for(int requested:{60,120}) {
    beam::network::cadence_controller_t c(requested);
    c.update(0,requested,true,0);c.update(0,requested,true,1000);
    require(c.limit()==requested/2,"fixture starts with emergency fallback");
    for(uint64_t t=2000;t<180000;t+=1000) {
      const int fps=c.limit()?c.limit():requested;
      const int missing=t%10000==0?1:0;
      c.update(fps-missing,missing,true,t);
    }
    require(c.limit()==0,"rare losses must not keep requested 60/120 FPS streams at half-rate forever");
  }
}
static void probe_health() {
  beam::network::cadence_controller_t c(20);
  c.update(0,20,true,0);c.update(0,20,true,1000);
  for(uint64_t t=2000;t<=16000;t+=1000)c.update(15,0,true,t);
  require(c.limit()==20,"fixture reaches the nominal FPS as an unconfirmed probe");
  c.update(19,1,false,17000);c.update(20,0,false,18000);
  c.update(19,1,false,19000);c.update(20,0,false,20000);c.update(20,0,false,21000);
  require(c.limit()==20,"elapsed probe time cannot replace five healthy seconds");
  c.update(15,5,false,22000);
  require(c.limit()==15,"loss during an unconfirmed probe returns to the last safe FPS");
}
static void noisy_probe_timeout() {
  beam::network::cadence_controller_t c(60);
  c.update(0,60,true,0);c.update(0,60,true,1000);
  for(uint64_t t=2000;t<=16000;t+=1000)c.update(30,0,true,t);
  for(uint64_t t=17000;t<=26000;t+=1000)c.update(35,1,false,t);
  require(c.limit()==30,"a probe cannot remain unconfirmed indefinitely amid light ongoing loss");
}
int main() {
  unsigned failed=0;
  const std::pair<const char*,void(*)()> cases[]={{"sparse_loss",sparse_loss},{"rare_loss",rare_loss},
    {"probe_health",probe_health},{"noisy_probe_timeout",noisy_probe_timeout}};
  for(const auto& test:cases) {
    try { test.second();std::printf("PASS: %s\n",test.first); }
    catch(const std::exception& e) { ++failed;std::printf("FAIL: %s: %s\n",test.first,e.what()); }
  }
  return failed?1:0;
}
