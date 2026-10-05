"""Beam 2.0 regression checks on disposable copies, loopback, view-only input.

Never uses the installed Beam or changes physical display modes. Clipboard tests
exercise denial paths only: the person's actual clipboard is neither read nor set.
"""
from pathlib import Path
import json, os, re, ssl, subprocess, time, shutil, urllib.request, urllib.error
import xml.etree.ElementTree as ET
from pin_handshake import pair_with_pin
from PIL import Image
import io

ROOT = Path(os.environ.get('BEAM_TEST_ROOT', str(Path(__file__).resolve().parent / 'test')))
SERVER = ROOT / 'server/beam-server.exe'
CLIENT = ROOT / 'client/Beam.exe'
CONF = ROOT / 'server/config'
BASE = 'https://127.0.0.1:47001'
results = []
ctx = ssl._create_unverified_context()
cookie = ''

def check(value, message):
    assert value, message
    results.append(message)
    print('PASS:', message, flush=True)

def web(path, data=None, auth=True):
    headers = {'Content-Type': 'application/json'}
    if auth and cookie: headers['Cookie'] = cookie
    req = urllib.request.Request(BASE + path, headers=headers, data=json.dumps(data).encode() if data is not None else None)
    try:
        with urllib.request.urlopen(req, context=ctx, timeout=8) as r:
            return r.status, r.headers, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.headers, e.read()

def save_user(control=True, displays=None, enabled=True, password=''):
    body = dict(old_name='codextest', name='codextest', control=control, displays=displays or [], enabled=enabled, silent=True, password=password)
    code, _, raw = web('/api/beam/users', body)
    assert code == 200 and json.loads(raw)['status'], raw

def client_call(*args, password=None, timeout=35):
    env = os.environ.copy()
    if password: env['BEAM_PASSWORD'] = password
    log = ROOT / ('client-' + args[0] + '.log')
    with log.open('wb') as out:
        if args[0] == 'pair':
            env['QT_QPA_PLATFORM'] = 'offscreen'
            offscreen = CLIENT.parent/'platforms/qoffscreen.dll'
            if not offscreen.exists():
                qt = Path(os.environ.get('QTDIR', str(Path.home()/'Qt/6.11.2/msvc2022_64')))
                shutil.copyfile(qt/'plugins/platforms/qoffscreen.dll', offscreen)
        previous_devices = len([c for c in json.loads(web('/api/clients/list')[2]).get('named_certs',[]) if c.get('beam_user') == 'codextest']) if args[0] == 'pair' else 0
        p = subprocess.Popen([str(CLIENT), *args], cwd=CLIENT.parent, env=env, stdout=out, stderr=out)
        if args[0] == 'pair':
            # CLI pairing shows an OK dialog on success. Verify actual registration rather than dismissing UI.
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline and p.poll() is None:
                devices = [c for c in json.loads(web('/api/clients/list')[2]).get('named_certs',[]) if c.get('beam_user') == 'codextest']
                if len(devices) > previous_devices:
                    time.sleep(2)
                    p.terminate(); p.wait(10)
                    return 0
                time.sleep(.2)
        try: p.wait(timeout)
        except subprocess.TimeoutExpired:
            p.terminate(); p.wait(10)
            raise AssertionError('Test client did not finish ' + args[0])
    return p.returncode

def identity():
    ini = (CLIENT.parent / 'Beam/Beam.ini').read_text(encoding='utf-8-sig')
    for key, filename in [('certificate', 'client.pem'), ('key', 'client.key')]:
        m = re.search(r'^' + key + r'="?@ByteArray\((.*)\)"?$', ini, re.M)
        assert m, 'No disposable client identity: ' + key
        text = m.group(1).encode('latin-1').decode('unicode_escape')
        (ROOT / filename).write_text(text, encoding='ascii')
    c = ssl._create_unverified_context()
    c.load_cert_chain(ROOT / 'client.pem', ROOT / 'client.key')
    return c

