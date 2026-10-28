// Native UDP impairment forwarder for Beam's loopback test fixtures (never production traffic).
//
//   udp_impair.exe --front 47009 --back 48009 --profile wifi5 --seed 7 --stats C:/Temp/x.json [--impair]
//
// The client sends to 127.0.0.1:<front>; packets go unchanged to the disposable server on
// 127.0.0.1:<back>. Server->client packets are delayed/dropped only with --impair (video).
// Order is preserved (FIFO, like a router queue or a Wi-Fi retransmission stall); payloads are
// never modified. Built for 1 Gbit/s-class packet rates where the Python relay falls behind.
//
//   cl /nologo /O2 /std:c++17 /EHsc /W4 client\tests\perf\udp_impair.cpp /Fe:udp_impair.exe /link ws2_32.lib winmm.lib
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <timeapi.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <vector>

namespace {

/// One network condition. Times in seconds, rates in bit/s.
struct Profile {
  double capacity = 0;        ///< bottleneck rate; 0 = unlimited
  double queueLimit = 0.05;   ///< bottleneck queue before tail drop
  double delay = 0;           ///< constant one-way delay added
  double stallEvery[2] = {0, 0};   ///< random interval between Wi-Fi-like stalls (0 = none)
  double stallLength[2] = {0, 0};  ///< stall duration range: packets wait, order kept
  double lossEnter = 0;       ///< Gilbert-Elliott: per-packet chance to enter a loss burst
  double lossStay = 0;        ///< chance that the next packet in a burst is also lost
  double stepAt = -1, stepFor = 0, stepDelay = 0;  ///< route change: extra delay window
};

bool profileByName(const std::string &name, Profile &p) {
  if (name == "clean") return true;
  if (name == "lan1g") { p.capacity = 940e6; p.queueLimit = 0.004; p.delay = 0.0003; return true; }
  if (name == "lan100") { p.capacity = 95e6; p.queueLimit = 0.02; p.delay = 0.0005; return true; }
  if (name == "wifi5") {  // good 5 GHz Wi-Fi: short stalls and rare loss bursts
    p.capacity = 400e6; p.queueLimit = 0.03; p.delay = 0.002;
    p.stallEvery[0] = 2; p.stallEvery[1] = 8; p.stallLength[0] = 0.015; p.stallLength[1] = 0.060;
    p.lossEnter = 0.0005; p.lossStay = 0.6; return true;
  }
  if (name == "wifi-busy") {  // congested Wi-Fi: longer stalls, more bursts
    p.capacity = 90e6; p.queueLimit = 0.05; p.delay = 0.003;
    p.stallEvery[0] = 1.5; p.stallEvery[1] = 5; p.stallLength[0] = 0.040; p.stallLength[1] = 0.180;
    p.lossEnter = 0.002; p.lossStay = 0.7; return true;
  }
  if (name == "bufferbloat") { p.capacity = 40e6; p.queueLimit = 0.300; p.delay = 0.005; return true; }
  if (name == "route-switch") {  // +40 ms for 10 s starting at 20 s, otherwise LAN 1 Gbit/s
    p.capacity = 940e6; p.queueLimit = 0.004; p.stepAt = 20; p.stepFor = 10; p.stepDelay = 0.040; return true;
  }
  return false;
}

double now() {
  static LARGE_INTEGER frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
  LARGE_INTEGER counter;
  QueryPerformanceCounter(&counter);
  return double(counter.QuadPart) / double(frequency.QuadPart);
}

SOCKET udp(uint16_t port) {
  SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) return s;
  int buffer = 8 * 1024 * 1024;
  setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buffer), sizeof buffer);
  setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&buffer), sizeof buffer);
  // An ICMP port-unreachable must not turn into WSAECONNRESET on later reads.
  BOOL off = FALSE;
  DWORD returned = 0;
  WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, nullptr, 0, &returned, nullptr, nullptr);
  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
  if (bind(s, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0) {
    closesocket(s);
    return INVALID_SOCKET;
  }
  u_long nonblocking = 1;
  ioctlsocket(s, FIONBIO, &nonblocking);
  return s;
}

