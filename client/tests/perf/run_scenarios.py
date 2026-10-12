"""Beam resource and connection scenarios on disposable copies (Windows, loopback only).

Layout: <root>/<variant>/{server,client}, e.g. C:/Temp/beam2-perf-20261010/baseline.
The fixture uses ports 46995-47021 and 47100, never the installed Beam (49000+).
Server: discovery, tray, UPnP, keyboard/mouse/controller and display configuration
are disabled. Client: portable profile, mDNS and update checks disabled, view-only
streams with audio left on the host. Credentials are random and stay in <variant>.

  python run_scenarios.py --root C:/Temp/beam2-perf-20261010 --variant baseline prepare
  python run_scenarios.py ... idle      # C1: main page with one paired host, offscreen
  python run_scenarios.py ... frames    # C1 frame count (renderloop logging on)
  python run_scenarios.py ... stream    # C4: 720p60 view-only loopback session
  python run_scenarios.py ... connect   # C5: cold launches until first video packet
  python run_scenarios.py ... serverinfo  # S1: /serverinfo latency idle vs streaming
"""
import argparse, ctypes, ctypes.wintypes as W, json, os, re, secrets, shutil, ssl, statistics, subprocess, time
import urllib.error, urllib.request
import xml.etree.ElementTree as ET
from pathlib import Path
import resource_probe as rp

QT = Path(os.environ.get('QTDIR', str(Path.home() / 'Qt/6.11.2/msvc2022_64')))
CTX = ssl._create_unverified_context()
WEB, DEVICE, USER = 'https://127.0.0.1:47001', 'https://127.0.0.1:46995', 'perf'
SERVER_CONF = ('sunshine_name = Beam-perf-fixture\nport = 47000\nmoonlight_compatibility_port = 47100\n'
               'upnp = disabled\ndd_configuration_option = disabled\nvirtual_display_primary = disabled\n'
               'virtual_display_only = disabled\nenable_discovery = disabled\nsystem_tray = disabled\n'
               'keyboard = disabled\nmouse = disabled\ncontroller = disabled\n')
CLIENT_INI = ('[General]\nmdns=false\nbeamviewonly=true\nbeamclipboard=false\nbeamstartaudio=false\n\n'
              '[beamupdates]\nautomatic=false\n')


