// Standalone: g++ -O2 -std=c++23 -I. tests/perf/log_tail_bench.cc -o log-tail-bench
#include "src/beam/log_tail.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <sstream>
#include <vector>

int main() {
  using clock=std::chrono::steady_clock;
  const auto path=std::filesystem::temp_directory_path() / ("beam-log-bench-"+std::to_string(clock::now().time_since_epoch().count())+".txt");
  const std::string line="[2026-10-16 00:00:00.000]: Info: Synthetic log entry for a bounded diagnostics benchmark; no real users, displays or session data.\n";
  { std::ofstream file(path,std::ios::binary);for(int i=0;i<500000;++i)file<<line; }
  std::vector<double> full,tail;
  std::size_t checksum=0,tail_bytes=0;
  for(int i=0;i<8;++i) {
    const auto run=[&](bool bounded) {
      const auto start=clock::now();
      if(bounded) {const auto result=beam::logs::read_tail(path);checksum+=result.text.size();tail_bytes=result.bytes_read;}
      else {std::ifstream file(path,std::ios::binary);std::stringstream content;content<<file.rdbuf();checksum+=content.str().size();}
      const auto ms=std::chrono::duration<double,std::milli>(clock::now()-start).count();
      (bounded?tail:full).push_back(ms);
    };
    if(i%2){run(true);run(false);}else{run(false);run(true);}
  }
  std::sort(full.begin(),full.end());std::sort(tail.begin(),tail.end());
  const auto full_bytes=std::filesystem::file_size(path);
  std::filesystem::remove(path);
  if(!checksum || tail_bytes>512*1024+1)return 1;
  std::printf("BENCH synthetic diagnostics, median of 8 alternating runs: full_bytes=%llu tail_bytes=%llu before=%.3f ms after=%.3f ms speedup=%.2fx\n",(unsigned long long)full_bytes,(unsigned long long)tail_bytes,full[4],tail[4],full[4]/tail[4]);
}
