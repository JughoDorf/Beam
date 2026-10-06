"""Internet settings API on a disposable server; never enable real router mappings.

Prepare BEAM_TEST_ROOT/server with a runtime and config before running this test.
The standard fixture owns 47000/46995/47001/47100 and has UPnP disabled.
"""
import json
import os
import subprocess
import time
from pathlib import Path
import moonlight_accounts as fixture

root = Path(os.environ['BEAM_TEST_ROOT']).resolve()
conf = root / 'server/config/sunshine.conf'
process = None

def windows_hostname_login():
    """Exercise the shipping Windows client against localhost DNS and a real server.

    Optional: prepare BEAM_TEST_ROOT/client as a fresh portable runtime. Never use
    an installed client: the portable marker and empty settings are required.
    """
    client = root / 'client/Beam.exe'
    if not client.is_file():
        return
    assert (client.parent / 'portable.dat').is_file(), 'Only a disposable portable client is allowed'
    settings = client.parent / 'Beam/Beam.ini'
    assert not settings.exists(), 'Hostname login needs a fresh disposable client identity'
    previous = fixture.api('clients/list')['named_certs']
    before_viewers = sum(c.get('beam_user') == 'internet-viewer' for c in previous)
    env = {**os.environ, 'QT_QPA_PLATFORM': 'offscreen', 'BEAM_PASSWORD': 'Disposable-Viewer-Only'}
    with (root / 'client-hostname-login.log').open('wb') as log:
        peer = subprocess.Popen([str(client), 'pair', 'localhost:47000', '--user', 'internet-viewer'],
                                cwd=client.parent, env=env, stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 35
            while time.monotonic() < deadline:
                saved = settings.read_text(encoding='utf-8', errors='replace') if settings.is_file() else ''
                certificate_saved = 'srvcert=@ByteArray(' in saved or 'srvcert="@ByteArray(' in saved
                if 'manualaddress=localhost' in saved and 'beamuser=internet-viewer' in saved and certificate_saved:
                    break
                assert peer.poll() is None, 'Windows client exited before saving hostname login'
                time.sleep(.2)
            else:
                raise AssertionError('Windows hostname login timed out; inspect client-hostname-login.log')
            registered = fixture.api('clients/list')['named_certs']
            fixture.check(len(registered) == len(previous) + 1 and
                          sum(c.get('beam_user') == 'internet-viewer' for c in registered) == before_viewers + 1,
                          'Shipping Windows client authenticates via DNS hostname with the viewer account')
            fixture.check('manualaddress=localhost' in saved and 'manualport=47000' in saved,
                          'Windows keeps the DNS hostname and custom port instead of replacing them with an IP')
        finally:
            if peer.poll() is None:
                peer.terminate(); peer.wait(10)
    result = subprocess.run([str(client), 'list', 'localhost:47000', '--verbose'], cwd=client.parent,
                            env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=25)
    (root / 'client-hostname-reconnect.log').write_bytes(result.stdout + result.stderr)
    fixture.check(result.returncode == 0, 'Windows reconnects by hostname using the saved certificate')

try:
    process = fixture.start()
    fixture.check(fixture.web('/api/beam/internet', auth=False)[0] == 401, 'Internet state requires admin login')
    fixture.check(fixture.web('/api/beam/internet', {'upnp': True, 'address_family': 'both'}, auth=False)[0] == 401,
                  'Unauthenticated request cannot enable Internet access')
    fixture.check(fixture.web('/api/beam/internet/router', {}, auth=False)[0] == 401, 'Router probe requires admin login')
    code, _, raw = fixture.web('/internet')
    fixture.check(code == 200 and b'internetHost' in raw, 'Built Internet page is served by the real server')
    before = fixture.api('beam/internet')
    fixture.check(before['settings'] == {'upnp': False, 'address_family': 'ipv4'} and before['router']['phase'] == 'disabled',
                  'New installations retain disabled UPnP and perform no probe automatically')
    expected = {('TCP', 46995), ('TCP', 47000), ('TCP', 47021), ('UDP', 47009), ('UDP', 47010), ('UDP', 47011)}
    fixture.check({(p['protocol'], p['port']) for p in before['ports']} == expected, 'Port plan follows the actual custom Beam port family')
    fixture.check(all(p['port'] != 47001 for p in before['ports']), 'Admin web port is excluded from streaming instructions')
    original = conf.read_bytes()
    for invalid in [{'upnp': 'enabled', 'address_family': 'both'}, {'upnp': False, 'address_family': 'bad'},
                    {'upnp': False, 'address_family': 'ipv4\nport = 12345'}, {'upnp': False},
                    {'upnp': True, 'address_family': 'both', 'fec_percentage': 90}, [], None]:
        fixture.check(fixture.web('/api/beam/internet', invalid, method='POST')[0] == 400, 'Invalid Internet request rejected')
        fixture.check(conf.read_bytes() == original, 'Rejected request leaves configuration untouched')
    # Save enablement to the disposable file, never restart with it enabled.
    fixture.api('beam/internet', {'upnp': True, 'address_family': 'both'})
    pending = fixture.api('beam/internet')
    fixture.check(pending['settings']['upnp'] and not pending['running']['upnp'] and pending['restart_required'],
                  'Saving does not activate UPnP or interrupt a running session')
    fixture.check(fixture.api('config')['sunshine_name'] == 'Beam-Internet-fixture' and fixture.api('config')['dd_configuration_option'] == 'disabled',
                  'Internet settings preserve host/display configuration')
    fixture.api('beam/internet', {'upnp': False, 'address_family': 'both'})
    fixture.stop(process); process = None
    process = fixture.start()
    after = fixture.api('beam/internet')
    fixture.check(after['running']['address_family'] == 'both' and not after['running']['upnp'] and not after['restart_required'],
                  'IPv6 setting survives restart without enabling router changes')
    fixture.account('internet-viewer', control=False, password='Disposable-Viewer-Only')
    peer = fixture.Peer('Internet-PIN-check').begin(); peer.approve('internet-viewer')
    fixture.check(peer.finish().findtext('paired') == '1', 'Real Moonlight PIN pairing works with the new configuration')
    info = peer.device('/serverinfo')
    fixture.check(info.findtext('BeamUser') == 'internet-viewer' and info.findtext('BeamControl') == '0',
                  'Viewer account permissions still apply')
    fixture.check(peer.device('/beam/mode?view=0').get('status_code') == '403', 'Viewer cannot enable control')
    windows_hostname_login()
    output = os.environ.get('BEAM_INTERNET_RESULTS')
    if output: Path(output).write_text(json.dumps(fixture.RESULTS, ensure_ascii=False, indent=2), encoding='utf-8')
finally:
    if process is not None: fixture.stop(process)
    fixture.POOL.shutdown(wait=True)
