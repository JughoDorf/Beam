"""Actual async no-TUN node selection on a disposable server/module copy.

Run AFTER easytier.py, with BEAM_TEST_ROOT=C:/Temp/beam2-* and a copied verified
optional module at server/easytier. No VPN adapter or installed Beam account.
"""
import json
import os
from pathlib import Path
import time
import moonlight_accounts as fixture

root = Path(os.environ['BEAM_TEST_ROOT']).resolve()
assert root.is_relative_to(Path('C:/Temp')) and root.name.startswith('beam2-')
profile = root/'server/config/beam-easytier/profile'
original = profile.read_bytes()
conf = root/'server/config/sunshine.conf'; stream = conf.read_bytes()
assert (root/'server/easytier/beam-easytier-host.exe').is_file()
process = fixture.start()
try:
    begin = time.monotonic()
    state = fixture.api('beam/easytier', {'operation': 'nodes', 'peers': ''})['easytier']
    fixture.check(time.monotonic() - begin < 2 and state['node_check']['checking'], 'Node selection is asynchronous and does not block the admin API')
    fixture.check(fixture.web('/api/beam/easytier', {'operation': 'start'})[0] == 400,
                  'Starting a VPN during an isolated node probe is rejected')
    fixture.check(fixture.web('/api/beam/easytier', {'operation': 'configure', 'settings': {'peers': '', 'listen': 11110, 'direct_only': False}})[0] == 400,
                  'Concurrent configuration cannot replace the shared pool during probing')
    deadline = time.monotonic() + 50
    while time.monotonic() < deadline:
        state = fixture.api('beam/easytier')['easytier']
        if not state['node_check']['checking']: break
        time.sleep(.2)
    assert not state['node_check']['checking'] and state['node_check']['recommended'], state
    fixture.check(not state['running'] and profile.read_bytes() == original and conf.read_bytes() == stream,
                  'Completed protocol checks do not create an adapter or modify profile/stream settings')
    fixture.check('secret' not in json.dumps(state) and not list(profile.parent.joinpath('node-check').rglob('*.toml')),
                  'Node status contains no network credentials and temporary probe keys are removed')
    old = fixture.api('beam/easytier', {'operation': 'invite', 'peers': 'udp://own.example:11110'})['invitation']
    chosen = state['node_check']['recommended']
    fixture.api('beam/easytier', {'operation': 'configure', 'settings': {'peers': chosen, 'listen': 11110, 'direct_only': False}})
    new = fixture.api('beam/easytier', {'operation': 'invite', 'peers': ''})['invitation']
    fixture.check(new['peers'] == chosen and all(old[k] == new[k] for k in ('network', 'secret', 'subnet', 'port')),
                  'Saving working nodes preserves identity and emits their exact common pool in v1 invitations')
    fixture.api('beam/easytier', {'operation': 'nodes', 'peers': 'tcp://unavailable.invalid:11010'})
    fixture.api('beam/easytier', {'operation': 'stop'})
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and fixture.api('beam/easytier')['easytier']['node_check']['checking']: time.sleep(.2)
    fixture.check(not fixture.api('beam/easytier')['easytier']['node_check']['checking'], 'Disconnect cancels node checks and their temporary processes')
    target = os.environ.get('BEAM_EASYTIER_RESULTS')
    if target: Path(target).write_text(json.dumps(fixture.RESULTS, indent=2), encoding='utf-8')
finally:
    fixture.stop(process)
    fixture.POOL.shutdown(wait=True)
