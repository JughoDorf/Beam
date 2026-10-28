"""Same-executable D3D11 CPU comparison on an existing disposable Beam fixture.

The default only prints the plan. --run explicitly executes four 80-second
lan1g runs, changing only D3D11VA_FORCE_SEPARATE_DEVICES in each child's env.
No production renderer default is changed. No installed Beam settings are read
or written. Client rectangles/DPI are read, never moved or resized.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import socket
import statistics
import subprocess
import sys
import time


PERF = Path(__file__).resolve().parent
SWITCH = 'D3D11VA_FORCE_SEPARATE_DEVICES'


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def general_settings(original, values):
    """Change only named General keys; the caller restores the exact bytes."""
    text = original.decode('utf-8-sig')
    lines = text.splitlines()
    out, inside, found = [], False, False
    for line in lines:
        if re.fullmatch(r'\[.*\]', line):
            if inside:
                out.extend(f'{key}={value}' for key, value in values.items())
            inside = line == '[General]'
            found |= inside
        if not (inside and line.partition('=')[0] in values):
            out.append(line)
    if inside:
        out.extend(f'{key}={value}' for key, value in values.items())
    if not found:
        out = ['[General]', *(f'{key}={value}' for key, value in values.items()), *out]
    return ('\n'.join(out) + '\n').encode('utf-8')


def owned_windows(pid):
    """Read client dimensions only for SDL windows belonging to the fixture PID."""
    import ctypes
    from ctypes import wintypes as W
    user = ctypes.WinDLL('user32', use_last_error=True)
    user.EnumWindows.argtypes = [ctypes.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM), W.LPARAM]
    user.GetWindowThreadProcessId.argtypes = [W.HWND, ctypes.POINTER(W.DWORD)]
    user.GetClassNameW.argtypes = [W.HWND, W.LPWSTR, ctypes.c_int]
    user.GetClientRect.argtypes = [W.HWND, ctypes.POINTER(W.RECT)]
    if hasattr(user, 'GetDpiForWindow'):
        user.GetDpiForWindow.argtypes = [W.HWND]
        user.GetDpiForWindow.restype = W.UINT
    result = []
    def inspect(window, _):
        owner = W.DWORD()
        user.GetWindowThreadProcessId(window, ctypes.byref(owner))
        if owner.value == pid:
            name, rect = ctypes.create_unicode_buffer(64), W.RECT()
            user.GetClassNameW(window, name, len(name))
            if name.value.startswith('SDL') and user.GetClientRect(window, ctypes.byref(rect)):
                result.append(dict(width=rect.right, height=rect.bottom,
                                   dpi=user.GetDpiForWindow(window) if hasattr(user, 'GetDpiForWindow') else None))
        return True
    callback = ctypes.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)(inspect)
    user.EnumWindows(callback, 0)
    return result


def worker(args):
    # The original probe already measures only the child client/server PIDs. Add
    # no sampling timer and no additional thread; retain its exact result to feed
    # hard_bench and save the full summary which includes per-thread CPU names.
    sys.path.insert(0, str(PERF))
    import run_scenarios as rs
    original_probe = rs.rp.Probe
    summary = args.root / 'results' / (args.worker + '-thread-resources.json')
    assert not summary.exists()
    class CapturedProbe(original_probe):
        def _sample(self, counters):
            super()._sample(counters)
            for label, pid in self.processes.items():
                if label == 'client' and self.samples[label]:
                    self.samples[label][-1]['owned_sdl_windows'] = owned_windows(pid)

        def stop(self, top=16):
            value = super().stop(top=top)
            summary.write_text(json.dumps(value, indent=2), encoding='utf-8')
            return value
    rs.rp.Probe = CapturedProbe
    sys.argv = [str(PERF / 'hard_bench.py'), '--root', str(args.root), '--variant', args.variant,
                '--label', args.worker, '--forwarder', str(args.forwarder), '--motion', str(args.motion),
                '--profiles', 'lan1g', '--rounds', '1', '--seconds', str(args.seconds), '--fps', '120',
                '--bitrate', '80000', '--codec', 'h264', '--seed', str(args.seed),
                '--stop-file', str(args.root / 'results' / (args.label + '-stop.request')),
                '--motion-args', '--fps 165 --size 1600x900 --noise']
    runpy.run_path(str(PERF / 'hard_bench.py'), run_name='__main__')


def result(args, label, mode):
    root, out = args.root / args.variant, args.root / 'results'
    lines = (out / (label + '-hard.jsonl')).read_text(encoding='utf-8').splitlines()
    assert len(lines) == 1
    run = json.loads(lines[0])
    full = json.loads((out / (label + '-thread-resources.json')).read_text(encoding='utf-8'))
    timeline = json.loads((out / run['resources_timeline']).read_text(encoding='utf-8'))
    log = (root / ('client-' + run['tag'] + '.log')).read_text(encoding='utf-8', errors='replace')
    paths = re.findall(r'Using (separate|shared) device for decoding and rendering', log)
    accesses = re.findall(r'Decoder texture access: (\w+) \(fence: ([^)]+)\)', log)
    renderers = re.findall(r'Using ([^\r\n]*accelerated renderer)', log)
    streams = re.findall(r'Video stream is (\d+)x(\d+)x(\d+) \(format (0x[0-9a-f]+)\)', log)
    dimensions = sorted({(window['width'], window['height'], window['dpi'])
                         for row in timeline.get('client', []) for window in row.get('owned_sdl_windows', [])})
    health = run.get('forwarder_health', {})
    report = run.get('report') or {}
    forwarder = run.get('forwarder') or {}
    source = run.get('source') or {}
    checks = {
        'active_session_at_end': run.get('alive') is True and run.get('session_active_end') is True,
        'requested_duration_completed': run.get('requested_duration_completed') is True,
        'forwarder_accounting': health.get('accounting_complete') is True,
        'forwarder_no_io_errors': health.get('io_error_free') is True,
        'recognized_rtp': health.get('ingress_fully_recognized') is True,
        'no_relay_errors': run.get('relay_error_count') == 0,
        'no_intentional_or_queue_loss': forwarder.get('lost_in_bursts') == 0 and forwarder.get('dropped_queue') == 0,
        'fresh_video_at_end': isinstance(report.get('last_video_age_ms'), (int, float)) and report['last_video_age_ms'] <= 2000,
        'enough_video_windows': report.get('fresh_video_windows', 0) >= args.seconds * .7,
        'source_status_valid': run.get('source_status_parse_errors') == 0 and source.get('windows', 0) >= args.seconds * .7,
        'source_visible': source.get('hidden_windows') == 0 and source.get('minimized_windows') == 0,
        'source_not_covered_by_viewer': source.get('viewer_overlap_windows') == 0,
        'source_faster_than_stream': (source.get('min_paint_fps') or 0) >= 120 * .95,
        'single_stable_window_size': len(dimensions) == 1,
        'actual_requested_path': bool(paths) and paths[-1] == ('separate' if mode == 'A' else 'shared'),
        'd3d11_renderer': bool(renderers) and 'D3D11VA' in renderers[-1],
        'actual_stream_parameters': bool(streams) and streams[-1] == ('1920', '1080', '120', '0x1'),
    }
    steady = [row for row in timeline.get('client', []) if row['t'] >= 15]
    fps = (run.get('client') or {}).get('rendered_fps')
    cpu = statistics.median(row['cpu_core_pct'] for row in steady) if steady else None
    cycles = statistics.fmean(row['mcycles_per_s'] for row in steady) if steady else None
    return dict(label=label, mode=mode, comparable=all(checks.values()), checks=checks,
                actual_path=paths[-1] if paths else None, texture_access=accesses[-1] if accesses else None,
                actual_stream=streams[-1] if streams else None,
                renderer=renderers[-1] if renderers else None, owned_window_dimensions=dimensions,
                cpu_one_core_percent_after_15s=cpu, mcycles_per_s_after_15s=cycles,
                cpu_ms_per_rendered_frame=10 * cpu / fps if cpu is not None and fps else None,
                million_cycles_per_rendered_frame=cycles / fps if cycles is not None and fps else None,
                resources_summary=full, source_receipt=label + '-hard.jsonl', run=run)


def run_child(command, environment, log_path, stop_file):
    """A local stop request lets hard_bench close only its own process handles."""
    with log_path.open('wb') as log:
        process = subprocess.Popen(command, env=environment, stdout=log, stderr=log,
                                   creationflags=getattr(subprocess, 'CREATE_NEW_PROCESS_GROUP', 0))
        try:
            while process.poll() is None:
                time.sleep(.5)
        except KeyboardInterrupt:
            stop_file.touch()
            # The bench polls once a second then writes reports and closes its
            # owned processes. Do not restore its profile while it is running.
            process.wait(timeout=45)
            raise
        if process.returncode:
            raise subprocess.CalledProcessError(process.returncode, command)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, default=Path('C:/Temp/beam2-lan235'))
    parser.add_argument('--variant', default='livec')
    parser.add_argument('--label', required=True)
    parser.add_argument('--forwarder', type=Path)
    parser.add_argument('--motion', type=Path)
    parser.add_argument('--seconds', type=int, default=80, choices=range(70, 91), metavar='70..90')
    parser.add_argument('--seed', type=int, default=2400)
    parser.add_argument('--run', action='store_true', help='Execute the prepared plan on the disposable fixture')
    parser.add_argument('--worker', help=argparse.SUPPRESS)
    args = parser.parse_args()
    args.root = args.root.resolve()
    fixture = (args.root / args.variant).resolve()
    assert args.root.parent == Path('C:/Temp') and args.root.name.startswith('beam2-')
    assert fixture.parent == args.root and re.fullmatch(r'[a-z0-9-]+', args.label)
    args.forwarder = (args.forwarder or args.root / 'tools/udp_impair.exe').resolve()
    args.motion = (args.motion or args.root / 'motion/release/beam-network-motion.exe').resolve()
    if args.worker:
        assert args.run and re.fullmatch(r'[a-z0-9-]+', args.worker)
        worker(args)
        return
    print(f'Plan: {fixture}; ABBA default vs {SWITCH}=0; {args.seconds}s each; 1080p120 H.264 80000 Kbit/s; noise; LAN1G', flush=True)
    if not args.run:
        print('Prepared only. Add --run after other builds/benchmarks finish.', flush=True)
        return
    out = args.root / 'results'
    out.mkdir(exist_ok=True)
    receipt = out / (args.label + '-cpu-abba.json')
    assert not receipt.exists(), 'Fresh label required'
    # Do not touch a profile while an existing fixture owns its server ports.
    with socket.socket() as probe:
        probe.settimeout(.2)
        assert probe.connect_ex(('127.0.0.1', 48001)) != 0, 'Fixture server already active; wait for other tests'
    ini = fixture / 'client/Beam/Beam.ini'
    assert ini.resolve().is_relative_to(fixture) and (fixture / 'client/portable.dat').is_file()
    config = (fixture / 'server/config/sunshine.conf').read_text(encoding='utf-8-sig')
    for line in ('port = 48000', 'upnp = disabled', 'enable_discovery = disabled', 'system_tray = disabled',
                 'keyboard = disabled', 'mouse = disabled', 'controller = disabled', 'dd_configuration_option = disabled'):
        assert line in config, 'Unsafe or mismatched disposable fixture: ' + line
    original = ini.read_bytes()
    runtime = {'client': fixture / 'client/Beam.exe', 'server': fixture / 'server/beam-server.exe',
               'forwarder': args.forwarder, 'motion': args.motion}
    hashes = {name: digest(path) for name, path in runtime.items()}
    assert runtime['client'].resolve().is_relative_to(fixture) and runtime['server'].resolve().is_relative_to(fixture)
    dll_hashes = {path.name: digest(path) for path in (fixture / 'client').glob('*.dll')}
    stop_file = out / (args.label + '-stop.request')
    assert not stop_file.exists(), 'Fresh stop-file path required'
    frozen = general_settings(original, {'beamviewonly': 'true', 'beamclipboard': 'false', 'beamstartaudio': 'false',
                                          'beamoverlaybutton': 'true', 'beampip': 'false', 'mdns': 'false'})
    rows = []
    try:
        for index, mode in enumerate('ABBA'):
            if stop_file.exists():
                break
            assert all(digest(path) == hashes[name] for name, path in runtime.items()), 'Runtime changed during A/B'
            assert {path.name: digest(path) for path in (fixture / 'client').glob('*.dll')} == dll_hashes, 'Client DLLs changed during A/B'
            label = f'{args.label}-{mode.lower()}{index}'
            assert not (out / (label + '-hard.jsonl')).exists(), 'Fresh A/B label required'
            ini.write_bytes(frozen)
            env = os.environ.copy()
            env.pop(SWITCH, None)
            if mode == 'B':
                env[SWITCH] = '0'
            command = [sys.executable, str(Path(__file__).resolve()), '--run', '--root', str(args.root),
                       '--variant', args.variant, '--label', args.label, '--worker', label,
                       '--forwarder', str(args.forwarder), '--motion', str(args.motion),
                       '--seconds', str(args.seconds), '--seed', str(args.seed)]
            run_child(command, env, out / (label + '-launcher.log'), stop_file)
            assert all(digest(path) == hashes[name] for name, path in runtime.items()), 'Runtime changed during A/B step'
            rows.append(result(args, label, mode))
            assert rows[-1]['run']['binary_sha256'] == hashes, 'Worker runtime differs from frozen A/B'
            # Save each completed result so interruption cannot hide partial A/B.
            receipt.write_text(json.dumps(dict(complete=False, binary_sha256=hashes, client_dll_sha256=dll_hashes, rows=rows), indent=2), encoding='utf-8')
            print(label, 'comparable', rows[-1]['comparable'], 'CPU', rows[-1]['cpu_one_core_percent_after_15s'], flush=True)
    finally:
        ini.write_bytes(original)
    dimensions = [row['owned_window_dimensions'] for row in rows]
    complete = len(rows) == 4 and not stop_file.exists()
    comparable = complete and all(row['comparable'] for row in rows) and all(value == dimensions[0] for value in dimensions)
    summary = {}
    for mode in 'AB':
        selected = [row for row in rows if row['mode'] == mode]
        summary[mode] = {key: statistics.median(row[key] for row in selected) for key in
                         ('cpu_one_core_percent_after_15s', 'mcycles_per_s_after_15s',
                          'cpu_ms_per_rendered_frame', 'million_cycles_per_rendered_frame')
                        if selected and all(row[key] is not None for row in selected)}
    receipt.write_text(json.dumps(dict(complete=complete, comparable=comparable, ini_restored=digest(ini) == hashlib.sha256(original).hexdigest(),
                                       binary_sha256=hashes, client_dll_sha256=dll_hashes, summary=summary, rows=rows), indent=2), encoding='utf-8')
    print('Finished:', receipt, '; comparable:', comparable, flush=True)


if __name__ == '__main__':
    main()
