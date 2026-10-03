"""Real Moonlight PIN handshakes on a disposable Beam copy.

Set BEAM_TEST_ROOT to an ASCII directory containing server/beam-server.exe and its
runtime. No installed service, physical display mode or real clipboard is changed.
The fixture owns ports 47000/46995/47001 and the compatibility test port 47100.
"""
from concurrent.futures import ThreadPoolExecutor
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
POOL = ThreadPoolExecutor(max_workers=8)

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
    def __init__(self, name, port=47100):
        self.name, self.port, self.uid = name, port, os.urandom(8).hex()
        self.key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, 'Disposable Beam PIN test')])
        now = datetime.now(timezone.utc)
        self.cert = x509.CertificateBuilder().subject_name(subject).issuer_name(subject).public_key(self.key.public_key()).serial_number(x509.random_serial_number()).not_valid_before(now-timedelta(minutes=1)).not_valid_after(now+timedelta(days=1)).sign(self.key,hashes.SHA256())
        self.pem = self.cert.public_bytes(serialization.Encoding.PEM)
        self.salt, self.pin = os.urandom(16), '2468'
        self.aes = hashlib.sha256(self.salt+self.pin.encode()).digest()[:16]
        cert_path, key_path = ROOT/(name+'.pem'), ROOT/(name+'.key')
        cert_path.write_bytes(self.pem)
        key_path.write_bytes(self.key.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,serialization.NoEncryption()))
        self.ctx = ssl._create_unverified_context(); self.ctx.load_cert_chain(cert_path,key_path)
    def exchange(self, **parameters):
        query = urllib.parse.urlencode(dict(uniqueid=self.uid, devicename=self.name, **parameters))
        with urllib.request.urlopen(f'http://127.0.0.1:{self.port}/pair?'+query,timeout=15) as response:
            return ET.fromstring(response.read())
    def begin(self):
        self.pending = POOL.submit(self.exchange, phrase='getservercert',salt=self.salt.hex(),clientcert=self.pem.hex())
        deadline=time.monotonic()+5
        while time.monotonic()<deadline:
            requests=api('beam/moonlight')['requests']
            match=next((r for r in requests if r['name']==self.name),None)
            if match: self.id=match['id']; return self
            if self.pending.done(): raise AssertionError(ET.tostring(self.pending.result()))
            time.sleep(.05)
        raise AssertionError('Pending PIN request missing')
    def approve(self, user, pin=None):
        return api('beam/moonlight/pin',dict(pairing_id=self.id,user=user,pin=pin or self.pin,name=self.name))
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

def start():
    global COOKIE
    log=(ROOT/'moonlight-server.log').open('ab')
    process=subprocess.Popen([str(SERVER)],cwd=SERVER.parent,stdout=log,stderr=log)
    log.close()
    deadline=time.monotonic()+40
    while time.monotonic()<deadline and process.poll() is None:
        try:
            code, headers, _ = web('/api/login',dict(username='admin',password='Disposable-Test-207'),auth=False)
            if code==200: COOKIE=headers.get('Set-Cookie').split(';')[0]; return process
        except OSError: pass
        time.sleep(.2)
    process.terminate(); process.wait(10)
    raise AssertionError('Disposable server did not start')

def stop(process):
    process.terminate(); process.wait(12)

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
        check(next(c for c in api('clients/list')['named_certs'] if c['uuid']==viewer['uuid'])['perm']&0x1f00==0x1f00,'Changes to account rights propagate to an already paired PIN device')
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
        print('ALL MOONLIGHT CHECKS PASSED',flush=True)
    finally:
        if process and process.poll() is None: stop(process)
        POOL.shutdown(wait=True)
        (ROOT/'moonlight-results.json').write_text(json.dumps(RESULTS,ensure_ascii=False,indent=2))

if __name__=='__main__': main()
