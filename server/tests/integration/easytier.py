"""Optional EasyTier API on a disposable Beam runtime without the VPN module.

Set BEAM_TEST_ROOT to a fresh C:/Temp/beam2-* test copy. This test never starts
EasyTier, changes a router or uses installed Beam accounts.
"""
import json
import os
import tomllib
from pathlib import Path
import moonlight_accounts as fixture

root = Path(os.environ['BEAM_TEST_ROOT']).resolve()
assert root.is_relative_to(Path('C:/Temp')) and root.name.startswith('beam2-')
conf = root / 'server/config/sunshine.conf'
profile = conf.parent / 'beam-easytier/profile'
assert not profile.exists(), 'Use a fresh disposable EasyTier profile'
assert not (root / 'server/easytier').exists(), 'The missing-module test must not launch a VPN'
process = None
try:
    process = fixture.start()
    original = conf.read_bytes()
    for body in [None, {'operation': 'configure', 'settings': {'peers': '', 'listen': 11010, 'direct_only': False}},
                 {'operation': 'invite', 'peers': ''}, {'operation': 'export', 'peers': ''}, {'operation': 'nodes', 'peers': ''},
                 {'operation': 'setup'}, {'operation': 'start'}, {'operation': 'stop'}]:
        fixture.check(fixture.web('/api/beam/easytier', body, auth=False)[0] == 401,
                      'EasyTier state, setup and invitations require admin login')
    initial = fixture.api('beam/easytier')['easytier']
    fixture.check(initial['supported'] and not any(initial[k] for k in ['configured', 'installed', 'running']),
                  'Fresh install is disabled and contains no optional runtime')
    fixture.check(fixture.web('/api/beam/easytier', {'operation': 'setup'})[0] == 400 and not profile.exists(),
                  'One-click setup without the module cannot create a profile or network adapter')
    invalid = [[], {}, {'peers': '', 'listen': '11010', 'direct_only': False},
               {'peers': '', 'listen': 11010.5, 'direct_only': False},
               {'peers': 'tcp://node:11010\nsecret=bad', 'listen': 11010, 'direct_only': False},
               {'peers': 'udp://node:0', 'listen': 11010, 'direct_only': False},
               {'peers': '', 'listen': 70000, 'direct_only': False},
               {'peers': '', 'listen': 11010, 'direct_only': 'false'},
               {'peers': '', 'listen': 11010, 'direct_only': False, 'upnp': True}]
    for settings in invalid:
        fixture.check(fixture.web('/api/beam/easytier', {'operation': 'configure', 'settings': settings})[0] == 400,
                      'Invalid setting or config injection rejected')
        assert not profile.exists() and conf.read_bytes() == original
    state = fixture.api('beam/easytier', {'operation': 'configure', 'settings':
                        {'peers': 'tcp://node.example:11010\nudp://backup.example:11010', 'listen': 11010, 'direct_only': True}})['easytier']
    fixture.check(state['configured'] and not state['running'] and state['address'].endswith(':47000'),
                  'Configuration creates a private profile without starting a network')
    saved = profile.read_bytes()
    fixture.check('secret' not in json.dumps(state) and 'network' not in state,
                  'Ordinary state excludes the network identity and key')
    fixture.check(len(state['node_defaults'].split()) > 1 and 'public.easytier.cn' not in state['node_defaults'],
                  'Fresh networks have a redundant pool without the unavailable old DNS name')
    fixture.check(fixture.web('/api/beam/easytier', {'operation': 'nodes', 'peers': ''})[0] == 400 and
                  profile.read_bytes() == saved and not (profile.parent / 'node-check').exists(),
                  'Node checking without the module is rejected and never changes the private network')
    code, headers, raw = fixture.web('/api/beam/easytier', {'operation': 'invite', 'peers': ''})
    invite = json.loads(raw)['invitation']
    fixture.check(code == 200 and headers.get('Cache-Control') == 'no-store' and len(invite['secret']) == 64,
                  'Explicit invitation contains the key and forbids caching')
    code, headers, raw = fixture.web('/api/beam/easytier', {'operation': 'export', 'peers': ''})
    exported = json.loads(raw); toml = tomllib.loads(exported['configuration'])
    (root / 'external-client.toml').write_text(exported['configuration'], encoding='utf-8')
    fixture.check(code == 200 and headers.get('Cache-Control') == 'no-store' and exported['filename'] == 'Beam-EasyTier-client.toml',
                  'External client export is authenticated and forbids caching')
    fixture.check(toml['dhcp'] and 'ipv4' not in toml and toml['routes'] == [invite['subnet'] + '/24'] and
                  toml['network_identity']['network_secret'] == invite['secret'] and toml['network_identity']['network_name'] == invite['network'] and
                  toml['listeners'] == ['udp://0.0.0.0:0'] and 'rpc_portal' not in toml and profile.read_bytes() == saved,
                  'External export preserves identity, uses DHCP and only routes the Beam subnet')
    fixture.check(toml['flags']['enable_encryption'] and not any(toml['flags'][key] for key in
                  ['enable_exit_node', 'accept_dns', 'enable_kcp_proxy', 'enable_quic_proxy', 'enable_udp_broadcast_relay']),
                  'Export retains encryption and transport policy without an internet exit or DNS override')
    own_export = tomllib.loads(fixture.api('beam/easytier', {'operation': 'export', 'peers': 'udp://beam.example:11010'})['configuration'])
    fixture.check(own_export['peer'] == [{'uri': 'udp://beam.example:11010'}] and profile.read_bytes() == saved,
                  'An external own-node bootstrap does not change the server profile')
    fixture.check(fixture.web('/api/beam/easytier', {'operation': 'export', 'peers': 'udp://node:11010\nsecret=bad'})[0] == 400,
                  'External export rejects bootstrap injection')
    fixture.check(fixture.web('/api/beam/easytier', {'operation': 'setup', 'extra': True})[0] == 400 and profile.read_bytes() == saved,
                  'One-click setup rejects unexpected fields and retains the saved identity')
    own = fixture.api('beam/easytier', {'operation': 'invite', 'peers': 'udp://beam.example:11010'})['invitation']
    fixture.check(own['peers'] == 'udp://beam.example:11010' and own['secret'] == invite['secret'] and profile.read_bytes() == saved,
                  'Own-node invitation does not make the server dial itself or change its key')
    fixture.check(fixture.web('/api/beam/easytier', {'operation': 'invite', 'peers': '--config-file=bad'})[0] == 400,
                  'Bootstrap injection in invitation rejected')
    fixture.check(fixture.web('/api/beam/easytier', {'operation': 'start'})[0] == 400 and
                  not (profile.parent / 'enabled').exists(), 'Missing optional module cannot activate a network')
    fixture.api('beam/easytier', {'operation': 'stop'})
    fixture.check(not fixture.api('beam/easytier')['easytier']['running'] and conf.read_bytes() == original,
                  'Stopping the optional module leaves all Beam stream settings untouched')
    fixture.api('beam/easytier', {'operation': 'configure', 'settings': {'peers': '', 'listen': 11110, 'direct_only': False}})
    replacement = fixture.api('beam/easytier', {'operation': 'invite', 'peers': 'udp://beam.example:11110'})['invitation']
    fixture.check(replacement['secret'] == invite['secret'] and replacement['subnet'] == invite['subnet'],
                  'Changing endpoints preserves the existing private network')
    fixture.check(fixture.web('/api/beam/easytier', {'operation': 'invite', 'peers': ''})[0] == 400,
                  'An own-node setup requires a reachable address in its invitation')
    fixture.account('easytier-viewer', password='Disposable-EasyTier-Viewer')
    peer = fixture.Peer('EasyTier-PIN-fixture').begin(); peer.approve('easytier-viewer')
    fixture.check(peer.finish().findtext('paired') == '1' and peer.device('/serverinfo').findtext('BeamControl') == '0',
                  'Moonlight PIN pairing retains the assigned viewer permissions')
    fixture.check(peer.device('/beam/mode?view=0').get('status_code') == '403', 'Private network cannot elevate Beam viewer rights')
    fixture.stop(process); process = None
    process = fixture.start()
    fixture.check(not fixture.api('beam/easytier')['easytier']['running'] and conf.read_bytes() == original,
                  'A configured but disabled network remains disabled after server restart')
    destination = os.environ.get('BEAM_EASYTIER_RESULTS')
    if destination: Path(destination).write_text(json.dumps(fixture.RESULTS, ensure_ascii=False, indent=2), encoding='utf-8')
finally:
    if process is not None: fixture.stop(process)
    fixture.POOL.shutdown(wait=True)
