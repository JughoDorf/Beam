"""Actual server API/worker with a test-only helper: no adapter or core launch.

Requires a fresh disposable Beam copy, a pinned module with only its helper
replaced by tests/windows/easytier_setup_host.cc, and fixture credentials.
Never run this fixture helper inside an installed Beam module.
"""
from pathlib import Path
import json, os, time
import moonlight_accounts as fixture
root = Path(os.environ['BEAM_TEST_ROOT']).resolve()
assert root.is_relative_to(Path('C:/Temp')) and root.name.startswith('beam2-')
directory = root/'server/config/beam-easytier'
assert not (directory/'profile').exists()
process = None

def state(): return fixture.api('beam/easytier')['easytier']
def wait(predicate, limit=8):
    end = time.monotonic() + limit
    while time.monotonic() < end:
        value = state()
        if predicate(value): return value
        time.sleep(.05)
    raise AssertionError('Setup state timeout')

try:
    process = fixture.start()
    original = (root/'server/config/sunshine.conf').read_bytes()
    begin = time.monotonic(); result = fixture.api('beam/easytier', {'operation': 'setup'})['easytier']
    fixture.check(time.monotonic()-begin < 1 and result['setup']['busy'] and result['setup']['phase'] == 'checking',
                  'One click starts a server-owned job without waiting for the probe')
    for body in [{'operation': 'setup'}, {'operation': 'start'}, {'operation': 'nodes', 'peers': ''}, {'operation': 'export', 'peers': ''}]:
        fixture.check(fixture.web('/api/beam/easytier', body)[0] == 400, 'Concurrent setup mutation or export is rejected')
    # No follow-up request from the browser is necessary to configure and start.
    time.sleep(2.8)
    complete = wait(lambda value: value['setup']['phase'] == 'ready')
    fixture.check(complete['ready'] and complete['running'] and complete['enabled'] and
                  complete['settings']['peers'] == 'udp://fast.example:11010 tcp://backup.example:11010 tcp://slow.example:11010',
                  'Server saves the three fastest reachable unique nodes and completes the whole job')
    saved = (directory/'profile').read_bytes()
    fixture.check('secret' not in json.dumps(complete), 'Job status does not expose its network key')
    fixture.api('beam/easytier', {'operation': 'stop'}); wait(lambda value: not value['running'])
    fixture.api('beam/easytier', {'operation': 'start'}); wait(lambda value: value.get('ready'))
    fixture.check((directory/'profile').read_bytes() == saved, 'Stop/resume keeps the same identity and common nodes')
    fixture.api('beam/easytier', {'operation': 'stop'}); wait(lambda value: not value['running'])
    fixture.api('beam/easytier', {'operation': 'setup'}); fixture.api('beam/easytier', {'operation': 'stop'})
    cancelled = wait(lambda value: not value['setup']['busy'])
    fixture.check(cancelled['setup']['phase'] == 'cancelled' and not cancelled['running'] and (directory/'profile').read_bytes() == saved,
                  'Cancelling during a probe never replaces the existing profile or starts a network')
    wait(lambda value: not value.get('node_check', {}).get('checking'))
    marker = directory/'fixture-no-nodes'; marker.write_text('fixture')
    fixture.api('beam/easytier', {'operation': 'setup'}); failed = wait(lambda value: value['setup']['phase'] == 'failed')
    fixture.check(not failed['enabled'] and not failed['running'] and (directory/'profile').read_bytes() == saved,
                  'A failed probe preserves the previous profile and leaves the network disabled')
    marker.unlink()
    (directory/'fixture-runtime-fail').write_text('fixture')
    fixture.api('beam/easytier', {'operation': 'setup'}); failed = wait(lambda value: value['setup']['phase'] == 'failed')
    wait(lambda value: not value['running'])
    fixture.check(not failed['enabled'] and failed['setup']['error'], 'A failed runtime is stopped and autostart is removed')
    (directory/'fixture-runtime-fail').unlink()
    fixture.api('beam/easytier', {'operation': 'start'}); resumed = wait(lambda value: value.get('ready'))
    fixture.check(not resumed['setup']['error'], 'A successful retry clears the previous setup error')
    fixture.api('beam/easytier', {'operation': 'stop'}); wait(lambda value: not value['running'])
    fixture.check((root/'server/config/sunshine.conf').read_bytes() == original, 'One-click setup leaves Beam streaming configuration untouched')
    fixture.api('beam/easytier', {'operation': 'setup'})
    begin = time.monotonic(); fixture.POOL.submit(fixture.web, '/api/quit', {}); process.wait(8); process = None
    fixture.check(time.monotonic()-begin < 5, 'Graceful server shutdown joins its worker and stops the probe promptly')
    output = os.environ.get('BEAM_EASYTIER_SETUP_RESULTS')
    if output: Path(output).write_text(json.dumps({'passed': True, 'fixture_helper_only': True, 'adapter_created': False, 'checks': fixture.RESULTS}, indent=2), encoding='utf-8')
finally:
    if process is not None:
        try: fixture.api('beam/easytier', {'operation': 'stop'})
        finally: fixture.stop(process)
    fixture.POOL.shutdown(wait=True)