def device(path, data=None):
    req = urllib.request.Request('https://127.0.0.1:46995' + path, data=data)
    try:
        with urllib.request.urlopen(req, context=device_ctx, timeout=8) as r: return r.status, r.read()
    except urllib.error.HTTPError as e: return e.code, e.read()

def xml(path):
    code, data = device(path)
    assert code == 200, (code, path)
    return ET.fromstring(data)

processes = []
try:
    subprocess.run([str(SERVER), '--beam-defaults'], cwd=SERVER.parent, check=True, stdout=subprocess.DEVNULL)
    initial_users = json.loads((CONF / 'beam_users.json').read_text())
    setup = ROOT / 'setup.txt'
    setup.parent.mkdir(parents=True, exist_ok=True)
    setup.write_text('admin\nTestAdmin-2-Ж\n', encoding='utf-16')
    subprocess.run([str(SERVER), '--beam-setup', str(setup)], cwd=SERVER.parent, check=True, stdout=subprocess.DEVNULL)
    check(not setup.exists(), 'Installer password file consumed and deleted (UTF-16, Unicode password)')
    subprocess.run([str(SERVER), '--beam-defaults'], cwd=SERVER.parent, check=True, stdout=subprocess.DEVNULL)
    final_users = json.loads((CONF / 'beam_users.json').read_text())
    check(next(u for u in initial_users['users'] if u['name']=='user') == next(u for u in final_users['users'] if u['name']=='user'), 'Existing viewer account preserved by setup/defaults')
    log = (ROOT / 'server.log').open('wb')
    server = subprocess.Popen([str(SERVER), 'port=47000'], cwd=SERVER.parent, stdout=log, stderr=log)
    processes.append(server)
    deadline = time.monotonic() + 35
    while time.monotonic() < deadline:
        try:
            if web('/api/beam/users', auth=False)[0] == 401: break
        except OSError: pass
        time.sleep(.3)
    check(server.poll() is None, 'Disposable server running on test ports')
    check(web('/api/beam/users', auth=False)[0] == 401, 'User API rejects unauthenticated requests')
    check(web('/api/login', dict(username='admin',password='wrong'), auth=False)[0] == 401, 'Incorrect web password rejected')
    code, headers, _ = web('/api/login', dict(username='admin',password='TestAdmin-2-Ж'), auth=False)
    check(code == 200, 'Installer Unicode admin password authenticates')
    cookie = headers.get('Set-Cookie').split(';')[0]
    check('HttpOnly' in headers.get('Set-Cookie'), 'Web session cookie is HttpOnly')
    for path in ['/api/beam/screens', '/api/beam/notifications']:
        check(web(path, auth=False)[0] == 401, path + ' rejects unauthenticated requests')
    check(json.loads(web('/api/configLocale')[2])['locale'] == 'ru', 'Default web language is Russian')
    config = json.loads(web('/api/config')[2])
    check(config['origin_web_ui_allowed'] == 'wan' and config['port'] == '47000', 'Default web scope is any network; disposable test port is preserved')
    screens = json.loads(web('/api/beam/screens')[2])
    check(screens['status'] and all('refresh' in d and 'x' in d and 'y' in d for d in screens['displays']), 'Screens API includes geometry and refresh rates')
    check('ready' in screens['virtual'] and 'status_text' in screens['virtual'], 'Virtual display status is reported')
    conf_file = CONF / 'sunshine.conf'
    original_conf = conf_file.read_text(encoding='utf-8')
    # Legacy blank display values may contain spaces after the config separator.
    blank_conf = re.sub(r'^dd_manual_(resolution|refresh_rate)\s*=.*$', '', original_conf, flags=re.M)
    conf_file.write_text(blank_conf + '\ndd_manual_resolution = \t \ndd_manual_refresh_rate = \t \n', encoding='utf-8')
    legacy_screens = json.loads(web('/api/beam/screens')[2])['settings']
    check(legacy_screens['dd_manual_resolution'] == '1920x1080' and legacy_screens['dd_manual_refresh_rate'] == '60', 'Legacy whitespace-only display settings remain editable')
    conf_file.write_text(original_conf, encoding='utf-8')
    body = dict(fallback_mode='1600x900x60', headless_mode=False, isolated_virtual_display_option=False, port=1)
    code, _, raw = web('/api/beam/screens', body)
    check(code == 200 and json.loads(raw)['restart_required'], 'Screen settings save requires restart and changes no live topology')
    saved_conf = conf_file.read_text(encoding='utf-8')
    check('port = 47000' in saved_conf and 'dd_configuration_option = disabled' in saved_conf, 'Screen settings preserve network and capture configuration')
    body['fallback_mode'] = '1600x900x0'
    check(web('/api/beam/screens', body)[0] == 400 and conf_file.read_text(encoding='utf-8') == saved_conf, 'Invalid screen settings leave configuration unchanged')
    conf_file.write_text(original_conf, encoding='utf-8')
    notifications = json.loads(web('/api/beam/notifications')[2])['notifications']
    check(web('/api/beam/notifications', dict(beam=False, moonlight=True))[0] == 200, 'Connection notifications are configurable independently')
    check(json.loads(web('/api/beam/notifications')[2])['notifications'] == dict(beam=False, moonlight=True, connected=True, disconnected=True), 'Notification settings persist')
    check(web('/api/beam/notifications', dict(beam='false', moonlight=True))[0] == 400, 'Notification API rejects malformed values')
    web('/api/beam/notifications', notifications)
    check(web('/api/otp', dict(passphrase='disabled'))[0] in (400,404), 'OTP API is removed')
    check(json.loads(web('/api/pin', dict(pin='not-a-pin', name='test'))[2])['status'] is False, 'PIN API rejects an invalid code')
    pair_with_pin(web)
    clients = json.loads(web('/api/clients/list')[2])['named_certs']
    pin_client = next(c for c in clients if c['name'] == 'Beam-PIN-test')
    check(not pin_client.get('beam_user'), 'Real Moonlight PIN handshake succeeds independently of Beam accounts')
    update = dict(uuid=pin_client['uuid'], name=pin_client['name'], perm=0x07000000, display_mode='', do=[], undo=[], enable_legacy_ordering=True, allow_client_commands=False, always_use_virtual_display=False)
    check(json.loads(web('/api/clients/update', update)[2])['status'], 'PIN device rights can be saved through the users panel API')
    check(json.loads(web('/api/clients/unpair', dict(uuid=pin_client['uuid']))[2])['status'], 'Individual PIN device can be removed')

    code, _, raw = web('/api/beam/users')
    users = json.loads(raw)
    check(all(not any(k in u for k in ('key','salt','password')) for u in users['users']), 'User API does not expose password material')
    code, _, raw = web('/api/beam/users', dict(name='codextest',password='TestClient2',control=False,displays=[],enabled=True,silent=True))
    check(json.loads(raw)['status'], 'Create independent test viewer through API')
    check(client_call('pair','127.0.0.1:47000','--user','codextest',password='TestClient2') == 0, 'Actual Beam 2.0 client logs in through password handshake')
    device_ctx = identity()
    info = xml('/serverinfo?uniqueid=codex-regression')
    check(info.findtext('BeamUser') == 'codextest' and info.findtext('BeamControl') == '0', 'Viewer login has no control rights')
    apps = xml('/applist').findall('App')
    physical = [a for a in apps if a.findtext('BeamVirtual') != '1']
    check(bool(physical) and not any(a.findtext('BeamVirtual')=='1' for a in apps), 'Viewer sees physical screens only')
    check(all(a.findtext('BeamAll') != '1' for a in apps), 'No all-screens streaming mode')
    check(all(a.findtext('BeamName','').startswith('Экран') for a in physical), 'Screen names do not identify monitor models')
    appid, title = physical[0].findtext('ID'), physical[0].findtext('AppTitle')
    check(info.findtext('BeamPreviewSupported') == '1' and info.findtext('BeamActiveSessions') == '0', 'Server reports preview support and actual session state')
    code, idle_preview = device('/beam/preview?appid=' + appid)
    check(code == 200 and idle_preview.startswith(b'\xff\xd8'), 'Viewer receives a JPEG only for an allowed physical screen')
    image = Image.open(io.BytesIO(idle_preview))
    check(max(image.size) <= 256 and len(idle_preview) <= 128 * 1024, 'Preview is bounded to 256 pixels and 128 KiB')
    check(device('/beam/preview?appid=' + appid)[1] == idle_preview, 'Immediate preview requests reuse the server cache')

    save_user(control=False, displays=['unavailable-screen'])
    check(not xml('/applist').findall('App'), 'Screen restriction filters paired client list immediately')
    check(device('/beam/preview?appid=' + appid)[0] == 403, 'Preview cannot bypass display restrictions, including cached images')
    denied = xml('/launch?appid='+appid)
    check(denied.get('status_code') == '403', 'Launch cannot bypass screen restrictions')
    save_user(control=True)
    check(xml('/serverinfo?uniqueid=codex-regression').findtext('BeamControl') == '1', 'Account rights update applied to existing login')
    stream_log = (ROOT / 'client-stream.log').open('wb')
    stream = subprocess.Popen([str(CLIENT),'stream','127.0.0.1:47000',title,'--view-only','--720','--fps','60','--bitrate','10000','--display-mode','windowed','--audio-on-host'],cwd=CLIENT.parent,stdout=stream_log,stderr=stream_log)
    processes.append(stream)
    deadline = time.monotonic() + 35
    connected = False
    while time.monotonic() < deadline and stream.poll() is None:
        code,_,raw = web('/api/clients/list')
        connected = any(c.get('beam_user')=='codextest' and c.get('connected') for c in json.loads(raw).get('named_certs',[]))
        if connected: break
        time.sleep(.4)
    check(connected, 'Real 720p60 stream established in view-only mode')
    time.sleep(18)
    check(stream.poll() is None, '720p60 stream stays active for eighteen seconds before permission changes')
    check(device('/beam/preview?appid=' + appid)[1] == idle_preview, 'Active stream suppresses new preview capture even after cache interval expires')
    check(xml('/serverinfo').findtext('BeamActiveSessions') == '1', 'Active session state is visible to the client card')

    stats_log = (CONF / 'sunshine.log').read_text(encoding='utf-8', errors='replace') if (CONF / 'sunshine.log').exists() else (ROOT/'server.log').read_text(encoding='utf-8',errors='replace')
    fps = [float(n) for n in re.findall(r'Beam: stream to .*?: ([0-9.]+) fps', stats_log)]
    check(bool(fps) and max(fps)>50, 'Server reports sustained video frames: ' + str(fps))
    # A second client requests 120 while the first client's 60-FPS stream remains active.
    first_client = CLIENT
    second_dir = ROOT/'client120'
    shutil.copytree(first_client.parent,second_dir,dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns('Beam','Moonlight Game Streaming Project','cache','boxart','*.log','portable.dat'))
    (second_dir/'portable.dat').touch(); (second_dir/'Beam').mkdir(exist_ok=True)
    (second_dir/'Beam/Beam.ini').write_text('[General]\nmdns=false\nbeamviewonly=true\nbeamclipboard=false\nwindowmode=2\n',encoding='utf-8')
    CLIENT=second_dir/'Beam.exe'
    check(client_call('pair','127.0.0.1:47000','--user','codextest',password='TestClient2') == 0, 'Second independent client logs in while 60 FPS stream is active')
    second_log=(ROOT/'client-120-stream.log').open('wb')
    second=subprocess.Popen([str(CLIENT),'stream','127.0.0.1:47000',title,'--view-only','--720','--fps','120','--bitrate','20000','--display-mode','windowed','--audio-on-host'],cwd=CLIENT.parent,stdout=second_log,stderr=second_log)
    processes.append(second)
    deadline=time.monotonic()+35
    while time.monotonic()<deadline and second.poll() is None:
        if xml('/serverinfo').findtext('BeamActiveSessions')=='2': break
        time.sleep(.3)
    check(second.poll() is None and xml('/serverinfo').findtext('BeamActiveSessions')=='2', '60 and 120 FPS streams coexist')
    time.sleep(18)
    shared_log=(ROOT/'server.log').read_text(encoding='utf-8',errors='replace')
    check('shared capture target changed from 60 to 120 FPS' in shared_log, 'Second 120 FPS stream raises shared capture cadence without restarting first stream')
    check('Video stream is 1280x720x120' in (ROOT/'client-120-stream.log').read_text(encoding='utf-8',errors='replace'), 'Second client negotiates actual 120 FPS video mode')
    rates=[float(n) for n in re.findall(r'Beam: stream to .*?: ([0-9.]+) fps',shared_log)]
    check(rates and max(rates)>90, '120 FPS stream delivers above 90 FPS while first stream stays at 60: ' + str(rates))
    check(stream.poll() is None, 'Original 60 FPS client continues streaming without reconnect')
    second.terminate(); second.wait(10)
    CLIENT=first_client
    deadline=time.monotonic()+8
    while time.monotonic()<deadline:
        shared_log=(ROOT/'server.log').read_text(encoding='utf-8',errors='replace')
        if 'shared capture target changed from 120 to 60 FPS' in shared_log: break
        time.sleep(.3)
    check('shared capture target changed from 120 to 60 FPS' in shared_log, 'Capture returns to remaining 60 FPS demand after faster client leaves')
    check(stream.poll() is None, 'Remaining client stays active after capture rate reduction')
    check(json.loads(web('/api/beam/moonlight', dict(enabled=False))[2])['status'], 'Moonlight can be disabled while Beam is streaming')
    time.sleep(.3)
    check(stream.poll() is None and xml('/applist').get('status_code') == '200', 'Disabling Moonlight preserves the active Beam password session')
    web('/api/beam/moonlight', dict(enabled=True))
    check(device('/actions/clipboard?type=text')[0] == 403, 'View-only stream cannot read host clipboard')
    check(device('/actions/clipboard?type=text', b'THIS MUST NOT REACH CLIPBOARD')[0] == 403, 'View-only stream cannot write host clipboard')
    save_user(control=True)
    check(device('/actions/clipboard?type=text')[0] == 403, 'Account grant update preserves client view-only restriction')
    save_user(control=False, displays=['unavailable-screen'])
    check(xml('/resume?rikey=00000000000000000000000000000000&rikeyid=1&beamview=1').get('status_code') in ('403','503'), 'Resume cannot rejoin a screen excluded by account permissions')
    save_user(control=False)
    check(xml('/beam/mode?view=0').get('status_code')=='403', 'Viewer account cannot turn control on')
    save_user(control=False, enabled=False)
    check(xml('/applist').get('status_code') == '401', 'Disabled user certificate is logged out')
    check(web('/api/beam/users/delete',dict(name='codextest'))[0] == 200, 'Delete test account')
    check(web('/api/beam/users',dict(name='invalid',password='',control=True))[0]==200, 'Invalid account request handled without crashing')
    print('ALL CHECKS PASSED', flush=True)
finally:
    for p in reversed(processes):
        if p.poll() is None:
            p.terminate()
            try: p.wait(10)
            except subprocess.TimeoutExpired: p.kill(); p.wait(5)
    (ROOT/'integration-results.json').write_text(json.dumps(results,ensure_ascii=False,indent=2),encoding='utf-8')
