"""Owned loopback-only fixture, never a production proxy.

Front 47000 -> disposable backend 48000, including TLS and UDP port families.
Only the fixture's own certificates/keys are accepted as arguments. The launch
uses corever=0 for plaintext RTSP *inside loopback* so advertised UDP ports can
be mapped. Production authentication/encryption settings are not modified.
RTP/control/audio datagrams are forwarded byte for byte; only server video is
delayed/dropped. A bounded 100 ms bottleneck queue models tail drop, not FEC.
"""
import collections
import contextlib
import heapq
import http.client
import http.server
import math
import re
import selectors
import socket
import socketserver
import ssl
import subprocess
import threading
import time
import xml.etree.ElementTree as ET

HOST = '127.0.0.1'


def feedback_metrics(path):
    """Only bounded numeric observations; never copy epochs, channels or credentials."""
    bounds = {'rtt': 10000, 'frames': 100000, 'lost': 100000, 'decode_us': 1000000, 'poor': 1}
    values = {key: int(value) for key, value in re.findall(
        r'(?:[?&])(rtt|frames|lost|decode_us|poor)=([0-9]{1,9})(?=&|$)', path)
        if int(value) <= bounds[key]}
    return values if 'frames' in values and 'lost' in values else None
# Profiles of the native forwarder udp_impair.cpp (1 Gbit/s-class packet rates).
NATIVE_PROFILES = ('clean', 'lan1g', 'lan100', 'wifi5', 'wifi-busy', 'bufferbloat', 'route-switch',
                   'capacity-step', 'capacity-step-stall')


def configure_receive_buffer(sock, requested=1024 * 1024):
    # This is a measurement forwarder, not a production media queue. Windows'
    # default 64 KiB can silently lose a burst before recvfrom() sees it.
    # Record the OS-clamped result rather than assuming the request was honored.
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, requested)
    return sock.getsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF)


class RtpSequence:
    """Gap observations for the fixture's plaintext Moonlight RTP input.

    Gaps are not exact loss counts: a late/reordered packet may fill one later.
    Encrypted/unrecognized datagrams are counted separately, never as gap-free.
    """
    def __init__(self):
        self.last = None
        self.packets = self.unrecognized = self.gaps = self.duplicates = self.reordered = 0

    def observe(self, data):
        if len(data) < 12 or data[0] != 0x90 or data[1] != 0:
            self.unrecognized += 1
            return
        self.packets += 1
        sequence = int.from_bytes(data[2:4], 'big')
        if self.last is not None:
            delta = (sequence - self.last) & 0xffff
            if delta == 0:
                self.duplicates += 1
                return
            if delta > 0x8000:
                self.reordered += 1
                return
            self.gaps += delta - 1
        self.last = sequence


def mapped(data):
    # Match protocol fields, never arbitrary occurrences in keys/certificates.
    data = re.sub(rb'(<HttpsPort>)47995(</HttpsPort>)', rb'\g<1>46995\2', data)
    data = re.sub(rb'(<ExternalPort>)48000(</ExternalPort>)', rb'\g<1>47000\2', data)
    data = re.sub(rb'((?:rtsp|rtspenc)://[^<\s:]+:)48021', rb'\g<1>47021', data)
    return re.sub(rb'(server_port=)480(09|10|11)', rb'\g<1>470\2', data)