class Fixture:
    def __init__(self, root, variant, fps=60, resolution='720', bitrate=10000, codec=None):
        self.dir = Path(root).resolve() / variant
        assert self.dir.parent.name.startswith('beam2-') and self.dir.is_relative_to(Path('C:/Temp')), \
            'Use a dedicated C:/Temp/beam2-* copy'
        self.server_exe, self.client_exe = self.dir / 'server/beam-server.exe', self.dir / 'client/Beam.exe'
        self.secrets_file, self.cookie, self.processes = self.dir / 'fixture.json', '', []
        self.stream_args = ['--view-only', '--'+resolution, '--fps', str(fps), '--bitrate', str(bitrate),
                            '--display-mode', 'windowed', '--audio-on-host']
        if codec:
            self.stream_args += ['--video-codec', {'h264':'H.264', 'hevc':'HEVC', 'av1':'AV1'}[codec]]
        self.stream_settings = dict(resolution=resolution, fps=fps, bitrate_kbps=bitrate, codec=codec or 'auto')

    # --- server ---------------------------------------------------------------------------------
    def web(self, path, data=None, method=None):
        headers = {'Content-Type': 'application/json'}
        if self.cookie:
            headers['Cookie'] = self.cookie
        request = urllib.request.Request(WEB + path, headers=headers, method=method,
                                         data=None if data is None else json.dumps(data).encode())
        try:
            with urllib.request.urlopen(request, context=CTX, timeout=10) as response:
                return response.status, response.headers, response.read()
        except urllib.error.HTTPError as error:
            return error.code, error.headers, error.read()

    def start_server(self, tag):
        log = (self.dir / f'server-{tag}.log').open('ab')
        process = subprocess.Popen([str(self.server_exe)], cwd=self.server_exe.parent, stdout=log, stderr=log)
        log.close()
        self.processes.append(process)
        admin = json.loads(self.secrets_file.read_text())['admin']
        deadline = time.monotonic() + 40
        while time.monotonic() < deadline and process.poll() is None:
            try:
                code, headers, _ = self.web('/api/login', dict(username='admin', password=admin))
                if code == 200:
                    self.cookie = headers.get('Set-Cookie').split(';')[0]
                    return process
            except OSError:
                pass
            time.sleep(.2)
        raise AssertionError('Disposable server did not start')

    def sessions(self):
        raw = self.web('/api/clients/list')[2]
        return sum(1 for c in json.loads(raw).get('named_certs', []) if c.get('connected'))

    # --- client ---------------------------------------------------------------------------------
    def client(self, *args, tag, env=None, offscreen=False):
        environment = os.environ.copy()
        environment.update(env or {})
        if offscreen:
            environment.update(QT_QPA_PLATFORM='offscreen', QT_QUICK_BACKEND='software', QT_SCALE_FACTOR='1')
        log = (self.dir / f'client-{tag}.log').open('wb')
        process = subprocess.Popen([str(self.client_exe), *args], cwd=self.client_exe.parent, env=environment,
                                   stdout=log, stderr=log)
        log.close()
        self.processes.append(process)
        return process

    def identity(self):
        """TLS context with the disposable client's certificate (read from its portable Beam.ini)."""
        ini = (self.client_exe.parent / 'Beam/Beam.ini').read_text(encoding='utf-8-sig')
        context = ssl._create_unverified_context()
        files = []
        for key, name in [('certificate', 'client.pem'), ('key', 'client.key')]:
            match = re.search(r'^' + key + r'="?@ByteArray\((.*)\)"?$', ini, re.M)
            assert match, 'No disposable client identity: ' + key
            path = self.dir / name
            path.write_text(match.group(1).encode('latin-1').decode('unicode_escape'), encoding='ascii')
            files.append(path)
        context.load_cert_chain(*files)
        return context

    def close(self, process, timeout=10):
        """Ask the client's windows to close (graceful stream teardown), then terminate."""
        if process.poll() is None:
            hwnds = []
            callback = ctypes.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)(
                lambda hwnd, _: (hwnds.append(hwnd) if _window_pid(hwnd) == process.pid else None) or True)
            ctypes.windll.user32.EnumWindows(callback, 0)
            for hwnd in hwnds:
                ctypes.windll.user32.PostMessageW(hwnd, 0x0010, 0, 0)  # WM_CLOSE
            try:
                process.wait(timeout)
            except subprocess.TimeoutExpired:
                pass
        stop(process)

    def stop_all(self):
        for process in reversed(self.processes):
            stop(process)
        self.processes.clear()


def _window_pid(hwnd):
    pid = W.DWORD()
    ctypes.windll.user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    return pid.value


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(12)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(5)


def prepare(f):
    conf = f.server_exe.parent / 'config'
    shutil.rmtree(conf, ignore_errors=True)  # disposable copy: always start from a fresh account store
    conf.mkdir()
    (conf / 'sunshine.conf').write_text(SERVER_CONF, encoding='utf-8')
    subprocess.run([str(f.server_exe), '--beam-defaults'], cwd=f.server_exe.parent, check=True,
                   stdout=subprocess.DEVNULL)
    values = dict(admin=secrets.token_urlsafe(18), user=secrets.token_urlsafe(18))
    f.secrets_file.write_text(json.dumps(values))
    setup = f.dir / 'setup.txt'
    setup.write_text(f"admin\n{values['admin']}\n", encoding='utf-16')
    subprocess.run([str(f.server_exe), '--beam-setup', str(setup)], cwd=f.server_exe.parent, check=True,
                   stdout=subprocess.DEVNULL)
    client = f.client_exe.parent
    for stale in ['Beam', 'cache', 'boxart', 'qmlcache']:
        shutil.rmtree(client / stale, ignore_errors=True)
    (client / 'portable.dat').touch()
    (client / 'Beam').mkdir()
    (client / 'Beam/Beam.ini').write_text(CLIENT_INI, encoding='utf-8')
    shutil.copyfile(QT / 'plugins/platforms/qoffscreen.dll', client / 'platforms/qoffscreen.dll')
    try:
        f.start_server('prepare')
        code, _, raw = f.web('/api/beam/users', dict(name=USER, old_name='', password=values['user'], control=False,
                                                     enabled=True, silent=True, displays=[]))
        assert code == 200 and json.loads(raw)['status'], raw
        pair = f.client('pair', '127.0.0.1:47000', '--user', USER, tag='pair', env=dict(BEAM_PASSWORD=values['user']),
                        offscreen=True)
        deadline = time.monotonic() + 40
        while time.monotonic() < deadline:
            devices = json.loads(f.web('/api/clients/list')[2]).get('named_certs', [])
            if any(c.get('beam_user') == USER for c in devices):
                break
            time.sleep(.3)
        else:
            raise AssertionError('Client did not pair')
        time.sleep(2)
        stop(pair)
        info = ET.fromstring(urllib.request.urlopen(DEVICE + '/serverinfo', context=f.identity(), timeout=10).read())
        assert info.findtext('BeamUser') == USER, ET.tostring(info)
        return dict(paired=True, server_version=info.findtext('appversion'))
    finally:
        f.stop_all()