struct Packet {
  double due;
  std::vector<char> data;
};

struct Stats {
  uint64_t fromClient = 0, fromServer = 0, forwarded = 0, bytes = 0;
  uint64_t lostBurst = 0, droppedQueue = 0, stalled = 0, stalls = 0, rtpGaps = 0;
  double maxQueueDelay = 0, maxExtraDelay = 0;
};

void writeStats(const std::string &path, const Stats &s, const std::string &profile, double elapsed) {
  if (path.empty()) return;
  const std::string temp = path + ".tmp";
  FILE *f = std::fopen(temp.c_str(), "wb");
  if (!f) return;
  std::fprintf(f,
               "{\"profile\":\"%s\",\"elapsed_s\":%.3f,\"client_packets\":%llu,\"server_packets\":%llu,"
               "\"forwarded\":%llu,\"forwarded_bytes\":%llu,\"lost_in_bursts\":%llu,\"dropped_queue\":%llu,"
               "\"stalled_packets\":%llu,\"stalls\":%llu,\"rtp_sequence_gaps\":%llu,\"max_queue_delay_ms\":%.2f,"
               "\"max_extra_delay_ms\":%.2f}\n",
               profile.c_str(), elapsed, (unsigned long long) s.fromClient, (unsigned long long) s.fromServer,
               (unsigned long long) s.forwarded, (unsigned long long) s.bytes, (unsigned long long) s.lostBurst,
               (unsigned long long) s.droppedQueue, (unsigned long long) s.stalled, (unsigned long long) s.stalls,
               (unsigned long long) s.rtpGaps, s.maxQueueDelay * 1000, s.maxExtraDelay * 1000);
  std::fclose(f);
  MoveFileExA(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

}  // namespace

int main(int argc, char **argv) {
  uint16_t frontPort = 0, backPort = 0;
  std::string profileName = "clean", statsPath;
  unsigned seed = 1;
  bool impair = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const char *value = i + 1 < argc ? argv[i + 1] : "";
    if (arg == "--front") frontPort = uint16_t(std::atoi(value)), ++i;
    else if (arg == "--back") backPort = uint16_t(std::atoi(value)), ++i;
    else if (arg == "--profile") profileName = value, ++i;
    else if (arg == "--seed") seed = unsigned(std::strtoul(value, nullptr, 10)), ++i;
    else if (arg == "--stats") statsPath = value, ++i;
    else if (arg == "--impair") impair = true;
  }
  Profile profile;
  if (!frontPort || !backPort || !profileByName(profileName, profile)) {
    std::fprintf(stderr, "usage: --front PORT --back PORT [--profile clean|lan1g|lan100|wifi5|wifi-busy|"
                         "bufferbloat|route-switch] [--seed N] [--stats FILE] [--impair]\n");
    return 2;
  }
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
  timeBeginPeriod(1);
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  SOCKET front = udp(frontPort), back = udp(0);
  if (front == INVALID_SOCKET || back == INVALID_SOCKET) {
    std::fprintf(stderr, "cannot bind 127.0.0.1:%u\n", frontPort);
    return 1;
  }
  sockaddr_in server = {};
  server.sin_family = AF_INET;
  server.sin_port = htons(backPort);
  inet_pton(AF_INET, "127.0.0.1", &server.sin_addr);
  sockaddr_in client = {};
  bool haveClient = false;

  std::mt19937_64 random(seed);
  std::uniform_real_distribution<double> unit(0.0, 1.0);
  auto between = [&](const double range[2]) { return range[0] + (range[1] - range[0]) * unit(random); };
  Stats stats;
  std::deque<Packet> queue;
  double started = -1, nextFree = 0, stallStart = -1, stallEnd = -1, nextStall = -1, lastDue = 0, lastStats = 0;
  bool inBurst = false;
  int lastSequence = -1;
  std::vector<char> buffer(65536);
  const bool video = impair;

  for (;;) {
    // Wait for data or the next due packet; 1 ms timer resolution is enough at 120 FPS.
    WSAPOLLFD fds[2] = {{front, POLLRDNORM, 0}, {back, POLLRDNORM, 0}};
    int timeout = 20;
    if (!queue.empty()) {
      const double wait = queue.front().due - now();
      timeout = wait <= 0 ? 0 : int(std::ceil(wait * 1000));
      if (timeout > 20) timeout = 20;
    }
    WSAPoll(fds, 2, timeout);
    // Drain the client side first: control/feedback is never impaired.
    for (;;) {
      sockaddr_in from = {};
      int length = sizeof from;
      const int n = recvfrom(front, buffer.data(), int(buffer.size()), 0, reinterpret_cast<sockaddr *>(&from), &length);
      if (n < 0) break;
      client = from;
      haveClient = true;
      ++stats.fromClient;
      sendto(back, buffer.data(), n, 0, reinterpret_cast<sockaddr *>(&server), sizeof server);
    }
    for (;;) {
      const int n = recvfrom(back, buffer.data(), int(buffer.size()), 0, nullptr, nullptr);
      if (n < 0) break;
      ++stats.fromServer;
      if (!haveClient) continue;
      const double t0 = now();
      if (!video) {
        sendto(front, buffer.data(), n, 0, reinterpret_cast<sockaddr *>(&client), sizeof client);
        ++stats.forwarded;
        stats.bytes += n;
        continue;
      }
      if (started < 0) {
        started = t0;
        nextStall = profile.stallEvery[1] > 0 ? t0 + between(profile.stallEvery) : -1;
      }
      // Moonlight RTP header: sequence number observed before any impairment.
      if (n >= 12 && (unsigned char) buffer[0] == 0x90) {
        const int sequence = ((unsigned char) buffer[2] << 8) | (unsigned char) buffer[3];
        if (lastSequence >= 0 && ((lastSequence + 1) & 0xffff) != sequence) ++stats.rtpGaps;
        lastSequence = sequence;
      }
      // Loss bursts (Gilbert-Elliott).
      inBurst = inBurst ? unit(random) < profile.lossStay : unit(random) < profile.lossEnter;
      if (inBurst) {
        ++stats.lostBurst;
        continue;
      }
      double due = t0 + profile.delay;
      if (profile.stepAt >= 0 && t0 - started >= profile.stepAt && t0 - started < profile.stepAt + profile.stepFor)
        due += profile.stepDelay;
      // Bottleneck: serialization at the capacity, tail drop beyond the queue limit.
      if (profile.capacity > 0) {
        const double free = nextFree > t0 ? nextFree : t0;
        if (free - t0 > profile.queueLimit) {
          ++stats.droppedQueue;
          continue;
        }
        nextFree = free + n * 8.0 / profile.capacity;
        if (nextFree - t0 > stats.maxQueueDelay) stats.maxQueueDelay = nextFree - t0;
        due += nextFree - t0;
      }
      // Wi-Fi-like stall: everything waits until it ends.
      if (nextStall > 0 && t0 >= nextStall) {
        stallStart = t0;
        stallEnd = t0 + between(profile.stallLength);
        nextStall = stallEnd + between(profile.stallEvery);
        ++stats.stalls;
      }
      if (t0 < stallEnd && t0 >= stallStart) {
        if (stallEnd > due) due = stallEnd;
        ++stats.stalled;
      }
      if (due < lastDue) due = lastDue;  // FIFO
      lastDue = due;
      if (due - t0 > stats.maxExtraDelay) stats.maxExtraDelay = due - t0;
      queue.push_back({due, std::vector<char>(buffer.begin(), buffer.begin() + n)});
    }
    const double t = now();
    while (!queue.empty() && queue.front().due <= t) {
      const auto &packet = queue.front();
      sendto(front, packet.data.data(), int(packet.data.size()), 0, reinterpret_cast<sockaddr *>(&client), sizeof client);
      ++stats.forwarded;
      stats.bytes += packet.data.size();
      queue.pop_front();
    }
    if (t - lastStats >= 1.0) {
      lastStats = t;
      writeStats(statsPath, stats, profileName, started < 0 ? 0 : t - started);
    }
  }
}
