"""Heavy-condition stream bench: Beam through the native impairment forwarder (loopback only).

Owned fixture with server port 48000 (see README, "Реальные задержки/потери"); the client talks to the
relay on 47000. Each run: 1080p at the chosen FPS/bitrate with a moving pattern, one network profile.

  python hard_bench.py --root C:/Temp/beam2-lan235 --variant live --label base233 \
      --forwarder C:/Temp/beam2-lan235/tools/udp_impair.exe --motion <beam-network-motion.exe> \
      --profiles lan1g,wifi5,wifi-busy,lan100 --rounds 2 --seconds 60

Results: <root>/results/<label>-hard.jsonl, one line per run with the client's global stats, its
per-second report (frame drop windows, worst windows), forwarder counters and server bitrate windows.
"""
import argparse, hashlib, json, os, re, shlex, statistics, subprocess, sys, time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run_scenarios as rs
from impairment_relay import Relay, NATIVE_PROFILES

parser = argparse.ArgumentParser()
parser.add_argument('--root', type=Path, required=True)
parser.add_argument('--variant', default='live')
parser.add_argument('--label', required=True)
parser.add_argument('--forwarder', type=Path, required=True)
parser.add_argument('--motion', type=Path, required=True)
parser.add_argument('--motion-args', default='--fps 165 --size 1600x900 --noise')
parser.add_argument('--profiles', default='lan1g,wifi5,wifi-busy,lan100')
parser.add_argument('--rounds', type=int, default=2)
parser.add_argument('--seconds', type=int, default=60)
parser.add_argument('--fps', type=int, default=120)
parser.add_argument('--bitrate', type=int, default=80000)
parser.add_argument('--codec', default='h264')
parser.add_argument('--seed', type=int, default=1000)
parser.add_argument('--stop-file', type=Path, help='finish gracefully when this owned test file exists')
args = parser.parse_args()
profiles = args.profiles.split(',')
assert all(p in NATIVE_PROFILES for p in profiles), profiles
rs.WEB, rs.DEVICE = 'https://127.0.0.1:48001', 'https://127.0.0.1:47995'
os.environ['ProgramData'] = os.environ['PROGRAMDATA'] = str(args.root / 'absent-program-data')
out = args.root / 'results'
out.mkdir(exist_ok=True)
receipt = out / f'{args.label}-hard.jsonl'
assert not receipt.exists(), 'use a fresh label'


def global_stats(text):
    if 'Global video stats' in text:
        text = text[text.rfind('Global video stats'):]
    keys = {'received_fps': r'Incoming frame rate from network: ([0-9.]+)', 'rendered_fps': r'Rendering frame rate: ([0-9.]+)',
            'network_drop_pct': r'dropped by your network connection: ([0-9.]+)%', 'jitter_drop_pct': r'dropped due to network jitter: ([0-9.]+)%',
            'latency_ms': r'Average network latency: ([0-9.]+) ms', 'decode_ms': r'Average decoding time: ([0-9.]+)',
            'queue_ms': r'Average frame queue delay: ([0-9.]+)', 'render_ms': r'Average rendering time[^:]*: ([0-9.]+)'}
    result = {k: (float(m[-1]) if (m := re.findall(p, text)) else None) for k, p in keys.items()}
    host = re.findall(r'Host processing latency min/max/average: ([0-9.]+)/([0-9.]+)/([0-9.]+)', text)
    result['host_avg_ms'] = float(host[-1][2]) if host else None
    return result


def drift(rows, summary, warmup=60.0):
    """Growth over the run: memory and handles from start to end, and the private-memory trend after warm-up.
    The trend uses the second half of the run (at least `warmup` seconds in): the client's caches and
    decoder pools keep filling for 2-3 minutes, which a fixed first minute would report as a leak."""
    duration = rows[-1]['t'] - rows[0]['t'] if rows else 0
    steady = [r for r in rows if r['t'] - rows[0]['t'] >= max(warmup, duration / 2)] if rows else []
    slope = None
    if len(steady) >= 30:
        slope = statistics.linear_regression([r['t'] for r in steady], [r['private_mb'] for r in steady]).slope * 3600
    return dict(private_mb_delta=summary.get('private_mb_delta'), private_mb_per_hour=slope,
                handles_start=rows[0]['handles'] if rows else None, handles_end=rows[-1]['handles'] if rows else None,
                threads_max=summary.get('threads_max'))


