"""Real Moonlight PIN handshakes on a disposable Beam copy.

Set BEAM_TEST_ROOT to an ASCII directory containing server/beam-server.exe and its
runtime. No installed service, physical display mode or real clipboard is changed.
The fixture owns ports 47000/46995/47001 and the compatibility test port 47100.
"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from copy import copy
import ctypes
from ctypes import wintypes
from datetime import datetime, timedelta, timezone
from pathlib import Path
import hashlib, json, os, socket, ssl, subprocess, time, urllib.parse, urllib.request
import urllib.error, xml.etree.ElementTree as ET
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.x509.oid import NameOID

ROOT = Path(os.environ['BEAM_TEST_ROOT']).resolve()
SERVER = ROOT/'server/beam-server.exe'
CONF = SERVER.parent/'config'
COOKIE = ''
RESULTS = []
CTX = ssl._create_unverified_context()
POOL = ThreadPoolExecutor(max_workers=20)

def check(condition, name):
    assert condition, name
    RESULTS.append(name)
    print('PASS:', name, flush=True)

def web(path, data=None, auth=True, method=None):
    headers = {'Content-Type': 'application/json'}
    if auth and COOKIE: headers['Cookie'] = COOKIE
    request = urllib.request.Request('https://127.0.0.1:47001'+path, headers=headers,
        data=None if data is None else json.dumps(data).encode(), method=method)
    try:
        with urllib.request.urlopen(request, context=CTX, timeout=10) as response:
            return response.status, response.headers, response.read()
    except urllib.error.HTTPError as error: return error.code, error.headers, error.read()

def api(path, data=None, method=None):
    code, _, raw = web('/api/'+path, data, method=method)
    assert code == 200, (path,code,raw)
    result = json.loads(raw)
    assert result.get('status',True), (path,result)
    return result

def account(name, control=False, enabled=True, displays=None, password=''):
    return api('beam/users', dict(name=name, old_name=name if not password else '',
        password=password, control=control, enabled=enabled, silent=True, displays=displays or []))

class Peer:
    def __init__(self, name, port=47100, reported_name=None, uid=None, expired=False):
        self.name, self.port, self.uid = name, port, uid or os.urandom(8).hex()
        self.reported_name = name if reported_name is None else reported_name
        self.key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, 'Disposable Beam PIN test')])
        now = datetime.now(timezone.utc)
        valid_from = now - (timedelta(days=2) if expired else timedelta(minutes=1))
        valid_until = now + timedelta(days=-1 if expired else 1)
        self.cert = x509.CertificateBuilder().subject_name(subject).issuer_name(subject).public_key(self.key.public_key()).serial_number(x509.random_serial_number()).not_valid_before(valid_from).not_valid_after(valid_until).sign(self.key,hashes.SHA256())
        self.pem = self.cert.public_bytes(serialization.Encoding.PEM)
        self.salt, self.pin = os.urandom(16), '2468'
        self.aes = hashlib.sha256(self.salt+self.pin.encode()).digest()[:16]
        cert_path, key_path = ROOT/(name+'.pem'), ROOT/(name+'.key')
        cert_path.write_bytes(self.pem)
        key_path.write_bytes(self.key.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,serialization.NoEncryption()))
        self.ctx = ssl._create_unverified_context(); self.ctx.load_cert_chain(cert_path,key_path)
    def exchange(self, **parameters):
        query = urllib.parse.urlencode(dict(uniqueid=self.uid, devicename=self.reported_name, **parameters))
        with urllib.request.urlopen(f'http://127.0.0.1:{self.port}/pair?'+query,timeout=15) as response:
            return ET.fromstring(response.read())
    def begin(self):
        self.pending = POOL.submit(self.exchange, phrase='getservercert',salt=self.salt.hex(),clientcert=self.pem.hex())
        deadline=time.monotonic()+5
        while time.monotonic()<deadline:
            requests=api('beam/moonlight')['requests']
            match=next((r for r in requests if r.get('device',{}).get('id')==hashlib.sha256(self.pem).hexdigest()),None)
            if match: self.id=match['id']; return self
            if self.pending.done(): raise AssertionError(ET.tostring(self.pending.result()))
            time.sleep(.05)
        raise AssertionError('Pending PIN request missing')
    def approve(self, user, pin=None, name=None):
        return api('beam/moonlight/pin',dict(pairing_id=self.id,user=user,pin=pin or self.pin,name=self.name if name is None else name))
    def crypt(self, value, encrypt):
        cipher=Cipher(algorithms.AES(self.aes),modes.ECB())
        operation=cipher.encryptor() if encrypt else cipher.decryptor()
        return operation.update(value)+operation.finalize()
    def finish(self, wrong_pin=False):
        response=self.pending.result(5)
        assert response.get('status_code')=='200', ET.tostring(response)
        server_cert=x509.load_pem_x509_certificate(bytes.fromhex(response.findtext('plaincert')))
        challenge=os.urandom(16)
        response=self.exchange(clientchallenge=self.crypt(challenge,True).hex())
        decoded=self.crypt(bytes.fromhex(response.findtext('challengeresponse')),False)
        client_secret=os.urandom(16)
        proof=hashlib.sha256(decoded[32:48]+self.cert.signature+client_secret).digest()
        response=self.exchange(serverchallengeresp=self.crypt(proof,True).hex())
        secret=bytes.fromhex(response.findtext('pairingsecret'))
        server_cert.public_key().verify(secret[16:],secret[:16],padding.PKCS1v15(),hashes.SHA256())
        if not wrong_pin: assert hashlib.sha256(challenge+server_cert.signature+secret[:16]).digest()==decoded[:32]
        proof=client_secret+self.key.sign(client_secret,padding.PKCS1v15(),hashes.SHA256())
        return self.exchange(clientpairingsecret=proof.hex())
    def http(self, path):
        try:
            with urllib.request.urlopen('https://127.0.0.1:46995'+path,context=self.ctx,timeout=10) as response:
                return response.status, response.read()
        except urllib.error.HTTPError as error: return error.code, error.read()
    def device(self, path):
        return ET.fromstring(self.http(path)[1])


def check_device_tls(peer):
    minimum, maximum = peer.ctx.minimum_version, peer.ctx.maximum_version
    try:
        for version in (ssl.TLSVersion.TLSv1_2, ssl.TLSVersion.TLSv1_3):
            peer.ctx.minimum_version = version
            peer.ctx.maximum_version = version
            reply = peer.device('/serverinfo?' + urllib.parse.urlencode({'uniqueid': peer.uid}))
            check(reply.get('status_code') == '200' and reply.findtext('PairStatus') == '1',
                  f'{version.name} retains the paired device identity')
    finally:
        peer.ctx.minimum_version = minimum
        peer.ctx.maximum_version = maximum


def start():
    global COOKIE
    log=(ROOT/'moonlight-server.log').open('ab')
    process=subprocess.Popen([str(SERVER)],cwd=SERVER.parent,stdout=log,stderr=log)
    log.close()
    deadline=time.monotonic()+40
    while time.monotonic()<deadline and process.poll() is None:
        try:
            code, headers, _ = web('/api/login',dict(username='admin',password='Disposable-Test-207'),auth=False)  # gitleaks:allow -- public password for this disposable fixture only
            if code==200:
                COOKIE=headers.get('Set-Cookie').split(';')[0]
                return process
        except OSError: pass
        time.sleep(.2)
    process.terminate(); process.wait(10)
    raise AssertionError('Disposable server did not start')

def stop(process):
    process.terminate(); process.wait(12)

@contextmanager
def deny_state_replacement(path):
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateFileW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
        wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
    ]
    kernel.CreateFileW.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    generic_read, file_share_read, open_existing, normal_file = 0x80000000, 1, 3, 0x80
    handle = kernel.CreateFileW(str(path), generic_read, file_share_read, None, open_existing, normal_file, None)
    if handle == ctypes.c_void_p(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        yield
    finally:
        kernel.CloseHandle(handle)

def main():
    process=None
    try:
        assert ROOT.is_relative_to(Path('C:/Temp')) and ROOT.name.startswith('beam2-'), 'Use a dedicated temporary test copy'
        CONF.mkdir(exist_ok=True)
        (CONF/'sunshine.conf').write_text('sunshine_name = Beam-PIN-Codex-test\nport = 47000\nmoonlight_compatibility_port = 47100\nupnp = disabled\ndd_configuration_option = disabled\nmin_log_level = 0\nenable_discovery = disabled\nsystem_tray = disabled\nkeyboard = disabled\nmouse = disabled\ncontroller = disabled\n',encoding='utf-8')
        subprocess.run([str(SERVER),'--beam-defaults'],cwd=SERVER.parent,check=True,stdout=subprocess.DEVNULL)
        setup=ROOT/'setup.txt'; setup.write_text('admin\nDisposable-Test-207\n',encoding='utf-16')
        subprocess.run([str(SERVER),'--beam-setup',str(setup)],cwd=SERVER.parent,check=True,stdout=subprocess.DEVNULL)
        # Emulate upgrading the 2.0.5 account store, which has no Moonlight toggle.
        store=CONF/'beam_users.json'; data=json.loads(store.read_text()); data.pop('moonlight',None); store.write_text(json.dumps(data))
        process=start()
        check(api('beam/moonlight')['enabled'], 'Moonlight defaults ON when upgrading an existing account store')
        check(api('beam/moonlight')['compatibility_listening'], 'Additional discovery/PIN listener starts on its separate port')
        for path in ['beam/moonlight','beam/moonlight/pin','beam/moonlight/client']:
            check(web('/api/'+path, {} if path!='beam/moonlight' else None, auth=False)[0]==401,path+' requires web authentication')
        with urllib.request.urlopen('http://127.0.0.1:47100/serverinfo') as response: info=ET.fromstring(response.read())
        check(info.findtext('HttpsPort')=='46995' and info.findtext('ExternalPort')=='47000','Compatibility discovery advertises the actual Beam TLS/streaming port family')
        try: urllib.request.urlopen('http://127.0.0.1:47100/api/beam/users'); exposed=True
        except urllib.error.HTTPError as error: exposed=error.code!=404
        check(not exposed,'Compatibility listener exposes no web administration API')
        account('pin-viewer',password='Viewer-Test-207'); account('pin-control',control=True,password='Control-Test-207')
        first=Peer('PIN-viewer').begin(); second=Peer('PIN-controller').begin()
        check(len(api('beam/moonlight')['requests'])==2,'Two simultaneous PIN requests are distinguished by pairing ID')
        check(not json.loads(web('/api/pin',dict(pin='2468',name='ambiguous'))[2])['status'],'Legacy PIN submission refuses ambiguous simultaneous requests')
        check(not json.loads(web('/api/beam/moonlight/pin',dict(pairing_id=first.id,pin='2468',user='missing'))[2])['status'],'Unknown account does not approve a pending device')
        second.approve('pin-control'); check(second.finish().findtext('paired')=='1','Second request can finish before the first with controller account rights')
        first.approve('pin-viewer'); check(first.finish().findtext('paired')=='1','Standard PIN handshake completes with a selected viewer account')
        check_device_tls(first)
        devices=api('clients/list')['named_certs']; viewer=next(c for c in devices if c['name']==first.name); controller=next(c for c in devices if c['name']==second.name)
        check(viewer['moonlight'] and viewer['beam_user']=='pin-viewer' and viewer['perm']==0x07000000,'PIN device is tagged Moonlight and inherits viewer rights')
        check(controller['perm']&0x1f00==0x1f00 and controller['beam_user']=='pin-control','Controller inherits input rights without client command execution')
        check(not controller['allow_client_commands'],'Account-linked PIN device cannot execute arbitrary client commands')
        check(first.device('/beam/mode?view=0').get('status_code')=='403','Viewer cannot enable control')
        check(first.http('/actions/clipboard?type=text')[0]==401,'Viewer cannot read the real clipboard')
        screen_id=first.device('/applist').findtext('App/ID')
        assert screen_id, 'Test requires a physical screen'
        account('pin-viewer',displays=['disposable-no-such-screen'])
        check(not first.device('/applist').findall('App'),'Assigned screen restriction applies to Moonlight app list')
        check(first.device('/launch?appid='+screen_id+'&rikey=00000000000000000000000000000000&rikeyid=1').get('status_code')=='403','Disallowed physical screen cannot be launched')
        account('pin-viewer',control=True)
        changed=next(c for c in api('clients/list')['named_certs'] if c['uuid']==viewer['uuid'])
        check(changed['perm']&0x1f00==0x1e00,'Desktop control changes propagate without granting the independent gamepad permission')
        api('beam/moonlight/client',dict(uuid=viewer['uuid'],user='pin-control',name='PIN-reassigned'))
        check(next(c for c in api('clients/list')['named_certs'] if c['uuid']==viewer['uuid'])['beam_user']=='pin-control','Existing PIN device can be reassigned to a Beam account')
        wrong=Peer('PIN-wrong').begin(); wrong.approve('pin-control',pin='1357')
        check(wrong.finish(wrong_pin=True).findtext('paired')=='0','Incorrect PIN fails cryptographic verification and creates no device')
        check(all(c['name']!='PIN-wrong' for c in api('clients/list')['named_certs']),'Wrong PIN does not register an authorized device')
        rejected=Peer('PIN-rejected').begin(); api('beam/moonlight/pin',dict(pairing_id=rejected.id),method='DELETE')
        check(rejected.pending.result().get('status_code')=='403','Rejected pending request receives an explicit failure')
        pending=Peer('PIN-disabled').begin(); api('beam/moonlight',dict(enabled=False))
        check(pending.pending.result().get('status_code')=='403','Disabling Moonlight cancels its pending PIN request')
        check(first.device('/applist').get('status_code')=='401','Disabling Moonlight rejects an already paired PIN certificate')
        check(len(api('clients/list')['named_certs'])==2,'Disabling Moonlight preserves paired devices')
        stop(process); process=None; process=start()
        check(not api('beam/moonlight')['enabled'],'Explicit Moonlight OFF persists across restart')
        api('beam/moonlight',dict(enabled=True))
        check(first.device('/applist').get('status_code')=='200','Re-enabling Moonlight restores paired device access after restart')
        check(next(c for c in api('clients/list')['named_certs'] if c['uuid']==viewer['uuid'])['beam_user']=='pin-control','Account association persists across restart')
        account('pin-control',enabled=False)
        check(first.device('/applist').get('status_code')=='401','Disabling the assigned account revokes PIN device access')
        stop(process); process=None
        with socket.socket() as occupied:
            occupied.bind(('0.0.0.0',47100)); occupied.listen()
            process=start()
            deadline=time.monotonic()+4
            while time.monotonic()<deadline and not api('beam/moonlight')['compatibility_error']: time.sleep(.1)
            state=api('beam/moonlight')
            check(not state['compatibility_listening'] and state['compatibility_error']=='port_unavailable','Occupied compatibility port reports a fallback rather than stopping Beam')
            with urllib.request.urlopen('http://127.0.0.1:47000/serverinfo') as response: root=ET.fromstring(response.read())
            check(root.get('status_code')=='200','Main Beam listener remains operational when compatibility port is occupied')
        stop(process); process=None; process=start()
        account('pin-control',control=True,enabled=True)
        named=Peer('PIN-named-device',reported_name='Планшет Ивана').begin()
        request=next(r for r in api('beam/moonlight')['requests'] if r['id']==named.id)
        check(request['name']=='Планшет Ивана' and request['device']['reported_name']=='Планшет Ивана','A real Unicode name reported by Moonlight fills the pending request')
        check(request['device']['name_source']=='client' and not request['lookup_pending'],'A reported device name needs no network lookup')
        check(request['device']['address']=='127.0.0.1' and len(request['device']['id'])==64,'Pending request includes its observed address and certificate identity')
        named.approve('pin-control',name=''); check(named.finish().findtext('paired')=='1','Empty manual name preserves automatic device identification')
        saved=next(c for c in api('clients/list')['named_certs'] if c.get('device',{}).get('id')==request['device']['id'])
        check(saved['name']=='Планшет Ивана' and saved['device']==request['device'],'Automatic identity is retained in the paired device list')
        api('beam/moonlight/client',dict(uuid=saved['uuid'],user='pin-viewer',name='Мой планшет'))
        saved=next(c for c in api('clients/list')['named_certs'] if c['uuid']==saved['uuid'])
        check(saved['name']=='Мой планшет' and saved['device']['reported_name']=='Планшет Ивана','Editing an alias or account preserves the original device identity')
        generic=Peer('PIN-generic-device',reported_name='RoTh',uid='0123456789ABCDEF').begin()
        deadline=time.monotonic()+3
        while time.monotonic()<deadline:
            generic_request=next(r for r in api('beam/moonlight')['requests'] if r['id']==generic.id)
            if not generic_request['lookup_pending']: break
            time.sleep(.05)
        check(not generic_request['lookup_pending'],'Generic Moonlight network-name lookup finishes without blocking approval')
        check(not generic_request['device']['reported_name'] and generic_request['name'] not in ['roth','RoTh','Legacy Moonlight Client'],'Legacy roth placeholder is replaced by a useful automatic label')
        try: expected_hostname=socket.gethostbyaddr('127.0.0.1')[0]
        except OSError: expected_hostname=None
        check((expected_hostname and generic_request['device']['network_name']==expected_hostname) or generic_request['device']['name_source']=='identity','Generic client uses the available network name or its certificate fallback')
        generic.approve('pin-control',name='Мой ноутбук'); check(generic.finish().findtext('paired')=='1','Manual alias survives completion of automatic lookup')
        saved_generic=next(c for c in api('clients/list')['named_certs'] if c.get('device',{}).get('id')==generic_request['device']['id'])
        check(saved_generic['name']=='Мой ноутбук' and saved_generic['device']==generic_request['device'],'Certificate identity is retained separately from the manual alias')
        another=Peer('PIN-another-device',reported_name='',uid='0123456789ABCDEF').begin()
        another_request=next(r for r in api('beam/moonlight')['requests'] if r['id']==another.id)
        check(another_request['device']['id']!=generic_request['device']['id'],'Devices with the same Moonlight uniqueid and IP have distinct certificate identities')
        api('beam/moonlight/pin',dict(pairing_id=another.id),method='DELETE'); another.pending.result()
        time.sleep(.1)
        check(not api('beam/moonlight')['requests'],'Late name lookup cannot restore a rejected pairing request')
        long=Peer('PIN-long-name',reported_name='я'*63+'😀tail').begin()
        long_request=next(r for r in api('beam/moonlight')['requests'] if r['id']==long.id)
        check(long_request['name']=='я'*63,'Device name byte limit preserves valid UTF-8 at a character boundary')
        api('beam/moonlight/pin',dict(pairing_id=long.id),method='DELETE'); long.pending.result()
        stop(process); process=None; process=start()
        restored=next(c for c in api('clients/list')['named_certs'] if c['uuid']==saved_generic['uuid'])
        check(restored['name']=='Мой ноутбук' and restored['device']==generic_request['device'],'Detected device identity and manual alias persist across server restart')

        state = CONF / 'sunshine_state.json'
        original = state.read_bytes()
        devices_before = api('clients/list')['named_certs']
        retry = Peer('PIN-state-retry').begin()
        retry.approve('pin-control')
        with deny_state_replacement(state):
            failed = retry.finish()
            check(failed.get('status_code') == '503' and failed.findtext('paired') == '0',
                  'Pairing reports a temporary error when the state cannot be saved')
            check(retry.device('/applist').get('status_code') == '401',
                  'Failed pairing does not activate the certificate')
            check(generic.device('/beam/logout').get('status_code') == '503',
                  'Logout reports a temporary error when the state cannot be replaced')
            for path, data in (
                ('clients/unpair', {'uuid': restored['uuid']}),
                ('clients/unpair-all', {}),
                ('clients/update', {'uuid': restored['uuid'], 'name': 'Not saved'}),
                ('beam/moonlight/client', {'uuid': restored['uuid'], 'user': 'pin-viewer'}),
            ):
                code, _, body = web('/api/' + path, data)
                check(code == 200 and not json.loads(body)['status'],
                      f'{path} does not report success when the state cannot be replaced')
            check(api('clients/list')['named_certs'] == devices_before,
                  'Failed administration requests leave the device list unchanged')
            check(generic.device('/applist').get('status_code') == '200' and state.read_bytes() == original,
                  'Failed logout preserves the original state in memory and on disk')
        check(generic.device('/beam/logout').get('status_code') == '200',
              'Logout succeeds after the state file is available again')
        check(generic.device('/applist').get('status_code') == '401',
              'Successful logout removes the certificate from the live server')
        retry.begin().approve('pin-control')
        check(retry.finish().findtext('paired') == '1',
              'The client can pair again after the temporary failure')
        stop(process); process=None; process=start()
        check(generic.device('/applist').get('status_code') == '401' and
              retry.device('/applist').get('status_code') == '200',
              'Successful logout and pairing survive a restart')

        account('pin-rotation', password='Rotation-Test-207')
        previous = Peer('PIN-before-password-change').begin()
        previous.approve('pin-rotation')
        check(previous.finish().findtext('paired') == '1', 'Device pairs before a password change')
        pending = Peer('PIN-approved-before-change').begin()
        pending.approve('pin-rotation')
        with deny_state_replacement(state):
            before_rotation = state.read_bytes()
            api('beam/users', dict(name='pin-rotation', old_name='pin-rotation',
                                   password='Rotation-Test-208', control=False, enabled=True))
            check(previous.device('/applist').get('status_code') == '401',
                  'Password change revokes old access while the pairing file is locked')
            check(pending.finish().findtext('paired') == '0',
                  'A PIN approved before the password change cannot complete pairing')
            stop(process); process=None; process=start()
            check(state.read_bytes() == before_rotation and
                  previous.device('/applist').get('status_code') == '401',
                  'Old access stays revoked across restart with the original pairing file')
        after = Peer('PIN-after-password-change').begin()
        after.approve('pin-rotation')
        check(after.finish().findtext('paired') == '1', 'A newly approved PIN restores access')
        account('pin-rotation', control=True)
        check(after.device('/applist').get('status_code') == '200',
              'Changing input rights preserves the current pairing')
        with deny_state_replacement(store):
            code, _, reply = web('/api/beam/users', dict(name='pin-rotation',
                old_name='pin-rotation', password='Rotation-Test-209', control=True, enabled=True))
            check(code == 200 and not json.loads(reply)['status'] and
                  after.device('/applist').get('status_code') == '200',
                  'A failed account write leaves the current pairing valid')
        with deny_state_replacement(state):
            account('pin-rotation', enabled=False)
            account('pin-rotation', enabled=True)
            check(after.device('/applist').get('status_code') == '401',
                  'Re-enabling an account cannot restore a pairing revoked by disabling it')
            api('beam/users/delete', {'name': 'pin-rotation'})
            account('pin-rotation', password='Rotation-Test-210')
            check(after.device('/applist').get('status_code') == '401',
                  'Recreating an account cannot restore pairings for its previous incarnation')

        expired = Peer('PIN-embedded-old-clock', expired=True).begin()
        expired.approve('pin-viewer')
        check(expired.finish().findtext('paired') == '1', 'A client with an expired certificate can still pair explicitly')
        check_device_tls(expired)
        unrelated = Peer('PIN-unpaired-with-same-subject')
        check(unrelated.device('/applist').get('status_code') == '401',
              'Certificate subject alone does not grant paired access')
        stop(process); process=None
        data = json.loads(state.read_bytes())
        record = next(device for device in data['root']['named_devices'] if device['cert'] == expired.pem.decode('ascii'))
        record['cert'] = record['cert'].replace('\n', '\r\n')
        state.write_text(json.dumps(data), encoding='utf-8')
        process=start()
        check(expired.device('/applist').get('status_code') == '200',
              'Paired certificates with Windows PEM line endings still work after restart')

        def wait_for_count(count):
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                if len(api('beam/moonlight')['requests']) == count:
                    return
                time.sleep(.05)
            raise AssertionError('Expected number of pending requests did not arrive')

        peers = [copy(unrelated) for _ in range(17)]
        for peer in peers:
            peer.uid = os.urandom(8).hex()
        pairing = dict(phrase='getservercert', salt=unrelated.salt.hex(), clientcert=unrelated.pem.hex())
        pending = [POOL.submit(peer.exchange, **pairing) for peer in peers[:16]]
        wait_for_count(16)
        check(peers[16].exchange(**pairing).get('status_code') == '503',
              'The seventeenth pending Moonlight request is refused')
        replacement = POOL.submit(peers[0].exchange, **pairing)
        check(pending[0].result(5).get('status_code') == '409',
              'A retry replaces its own request even when all Moonlight slots are occupied')
        wait_for_count(16)
        api('beam/moonlight', dict(enabled=False))
        check(all(request.result(5).get('status_code') == '403' for request in pending[1:] + [replacement]),
              'Turning Moonlight off completes every queued PIN response')
        check(not api('beam/moonlight')['requests'], 'Turning Moonlight off releases every pending slot')
        api('beam/moonlight', dict(enabled=True))
        print('ALL MOONLIGHT CHECKS PASSED',flush=True)
    finally:
        if process and process.poll() is None: stop(process)
        POOL.shutdown(wait=True)
        (ROOT/'moonlight-results.json').write_text(json.dumps(RESULTS,ensure_ascii=False,indent=2))

if __name__=='__main__': main()
