"""Loopback check of server audio exclusion and the client's "Звук" (start with sound) switch.

Runs on the disposable fixture of run_scenarios.py (ports 46995-47021/47100, never the installed Beam):

  python audio_exclusion_check.py --root C:/Temp/beam2-audio-final-20261010 --variant fx --probe <process-audio-live.exe>

Only this fixture's own quiet tones are played (process-audio-live.exe tone modes, about -42 dBFS).
A tone never starts before the server log confirms the client (Beam.exe) is excluded, because a client
and server on one PC form exactly the audio loop the exclusion breaks. Captured audio is reduced to
levels at the test frequencies inside process-audio-live.exe; no PCM is stored. The host's default
device is never changed: streams keep audio on the host, ProgramData points at an empty folder and the
Steam audio driver install is disabled.
"""
import argparse, hashlib, json, os, re, shutil, statistics, subprocess, sys, time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import resource_probe as rp  # noqa: E402
import run_scenarios as rs  # noqa: E402

rs.SERVER_CONF += 'install_steam_audio_drivers = disabled\n'
CONF_LINE = re.compile(r'^\s*([A-Za-z0-9_]+)\s*=\s*(.*?)\s*$')
STAMP = re.compile(r'^\[(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\]')
PRESENT, ABSENT = 0.001, 0.0003  # |DFT|/N of the 0.008-amplitude tone is ~0.004


