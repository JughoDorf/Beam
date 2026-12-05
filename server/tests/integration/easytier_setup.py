"""Actual server API/worker with a test-only helper: no adapter or core launch.

Requires a fresh disposable Beam copy, a pinned module with only its helper
replaced by tests/windows/easytier_setup_host.cc, and fixture credentials.
Never run this fixture helper inside an installed Beam module.
"""
from pathlib import Path
import hashlib
import json, os, time
import moonlight_accounts as fixture
root = Path(os.environ['BEAM_TEST_ROOT']).resolve()
assert root.is_relative_to(Path('C:/Temp')) and root.name.startswith('beam2-')
directory = root/'server/config/beam-easytier'
assert not (directory/'profile').exists()
directory.mkdir(exist_ok=True)
reserved_id = directory/'reserved-id'
reserved_id.write_bytes(b'482913557')
process = None

def state(): return fixture.api('beam/easytier')['easytier']

def verify_identity(digits):
    profile = dict(line.split('=', 1) for line in (directory/'profile').read_text(encoding='ascii').splitlines())
    network = hashlib.sha256(b'beam-id-network-v1:' + digits).digest()
    secret = hashlib.sha256(b'beam-id-secret-v1:' + digits).hexdigest()
    return (
        profile['id'] == digits.decode('ascii') and
        profile['network'] == 'beam-' + network[:16].hex() and
        profile['secret'] == secret and
        profile['subnet'] == f'10.{160 + network[16] % 80}.{network[17]}.0'
    )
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
    fixture.check(state()['id'] == '482 913 557:47000' and reserved_id.read_bytes() == b'482913557',
                  'An existing reserved ID is visible and survives server startup')
    reserved_id.write_bytes(b'482913557\n')
    fixture.check(fixture.web('/api/beam/easytier')[0] == 400 and reserved_id.read_bytes() == b'482913557\n',
                  'A malformed reserved ID reports an error and stays intact')
    reserved_id.write_bytes(b'482913557')
    begin = time.monotonic(); result = fixture.api('beam/easytier', {'operation': 'setup'})['easytier']
    fixture.check(time.monotonic()-begin < 1 and result['setup']['busy'] and result['setup']['phase'] == 'checking',
                  'One click starts a server-owned job without waiting for the probe')
    for body in [{'operation': 'setup'}, {'operation': 'start'}, {'operation': 'nodes', 'peers': ''}, {'operation': 'export', 'peers': ''}]:
        fixture.check(fixture.web('/api/beam/easytier', body)[0] == 400, 'Concurrent setup mutation or export is rejected')
    # No follow-up request from the browser is necessary to configure and start.
    time.sleep(2.8)
    complete = wait(lambda value: value['setup']['phase'] == 'ready')
    # ID clients need a common rendezvous candidate. Keep every reachable node,
    # including one whose latency is unknown; invitation-only networks keep three.
    expected_peers = 'udp://fast.example:11010 tcp://backup.example:11010 tcp://slow.example:11010'
    if complete.get('id'): expected_peers += ' udp://unknown.example:11010'
    fixture.check(complete['ready'] and complete['running'] and complete['enabled'] and
                  complete['settings']['peers'] == expected_peers,
                  'Server ranks reachable unique nodes, preserves the ID rendezvous pool and completes the whole job')
    saved = (directory/'profile').read_bytes()
    fixture.check(complete['id'] == '482 913 557:47000' and verify_identity(b'482913557') and not reserved_id.exists(),
                  'Setup uses the reserved ID and the existing network derivation')
    fixture.check('secret' not in json.dumps(complete), 'Job status does not expose its network key')
    fixture.check(complete['external_ips'] == ['8.8.8.8', '2001:4860:4860::8888'] and
                  'private-fixture' not in json.dumps(complete),
                  'Only validated unique STUN addresses are exposed, not private node configuration or names')
    (directory/'network-info.json').write_text('not JSON', encoding='utf-8')
    optional = state()
    fixture.check(optional['external_ips'] == [] and optional['running'] and optional['ready'],
                  'Malformed optional IP diagnostics do not fail the network API')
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
    changed = fixture.api('beam/easytier', {'operation': 'id'})['easytier']
    digits = changed['id'].split(':')[0].replace(' ', '').encode('ascii')
    fixture.check(len(digits) == 9 and digits != b'482913557' and verify_identity(digits) and not changed['running'],
                  'Explicit ID rotation chooses a different compatible identity while the network is stopped')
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