def screen_title(f):
    root = ET.fromstring(urllib.request.urlopen(DEVICE + '/applist', context=f.identity(), timeout=10).read())
    physical = [a for a in root.findall('App') if a.findtext('BeamVirtual') != '1']
    assert physical, 'No physical screen in the disposable server app list'
    return physical[0].findtext('AppTitle')


def idle(f, duration, frames=False):
    """C1: main page with one paired host (polling + preview), offscreen and active."""
    env = dict(QT_LOGGING_RULES='qt.scenegraph.time.renderloop=true') if frames else {}
    tag = 'frames' if frames else 'idle'
    try:
        server = f.start_server(tag)
        client = f.client(tag=tag, env=env, offscreen=True)
        time.sleep(20)  # first poll, app list, preview and startup decoder probing
        probe = rp.Probe(dict(client=client.pid, server=server.pid)).start()
        log = f.dir / f'client-{tag}.log'
        before = log.read_bytes().count(b'Frame rendered')
        time.sleep(duration)
        result = probe.stop()
        result['client_frames_per_min'] = (log.read_bytes().count(b'Frame rendered') - before) * 60 / duration
        return result
    finally:
        f.stop_all()


def wait_for_session(f, process, count=1, timeout=40):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and process.poll() is None:
        if f.sessions() >= count:
            return True
        time.sleep(.25)
    return False