class Check:
    def __init__(self, args):
        self.f = rs.Fixture(args.root, args.variant)
        self.probe = Path(args.probe).resolve()
        self.conf = self.f.server_exe.parent / 'config/sunshine.conf'
        self.fakes = self.f.dir / 'fakes'
        self.results, self.failures = {}, []
        empty = self.f.dir / 'no-programdata'
        shutil.rmtree(empty, ignore_errors=True)
        os.environ['PROGRAMDATA'] = str(empty)  # NVIDIA/driver helpers find nothing to change

    def require(self, ok, what, **detail):
        self.results.setdefault('checks', []).append(dict(ok=bool(ok), what=what, **detail))
        print(('PASS ' if ok else 'FAIL ') + what + (f' {detail}' if detail else ''), flush=True)
        if not ok:
            self.failures.append(what)
        return ok

    # --- config through the authenticated web API ------------------------------------------------
    def config_values(self):
        values = {}
        for line in self.conf.read_text(encoding='utf-8').splitlines():
            match = CONF_LINE.match(line)
            if match:
                values[match.group(1)] = match.group(2)
        return values

    def post_config(self, **changes):
        values = self.config_values()
        values.update(changes)
        return self.f.web('/api/config', values, 'POST')[0]

    def api(self):
        f = self.f
        f.start_server('api')
        cookie, f.cookie = f.cookie, ''
        anonymous = f.web('/api/audio-applications')[0]
        f.cookie = cookie
        self.require(anonymous == 401, 'anonymous application list rejected', status=anonymous)
        code, _, raw = f.web('/api/audio-applications')
        body = json.loads(raw)
        names = body.get('applications', [])
        self.require(code == 200 and body.get('supported') is True, 'authenticated list on this Windows', status=code)
        self.require(names and all(isinstance(n, str) and n.lower().endswith('.exe') and not re.search(r'[\\/:]', n)
                                   for n in names), 'only executable names, no paths', count=len(names))
        self.require('beam-server.exe' in names and isinstance(body.get('audio'), list), 'server itself listed; audio list present',
                     audio=len(body.get('audio', [])))
        before = hashlib.sha256(self.conf.read_bytes()).hexdigest()
        for bad in ['C:\\Apps\\Discord.exe', 'Discord.exe\nkeyboard = enabled', 'C#App.exe', 'Discord', ' Discord.exe', 42]:
            status = self.post_config(beam_audio_exclude_app=bad)
            self.require(status == 400, 'invalid exclusion refused', value=repr(bad), status=status)
        self.require(hashlib.sha256(self.conf.read_bytes()).hexdigest() == before, 'refused saves leave the config untouched')
        status = self.post_config(beam_audio_exclude_app='Beam.exe')
        values = self.config_values()
        self.require(status == 200 and values.get('beam_audio_exclude_app') == 'Beam.exe' and values.get('port') == '47000',
                     'valid exclusion saved, other settings kept', status=status)
        f.stop_all()

    # --- helpers -----------------------------------------------------------------------------------
    def set_exclusion(self, name):
        values = self.config_values()
        values.pop('beam_audio_exclude_app', None)
        if name:
            values['beam_audio_exclude_app'] = name
        self.conf.write_text(''.join(f'{k} = {v}\n' for k, v in values.items()), encoding='utf-8')

    def set_client_sound(self, on):
        ini = self.f.client_exe.parent / 'Beam/Beam.ini'
        text = re.sub(r'^beamstartaudio=.*\n', '', ini.read_text(encoding='utf-8'), flags=re.M)
        ini.write_text(text.replace('[General]\n', f'[General]\nbeamstartaudio={"true" if on else "false"}\n', 1),
                       encoding='utf-8')

    def wait_log(self, tag, pattern, start, timeout=20):
        path = self.f.dir / f'server-{tag}.log'
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            text = path.read_text(encoding='utf-8', errors='replace')[start:] if path.exists() else ''
            match = re.search(pattern, text)
            if match:
                return text, match
            time.sleep(.1)
        return None, None

    def log_size(self, tag):
        path = self.f.dir / f'server-{tag}.log'
        return len(path.read_text(encoding='utf-8', errors='replace')) if path.exists() else 0

    def tone(self, hz, seconds, burst_ms=0, exe=None):
        args = [str(exe or self.probe), 'tone', str(hz), str(os.getpid()), str(seconds)] + ([str(burst_ms)] if burst_ms else [])
        return subprocess.Popen(args, creationflags=subprocess.CREATE_NO_WINDOW)

    def measure(self, pid, seconds, *hz):
        return subprocess.Popen([str(self.probe), 'measure', str(pid), str(seconds), *map(str, hz)],
                                stdout=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW)

    @staticmethod
    def levels(process):
        out = json.loads(process.communicate(timeout=60)[0])
        assert 'blocks' in out, out
        return out['blocks']

    def fake(self, name):
        self.fakes.mkdir(exist_ok=True)
        target = self.fakes / name
        shutil.copyfile(self.probe, target)
        return target

    def stream(self, tag, sound):
        self.set_client_sound(sound)
        f = self.f
        client = f.client('stream', '127.0.0.1:47000', rs.screen_title(f), *f.stream_args, tag=tag)
        assert rs.wait_for_session(f, client), 'Stream did not start'
        return client

    # --- scenarios ---------------------------------------------------------------------------------
    def excluded_client(self):
        """Sound on, Beam.exe excluded: audio flows, nothing recirculates, a second sounding Beam.exe pauses."""
        f = self.f
        self.set_exclusion('Beam.exe')
        f.start_server('excluded')
        start = self.log_size('excluded')
        client = self.stream('client-excluded', True)
        text, match = self.wait_log('excluded', r'Beam audio exclusion: Beam\.exe process tree excluded in (\d+) ms', start)
        if not self.require(match, 'server excludes the client before any tone plays'):
            return
        self.results['activation_ms'] = int(match.group(1))
        time.sleep(1)
        meter = self.measure(client.pid, 7, 440, 880)
        time.sleep(.5)
        steady = self.tone(440, 5)
        time.sleep(1.5)
        burst = self.tone(880, 2, burst_ms=150)
        blocks = self.levels(meter)
        steady.wait(10); burst.wait(10)
        a = [b[0] for b in blocks]
        c = [b[1] for b in blocks]
        self.require(statistics.median(a[30:90]) > PRESENT, 'other application audio reaches the client',
                     median_440=round(statistics.median(a[30:90]), 6))
        onset = next((i for i, v in enumerate(c) if v > PRESENT), None)
        if self.require(onset is not None, 'tone burst reaches the client'):
            on = sum(1 for v in c[onset:onset + 20] if v > PRESENT)
            tail = max(c[onset + 10:onset + 40] or [0])
            self.require(on <= 6 and tail < ABSENT, 'burst plays once: no recirculation through the server',
                         blocks_on=on, max_after_400ms=round(tail, 7))

        # A second, independent "Beam.exe" with its own audio session: no single tree can be excluded.
        start = self.log_size('excluded')
        meter = self.measure(client.pid, 9, 440, 1320)
        steady = self.tone(440, 9)
        time.sleep(1)
        other = self.tone(1320, 4, exe=self.fake('Beam.exe'))
        _, paused = self.wait_log('excluded', r'(?:several Beam\.exe instances play audio|no single Beam\.exe process tree could be selected); audio paused', start, 6)
        other.wait(10)
        _, resumed = self.wait_log('excluded', r'Beam\.exe process tree excluded in \d+ ms', start + (paused.end() if paused else 0), 6)
        blocks = self.levels(meter)
        steady.wait(10)
        a = [b[0] for b in blocks]
        leak = sum(1 for b in blocks if b[1] > PRESENT) * 50
        self.require(paused, 'second sounding instance pauses audio instead of leaking')
        self.require(resumed, 'audio resumes after the second instance exits')
        self.require(max(a[50:80]) < ABSENT and statistics.median(a[-20:]) > PRESENT,
                     'client hears silence while paused and audio again afterwards',
                     max_440_paused=round(max(a[50:80]), 7), median_440_after=round(statistics.median(a[-20:]), 6))
        self.results['multi_instance_detection_leak_ms'] = leak

        # An idle "Beam.exe" without audio must not pause anything.
        start = self.log_size('excluded')
        meter = self.measure(client.pid, 5, 440)
        steady = self.tone(440, 5)
        idle = subprocess.Popen([str(self.fakes / 'Beam.exe'), 'idle', str(os.getpid()), '4'], creationflags=subprocess.CREATE_NO_WINDOW)
        blocks = self.levels(meter)
        idle.wait(10); steady.wait(10)
        _, paused = self.wait_log('excluded', r'audio paused', start, 1)
        self.require(not paused and statistics.median([b[0] for b in blocks][20:80]) > PRESENT,
                     'silent second instance keeps audio flowing')
        f.close(client)
        f.stop_all()

    def sound_off(self):
        """Client switch off: the stream connects with audio received but never played."""
        f = self.f
        f.start_server('sound-off')
        start = self.log_size('sound-off')
        client = self.stream('client-sound-off', False)
        _, match = self.wait_log('sound-off', r'Beam\.exe process tree excluded', start)
        if not self.require(match, 'server excludes the client (sound off)'):
            return
        meter = self.measure(client.pid, 5, 440)
        steady = self.tone(440, 5)
        blocks = self.levels(meter)
        steady.wait(10)
        log = (f.dir / 'client-client-sound-off.log').read_text(encoding='utf-8', errors='replace')
        self.require('Received first audio packet' in log and max(b[0] for b in blocks) < ABSENT,
                     'sound-off client receives audio but plays nothing', max_440=round(max(b[0] for b in blocks), 7))
        f.close(client)
        f.stop_all()

    def follow_application(self):
        """Excluded app absent at start, then started and closed during the stream (client sound off: no loop)."""
        f = self.f
        self.set_exclusion('BeamProbeApp.exe')
        f.start_server('follow')
        start = self.log_size('follow')
        client = self.stream('client-follow', False)
        _, match = self.wait_log('follow', r'BeamProbeApp\.exe not running; using original endpoint capture', start)
        self.require(match, 'absent application keeps the original endpoint capture')
        steady = self.tone(440, 3)
        time.sleep(2.5)
        log = (f.dir / 'client-client-follow.log').read_text(encoding='utf-8', errors='replace')
        self.require('Received first audio packet' in log, 'original endpoint capture streams audio through the wrapper')
        steady.wait(10)
        start = self.log_size('follow')
        launched = time.time()
        app = self.tone(880, 3, exe=self.fake('BeamProbeApp.exe'))
        text, match = self.wait_log('follow', r'BeamProbeApp\.exe process tree excluded in (\d+) ms', start, 5)
        if self.require(match, 'started application is excluded'):
            stamp = STAMP.search(text[text.rfind('\n', 0, match.start()) + 1:])
            if stamp:
                seen = time.mktime(time.strptime(stamp.group(1)[:19], '%Y-%m-%d %H:%M:%S')) + float(stamp.group(1)[19:])
                self.results['start_detection_ms'] = round((seen - launched) * 1000)
        app.wait(10)
        _, match = self.wait_log('follow', r'BeamProbeApp\.exe not running; using original endpoint capture', start, 5)
        self.require(match, 'closed application returns to the original capture')
        f.close(client)
        f.stop_all()

    def cpu(self, seconds):
        """Server CPU with and without the exclusion (client sound off), ABBA."""
        f = self.f
        rows = []
        for name in ['', 'Beam.exe', 'Beam.exe', '']:
            self.set_exclusion(name)
            server = f.start_server('cpu')
            client = self.stream('client-cpu', False)
            time.sleep(4)
            steady = self.tone(440, seconds + 1)
            probe = rp.Probe(dict(server=server.pid)).start()
            time.sleep(seconds)
            result = probe.stop()
            steady.wait(10)
            f.close(client)
            f.stop_all()
            rows.append(dict(exclusion=name or 'none', server=result.get('server', result)))
        self.results['cpu'] = rows


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--root', required=True)
    parser.add_argument('--variant', required=True)
    parser.add_argument('--probe', required=True)
    parser.add_argument('--cpu-seconds', type=int, default=20)
    parser.add_argument('--api-only', action='store_true', help='authenticated API and config validation only; plays no sound')
    parser.add_argument('--out')
    args = parser.parse_args()
    check = Check(args)
    try:
        check.results['prepare'] = rs.prepare(check.f)
        check.api()
        if not args.api_only:
            check.excluded_client()
            check.sound_off()
            check.follow_application()
            if args.cpu_seconds:
                check.cpu(args.cpu_seconds)
    finally:
        check.f.stop_all()
    check.results['failures'] = check.failures
    text = json.dumps(check.results, ensure_ascii=False, indent=1, default=float)
    if args.out:
        Path(args.out).write_text(text, encoding='utf-8')
    print(text)
    sys.exit(1 if check.failures else 0)


if __name__ == '__main__':
    main()
