"""Exercise the standard Moonlight PIN handshake against a disposable Beam server."""
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timedelta, timezone
import hashlib, os, ssl, time, urllib.parse, urllib.request, xml.etree.ElementTree as ET
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.x509.oid import NameOID

def pair_with_pin(web):
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, 'Beam disposable PIN test')])
    now = datetime.now(timezone.utc)
    cert = x509.CertificateBuilder().subject_name(subject).issuer_name(subject).public_key(key.public_key()).serial_number(x509.random_serial_number()).not_valid_before(now - timedelta(minutes=1)).not_valid_after(now + timedelta(days=1)).sign(key, hashes.SHA256())
    pem = cert.public_bytes(serialization.Encoding.PEM)
    uid = 'beam-pin-regression-' + os.urandom(8).hex()
    salt = os.urandom(16)
    pin = '2468'
    aes_key = hashlib.sha256(salt + pin.encode()).digest()[:16]
    def exchange(**parameters):
        query = urllib.parse.urlencode(dict(uniqueid=uid, devicename='Beam-PIN-test', **parameters))
        with urllib.request.urlopen('http://127.0.0.1:47000/pair?' + query, timeout=12) as response:
            result = ET.fromstring(response.read())
        assert result.get('status_code') == '200' and result.findtext('paired') == '1', ET.tostring(result)
        return result
    def crypt(value, encrypt):
        cipher = Cipher(algorithms.AES(aes_key), modes.ECB())
        transform = cipher.encryptor() if encrypt else cipher.decryptor()
        return transform.update(value) + transform.finalize()
    with ThreadPoolExecutor(max_workers=1) as pool:
        pending = pool.submit(exchange, phrase='getservercert', salt=salt.hex(), clientcert=pem.hex())
        time.sleep(.3)
        code, _, data = web('/api/pin', {'pin': pin, 'name': 'Beam-PIN-test'})
        import json
        assert code == 200 and json.loads(data)['status'], data
        response = pending.result()
    server_pem = bytes.fromhex(response.findtext('plaincert'))
    server_cert = x509.load_pem_x509_certificate(server_pem)
    challenge = os.urandom(16)
    response = exchange(clientchallenge=crypt(challenge, True).hex())
    decoded = crypt(bytes.fromhex(response.findtext('challengeresponse')), False)
    server_hash, server_challenge = decoded[:32], decoded[32:48]
    client_secret = os.urandom(16)
    proof = hashlib.sha256(server_challenge + cert.signature + client_secret).digest()
    response = exchange(serverchallengeresp=crypt(proof, True).hex())
    secret = bytes.fromhex(response.findtext('pairingsecret'))
    server_cert.public_key().verify(secret[16:], secret[:16], padding.PKCS1v15(), hashes.SHA256())
    assert hashlib.sha256(challenge + server_cert.signature + secret[:16]).digest() == server_hash
    proof = client_secret + key.sign(client_secret, padding.PKCS1v15(), hashes.SHA256())
    exchange(clientpairingsecret=proof.hex())
    return uid