def stream(f, duration, timeline=None):
    """C4: 720p60 view-only loopback session, menu closed."""
    try:
        server = f.start_server('stream')
        client = f.client('stream', '127.0.0.1:47000', screen_title(f), *f.stream_args, tag='stream')
        assert wait_for_session(f, client), 'Stream did not start'
        time.sleep(8)
        probe = rp.Probe(dict(client=client.pid, server=server.pid)).start()
        deadline = time.monotonic() + duration
        while time.monotonic() < deadline and client.poll() is None and server.poll() is None:
            time.sleep(min(1.0, max(0.0, deadline - time.monotonic())))
        result = probe.stop()
        alive = client.poll() is None and server.poll() is None
        if timeline:
            # Read-only samples have no accounts, certificate material or frame images.
            rows = {label: [dict(row, t=row['t'] - values[0]['t']) for row in values]
                    for label, values in probe.samples.items() if values}
            Path(timeline).write_text(json.dumps(dict(stream_settings=f.stream_settings, samples=rows)), encoding='utf-8')
            result['timeline_path'] = str(Path(timeline).resolve())
        f.close(client)
        log = (f.dir / 'server-stream.log').read_text(encoding='utf-8', errors='replace')
        fps = [float(x) for x in re.findall(r'Beam: stream to .*?: ([0-9.]+) fps', log)]
        result.update(stream_alive=alive, server_fps_samples=fps[-max(1, duration // 5):],
                      stream_settings=f.stream_settings, requested_duration_s=duration,
                      client_exit_code=client.returncode, server_exit_code=server.returncode)
        return result
    finally:
        f.stop_all()


MARKERS = {
    'launch_ack_ms': rb'Beam: launch acknowledged in (\d+) ms',
    'handshake_ms': rb'Beam: launch and streaming handshake completed in (\d+) ms',
    'first_video_after_ms': rb'Received first video packet after (\d+) ms',
}
# Log lines whose first appearance is timestamped from outside (logging is synchronous until the stream runs).
TIMELINE = [b'Using D3D11VA accelerated renderer', b'video decoder chosen', b'/serverinfo', b'/launch?',
            b'Starting RTSP handshake', b'Video stream is', b'Received first video packet', b'Recreating renderer']


def timeline(text, offsets, now):
    """Record when each marker occurrence first appears in the growing log."""
    for marker in TIMELINE:
        for index in range(text.count(marker)):
            offsets.setdefault(f'{marker.decode()}#{index + 1}', round(now * 1000))


def connect(f, runs):
    """C5: cold client launches until the first video packet, graceful close between runs."""
    rows = []
    try:
        f.start_server('connect')
        title = screen_title(f)
        for i in range(runs):
            log = f.dir / f'client-connect-{i}.log'
            started = time.perf_counter()
            client = f.client('stream', '127.0.0.1:47000', title, *f.stream_args, tag=f'connect-{i}')
            seen, offsets = None, {}
            while time.perf_counter() - started < 60 and client.poll() is None:
                text = log.read_bytes() if log.exists() else b''
                timeline(text, offsets, time.perf_counter() - started)
                if seen is None and b'Received first video packet' in text:
                    seen = time.perf_counter() - started
                if seen is not None and time.perf_counter() - started > seen + 2:
                    break
                time.sleep(.01)
            f.close(client)
            text = log.read_bytes()
            row = dict(run=i, wall_to_first_video_ms=None if seen is None else round(seen * 1000), timeline=offsets)
            for key, pattern in MARKERS.items():
                match = re.search(pattern, text)
                row[key] = int(match.group(1)) if match else None
            rows.append(row)
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline and f.sessions():
                time.sleep(.25)
            time.sleep(2)
    finally:
        f.stop_all()
    summary = {key: statistics.median([r[key] for r in rows if r[key] is not None] or [0])
               for key in ['wall_to_first_video_ms', *MARKERS]}
    return dict(runs=rows, median=summary, stream_settings=f.stream_settings)


def serverinfo(f, requests):
    """S1: latency of the client's paired HTTPS /serverinfo request, idle and during a stream."""
    def measure(context):
        values = []
        for _ in range(requests):
            started = time.perf_counter()
            with urllib.request.urlopen(DEVICE + '/serverinfo', context=context, timeout=10) as response:
                response.read()
            values.append((time.perf_counter() - started) * 1000)
            time.sleep(.05)
        return dict(median_ms=statistics.median(values), p95_ms=rp._pct(values, .95), max_ms=max(values))
    try:
        f.start_server('serverinfo')
        context = f.identity()
        result = dict(idle=measure(context))
        client = f.client('stream', '127.0.0.1:47000', screen_title(f), *f.stream_args, tag='serverinfo-stream')
        assert wait_for_session(f, client), 'Stream did not start'
        time.sleep(5)
        result['streaming'] = measure(context)
        f.close(client)
        return result
    finally:
        f.stop_all()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--root', required=True)
    parser.add_argument('--variant', required=True)
    parser.add_argument('--duration', type=int, default=60)
    parser.add_argument('--runs', type=int, default=5)
    parser.add_argument('--requests', type=int, default=100)
    parser.add_argument('--out')
    parser.add_argument('--timeline', help='Full resource series for a stream comparison (JSON, once per second)')
    parser.add_argument('--fps', type=int, choices=[30,60,90,120,144,165,240], default=60)
    parser.add_argument('--resolution', choices=['720','1080'], default='720')
    parser.add_argument('--bitrate', type=int, default=10000)
    parser.add_argument('--codec', choices=['h264','hevc','av1'])
    parser.add_argument('scenario', choices=['prepare', 'idle', 'frames', 'stream', 'connect', 'serverinfo'])
    args = parser.parse_args()
    if not 1 <= args.duration <= 7200:
        parser.error('--duration must be between 1 and 7200 seconds')
    if args.timeline and args.scenario != 'stream':
        parser.error('--timeline is only supported by the stream scenario')
    if not 500 <= args.bitrate <= 500000:
        parser.error('--bitrate must be between 500 and 500000 Kbit/s')
    f = Fixture(args.root, args.variant, args.fps, args.resolution, args.bitrate, args.codec)
    result = {
        'prepare': lambda: prepare(f),
        'idle': lambda: idle(f, args.duration),
        'frames': lambda: idle(f, args.duration, frames=True),
        'stream': lambda: stream(f, args.duration, args.timeline),
        'connect': lambda: connect(f, args.runs),
        'serverinfo': lambda: serverinfo(f, args.requests),
    }[args.scenario]()
    result = dict(variant=args.variant, scenario=args.scenario, time=time.strftime('%Y-%m-%d %H:%M:%S'), **result)
    text = json.dumps(result, ensure_ascii=False, indent=1, default=float)
    if args.out:
        with open(args.out, 'a', encoding='utf-8') as out:
            out.write(json.dumps(result, ensure_ascii=False, default=float) + '\n')
    print(text)


if __name__ == '__main__':
    main()