def report_summary(path, fps):
    raw = json.loads(path.read_text(encoding='utf-8'))
    rows = raw['samples']
    samples = [s['video'] for s in rows if s.get('video')]
    fresh = [s for s in rows if s.get('video') and s.get('video_age_ms', 10**9) <= 2000]
    rendered = [v['rendered_fps'] for v in samples]
    bad = [v for v in samples if v['rendered_fps'] < fps * 0.8]
    return dict(windows=len(samples), fresh_video_windows=len(fresh),
                last_video_age_ms=rows[-1].get('video_age_ms') if rows else None,
                history_limit_ms=raw.get('history_limit_ms'), session_summary=raw.get('session_summary'),
                client_version=raw.get('client_version'), network_feedback_revision=raw.get('network_feedback_revision'),
                min_window_fps=min(rendered) if rendered else None,
                p10_window_fps=sorted(rendered)[len(rendered) // 10] if rendered else None,
                windows_below_80pct=len(bad),
                network_loss_windows=sum(1 for v in samples if v['network_frame_drop_percent'] > 0),
                worst_rtt_ms=max((v['rtt_ms'] or 0) for v in samples) if samples else None)


def forwarder_health(stats):
    """Separate intentionally impaired traffic from hidden test-forwarder errors."""
    if not stats or stats.get('stats_version') != 2:
        return dict(accounting_complete=False, io_error_free=None, ingress_fully_recognized=None)
    server_total = sum(stats[k] for k in ('forwarded', 'lost_in_bursts', 'dropped_queue',
                                          'server_send_drops', 'no_client_drops', 'queued_packets'))
    client_total = stats['client_forwarded'] + stats['client_send_drops']
    return dict(accounting_complete=server_total == stats['server_packets'] and client_total == stats['client_packets'],
                io_error_free=not any(stats[k] for k in ('send_errors', 'receive_errors', 'poll_errors', 'buffer_query_errors')),
                ingress_fully_recognized=stats['rtp_ingress_packets'] > 0 and not stats['unrecognized_ingress_packets'])


def source_summary(rows):
    """Report observed source coverage without claiming that paint events prove unoccluded capture."""
    return dict(windows=len(rows),
                first_elapsed_ms=rows[0]['elapsed_ms'] if rows else None,
                last_elapsed_ms=rows[-1]['elapsed_ms'] if rows else None,
                min_paint_fps=min((r['paint_fps'] for r in rows), default=None),
                minimized_windows=sum(bool(r.get('qt_minimized') or r.get('native_minimized')) for r in rows),
                hidden_windows=sum(not r.get('qt_visible', False) or r.get('native_visible') is False for r in rows),
                slow_paint_windows=sum(r['paint_fps'] < .8 * r['requested_fps'] for r in rows),
                viewer_overlap_windows=sum(r.get('viewer_overlap_fraction', 0) > 0 for r in rows),
                max_viewer_overlap_fraction=max((r.get('viewer_overlap_fraction', 0) for r in rows), default=None))


f = rs.Fixture(args.root, args.variant, fps=args.fps, resolution='1080', bitrate=args.bitrate, codec=args.codec)
binary_hashes = {name: hashlib.sha256(path.read_bytes()).hexdigest() for name, path in
                 (('client', f.client_exe), ('server', f.server_exe), ('forwarder', args.forwarder), ('motion', args.motion))}
order = []
for i in range(args.rounds):
    order += profiles if i % 2 == 0 else list(reversed(profiles))
for i, profile in enumerate(order):
    tag = f'{args.label}-{profile}-{i}'
    relay = None
    probe = None
    probe_stopped = False
    native_stats = out / f'{tag}-forwarder.json'
    try:
        server = f.start_server(tag)
        cert = f.server_exe.parent / 'config/credentials'
        relay = Relay(str(cert / 'cacert.pem'), str(cert / 'cakey.pem'), f.identity(), profile,
                      native=args.forwarder, seed=args.seed + i, native_stats=native_stats).start()
        env = os.environ.copy()
        env['PATH'] = str(rs.QT / 'bin') + ';' + env['PATH']
        source_status = out / f'{tag}-source.json'
        viewer_pid_file = out / f'{tag}-viewer.pid'
        viewer_pid_file.write_text('0', encoding='ascii')
        motion = subprocess.Popen([str(args.motion), *shlex.split(args.motion_args), '--status', str(source_status),
                                   '--viewer-pid-file', str(viewer_pid_file)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        f.processes.append(motion)
        reports = f.client_exe.parent / 'diagnostics'
        before = set(reports.glob('*-finished.json')) if reports.exists() else set()
        client = f.client('stream', '127.0.0.1:47000', rs.screen_title(f), *f.stream_args, tag=tag)
        viewer_pid_file.write_text(str(client.pid), encoding='ascii')
        assert rs.wait_for_session(f, client), 'no session'
        probe = rs.rp.Probe(dict(client=client.pid, server=server.pid)).start()
        measurement_started = time.monotonic()
        deadline = measurement_started + args.seconds
        stop_requested = False
        while time.monotonic() < deadline and client.poll() is None and server.poll() is None:
            if args.stop_file and args.stop_file.exists():
                stop_requested = True
                break
            time.sleep(min(1., max(0., deadline - time.monotonic())))
        measured_seconds = time.monotonic() - measurement_started
        resources = probe.stop()
        probe_stopped = True
        rows = {name: [dict(row, t=row['t'] - values[0]['t']) for row in values]
                for name, values in probe.samples.items() if values}
        resource_path = out / f'{tag}-resources.json'
        resource_path.write_text(json.dumps(rows), encoding='utf-8')
        processes_alive = client.poll() is None and server.poll() is None
        try:
            session_active = f.sessions() == 1 if processes_alive else False
        except (OSError, ValueError):
            session_active = False
        alive = processes_alive and session_active
        f.close(client)
        time.sleep(1)
        text = (f.dir / f'client-{tag}.log').read_text(encoding='utf-8', errors='replace')
        server_text = (f.dir / f'server-{tag}.log').read_text(errors='replace')
        windows = re.findall(r'Beam: stream to [^:]+: ([0-9.]+) fps, ([0-9.]+) Mbit/s, \d+ packets, (\d+) key frames', server_text)
        new_reports = sorted(set(reports.glob('*-finished.json')) - before, key=lambda p: p.stat().st_mtime_ns)
        forwarder_stats = json.loads(native_stats.read_text()) if native_stats.exists() else None
        source_history = source_status.with_name(source_status.name + '.jsonl')
        source_rows, source_parse_errors = [], 0
        if source_history.exists():
            for line in source_history.read_text(encoding='utf-8').splitlines():
                try:
                    source_rows.append(json.loads(line))
                except json.JSONDecodeError:
                    source_parse_errors += 1
        result = dict(tag=tag, profile=profile, alive=alive, settings=f.stream_settings,
                      processes_alive=processes_alive, session_active_end=session_active, seed=args.seed + i,
                      binary_sha256=binary_hashes, motion_args=args.motion_args, requested_duration_s=args.seconds,
                      measured_duration_s=measured_seconds, stop_requested=stop_requested,
                      requested_duration_completed=measured_seconds >= args.seconds and alive and not stop_requested,
                      resources_timeline=resource_path.name, relay_error_count=len(relay.errors),
                      source=source_summary(source_rows), source_status_parse_errors=source_parse_errors,
                      source_timeline=source_history.name if source_history.exists() else None,
                      feedback_timeline=relay.feedback_timeline,
                      client=global_stats(text), report=report_summary(new_reports[-1], args.fps) if new_reports else None,
                      forwarder=forwarder_stats, forwarder_health=forwarder_health(forwarder_stats),
                      server_mbps_median=statistics.median([float(w[1]) for w in windows]) if windows else None,
                      server_mbps_min=min([float(w[1]) for w in windows]) if windows else None,
                      key_frames=sum(int(w[2]) for w in windows),
                      cpu=dict(client=resources['client']['cpu_core_pct_median'], server=resources['server']['cpu_core_pct_median']),
                      memory_mb=dict(client=resources['client']['private_mb_max'], server=resources['server']['private_mb_max']),
                      drift={label: drift(probe.samples[label], resources[label]) for label in ('client', 'server')})
        with receipt.open('a', encoding='utf-8') as handle:
            handle.write(json.dumps(result) + '\n')
        print(tag, 'fps', result['client']['rendered_fps'], 'drop', result['client']['network_drop_pct'],
              'keys', result['key_frames'], 'mbps', result['server_mbps_median'], flush=True)
    finally:
        if probe is not None and not probe_stopped:
            probe.stop()
        f.stop_all()
        if relay:
            relay.close()
    if stop_requested:
        break
    time.sleep(3)
print('done', receipt)