class Relay:
    def __init__(self, certificate, key, client_context, profile='bursts', capacity_bps=3000000,
                 bottleneck_start=12., bottleneck_end=40., feedback_outage=None, native=None, seed=1,
                 native_stats=None):
        # native: path to udp_impair.exe; then UDP is forwarded by it with a NATIVE_PROFILES profile
        # (video impaired, audio/control unchanged) and this process keeps HTTPS/RTSP only.
        self.native, self.seed, self.native_stats, self.processes = native, int(seed), native_stats, []
        assert profile in (NATIVE_PROFILES if native else ('clean', 'bursts', 'bottleneck'))
        self.profile, self.client_context = profile, client_context
        assert 100000 <= capacity_bps <= 100000000
        self.capacity_bps = capacity_bps
        assert math.isfinite(bottleneck_start) and math.isfinite(bottleneck_end)
        assert 0 <= bottleneck_start < bottleneck_end
        self.bottleneck_start, self.bottleneck_end = bottleneck_start, bottleneck_end
        if feedback_outage is not None:
            assert len(feedback_outage)==2 and all(math.isfinite(t) for t in feedback_outage)
            assert 0<=feedback_outage[0]<feedback_outage[1]
        self.feedback_outage=feedback_outage
        self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.context.load_cert_chain(certificate, key)
        self.done = threading.Event()
        self.servers, self.threads, self.sockets = [], [], []
        self.started = None
        self.stats = collections.Counter()
        self.timeline = []
        self.feedback_timeline = []
        self.feedback_faults = []
        self.errors = []

    def spawn(self, fn, *args):
        def run():
            try:
                fn(*args)
            except (OSError, ValueError) as error:
                if not self.done.is_set():
                    self.errors.append(fn.__name__ + ': ' + type(error).__name__ + ': ' + str(error))
        thread = threading.Thread(target=run, daemon=True)
        self.threads.append(thread)
        thread.start()
        return thread

    def start(self):
        relay = self

        class HTTP(http.server.BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'

            def log_message(self, *_):
                pass  # Request URLs contain disposable credentials; never log them.

            def setup(self):
                super().setup()
                secure = self.server.server_port == 46995
                self.backend = (http.client.HTTPSConnection(HOST, 47995, timeout=8, context=relay.client_context)
                                if secure else http.client.HTTPConnection(HOST, 48000, timeout=8))

            def finish(self):
                self.backend.close()
                super().finish()

            def do_GET(self):
                path = self.path
                if path.split('?')[0] in ('/launch', '/resume'):
                    path = re.sub(r'([?&])corever=\d+', r'\g<1>corever=0', path)
                try:
                    if path.split('?')[0]=='/beam/network' and relay.started is not None and relay.feedback_outage:
                        t=time.monotonic()-relay.started
                        if relay.feedback_outage[0]<=t<relay.feedback_outage[1]:
                            if len(relay.feedback_faults)<20000:
                                relay.feedback_faults.append(dict(t=round(t,3),http_status=503))
                            self.send_response(503)
                            self.send_header('Content-Length','0')
                            self.end_headers()
                            return
                    self.backend.request('GET', path)
                    response = self.backend.getresponse()
                    body = mapped(response.read())
                    if path.split('?')[0] == '/beam/network' and relay.started is not None:
                        # Observe existing replies; no extra requests and no epoch,
                        # channel, certificate or query credentials in the results.
                        with contextlib.suppress(ET.ParseError, ValueError, TypeError):
                            root = ET.fromstring(body)
                            budget = int(root.findtext('network_budget_kbps'))
                            target = int(root.findtext('network_video_kbps'))
                            if len(relay.feedback_timeline) < 20000:
                                relay.feedback_timeline.append(dict(
                                    t=round(time.monotonic()-relay.started, 3),
                                    budget_kbps=budget, encoder_target_kbps=target,
                                    fps_limit=int(root.findtext('network_fps_limit', '0')),
                                    encoder_guard=root.findtext('network_encoder_guard'),
                                    quality_guard=root.findtext('network_quality_guard'),
                                    feedback_sample=feedback_metrics(path),
                                    encoder_output_kbps=int(root.findtext('network_encoder_output_kbps', '0')) or None,
                                    active=root.findtext('network_active') == '1'))
                    self.send_response(response.status)
                    self.send_header('Content-Type', response.getheader('Content-Type', 'application/xml'))
                    self.send_header('Content-Length', str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                except OSError:
                    self.close_connection = True

        for port in (47000, 46995):
            server = http.server.ThreadingHTTPServer((HOST, port), HTTP)
            server.daemon_threads = True
            if port == 46995:
                server.socket = self.context.wrap_socket(server.socket, server_side=True)
            self.servers.append(server)
            self.spawn(server.serve_forever, .05)

        class RTSP(socketserver.BaseRequestHandler):
            def handle(self):
                with socket.create_connection((HOST, 48021), timeout=8) as backend:
                    backend.settimeout(None)
                    relay.sockets.extend([self.request, backend])
                    finished = threading.Event()
                    def copy(source, target):
                        pending = b''
                        while not relay.done.is_set() and not finished.is_set():
                            try:
                                data = source.recv(65536)
                            except OSError:
                                if relay.done.is_set() or finished.is_set():
                                    return
                                raise
                            if not data:
                                # Sunshine plaintext DESCRIBE sends a body without
                                # Content-Length and delimits it by closing TCP.
                                if pending:
                                    target.sendall(mapped(pending))
                                with contextlib.suppress(OSError):
                                    target.shutdown(socket.SHUT_WR)
                                return
                            pending += data
                            if len(pending) > 131072:
                                raise ValueError('Oversized fixture RTSP message')
                            while b'\r\n\r\n' in pending:
                                header_end = pending.index(b'\r\n\r\n') + 4
                                match = re.search(rb'(?im)^Content-Length:\s*(\d+)', pending[:header_end])
                                end = header_end + (int(match[1]) if match else 0)
                                if len(pending) < end:
                                    break
                                target.sendall(mapped(pending[:end]))
                                pending = pending[end:]
                    upstream = relay.spawn(copy, self.request, backend)
                    try:
                        copy(backend, self.request)
                    finally:
                        # DESCRIBE ends with backend EOF. Stop the reader before
                        # the handler/context closes sockets it may still use.
                        finished.set()
                        for sock in (self.request, backend):
                            with contextlib.suppress(OSError):
                                sock.shutdown(socket.SHUT_RD)
                        upstream.join(2)
        server = socketserver.ThreadingTCPServer((HOST, 47021), RTSP)
        server.daemon_threads = True
        self.servers.append(server)
        self.spawn(server.serve_forever, .05)
        if self.native:
            # The native forwarder starts its profile clock at the first video packet;
            # this approximate start only paces the caller's run length.
            self.started = time.monotonic()
        for offset in (9, 10, 11):
            if self.native:
                command = [str(self.native), '--front', str(47000 + offset), '--back', str(48000 + offset),
                           '--profile', self.profile if offset == 9 else 'clean', '--seed', str(self.seed)]
                if offset == 9:
                    command.append('--impair')
                    if self.native_stats:
                        command += ['--stats', str(self.native_stats)]
                self.processes.append(subprocess.Popen(command, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0)))
                continue
            front = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.stats['receive_buffer_front_'+str(offset)] = configure_receive_buffer(front)
            front.bind((HOST, 47000 + offset))
            back = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.stats['receive_buffer_back_'+str(offset)] = configure_receive_buffer(back)
            back.bind((HOST, 0))
            self.sockets.extend([front, back])
            self.spawn(self.udp, front, back, offset)
        return self

    def udp(self, front, back, offset):
        client, queue, serial, next_send, last_second = None, [], 0, 0., -1
        sequence = RtpSequence()
        with selectors.DefaultSelector() as events:
            events.register(front, selectors.EVENT_READ)
            events.register(back, selectors.EVENT_READ)
            while not self.done.is_set():
                now = time.monotonic()
                timeout = max(0., min(.02, queue[0][0] - now)) if queue else .02
                for event, _ in events.select(timeout):
                    try:
                        data, address = event.fileobj.recvfrom(65536)
                    except ConnectionResetError:
                        # Early audio PING can precede the backend UDP bind.
                        # Windows reports that ICMP port-unreachable on recv;
                        # keep the relay alive for the client's next PING.
                        self.stats['early_icmp_'+str(offset)] += 1
                        continue
                    if event.fileobj is front:
                        self.stats['client_packets_'+str(offset)] += 1
                        client = address
                        back.sendto(data, (HOST, 48000 + offset))
                        continue
                    if client is None:
                        continue
                    self.stats['server_packets_'+str(offset)] += 1
                    if offset != 9:
                        front.sendto(data, client)
                        continue
                    now = time.monotonic()
                    if self.started is None:
                        self.started = now
                    t, due = now - self.started, now
                    # Observe before intentional impairment. Forwarded == received
                    # does not prove that the socket's kernel receive queue lost none.
                    sequence.observe(data)
                    self.stats['video_ingress_rtp_packets'] = sequence.packets
                    self.stats['video_ingress_unrecognized_packets'] = sequence.unrecognized
                    self.stats['video_ingress_sequence_gaps'] = sequence.gaps
                    self.stats['video_ingress_duplicates'] = sequence.duplicates
                    self.stats['video_ingress_reordered'] = sequence.reordered
                    self.stats['video_packets'] += 1
                    self.stats['video_bytes'] += len(data)
                    if self.profile == 'bursts':
                        # Hold 160 ms at t=12; a separate 40 ms radio-like gap at t=25.
                        if 12 <= t < 12.160:
                            due = self.started + 12.160
                            self.stats['held'] += 1
                        if 25 <= t < 25.040:
                            self.stats['dropped'] += 1
                            continue
                    elif self.profile == 'bottleneck' and self.bottleneck_start <= t < self.bottleneck_end:
                        due = max(now, next_send) + len(data) * 8 / self.capacity_bps
                        if due - now > .1:
                            self.stats['dropped'] += 1
                            continue
                        next_send = due
                    # FIFO delivery: new packets cannot overtake held packets.
                    due = max(due, next_send)
                    next_send = due
                    serial += 1
                    heapq.heappush(queue, (due, serial, data, client))
                    self.stats['max_queue_packets'] = max(self.stats['max_queue_packets'], len(queue))
                    if int(t) != last_second:
                        last_second = int(t)
                        self.timeline.append(dict(t=round(t, 3), **self.stats))
                now = time.monotonic()
                while queue and queue[0][0] <= now:
                    _, _, data, target = heapq.heappop(queue)
                    front.sendto(data, target)
                    self.stats['forwarded'] += 1

    def close(self):
        self.done.set()
        for process in self.processes:
            process.terminate()
            with contextlib.suppress(subprocess.TimeoutExpired):
                process.wait(5)
        for server in self.servers:
            server.shutdown()
            server.server_close()
        for sock in self.sockets:
            with contextlib.suppress(OSError):
                sock.close()
        for thread in self.threads:
            thread.join(2)

    def __enter__(self):
        return self.start()

    def __exit__(self, *_):
        self.close()
