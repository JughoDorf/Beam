"""Protect the original Android streaming implementation and device eligibility."""
from pathlib import Path
import hashlib
import json
import xml.etree.ElementTree as ET

root = Path(__file__).resolve().parents[1]
baseline = json.loads((root/'upstream.json').read_text(encoding='utf-8'))
for name, digest in baseline['transport_sha256']:
    raw = (root/name).read_bytes()
    canonical = raw if b'\0' in raw else raw.replace(b'\r\n', b'\n')
    assert hashlib.sha256(canonical).hexdigest() == digest, name
manifest = ET.parse(root/'app/src/main/AndroidManifest.xml').getroot()
key = '{http://schemas.android.com/apk/res/android}'
features = {item.get(key+'name'): item.get(key+'required') for item in manifest.findall('uses-feature')}
assert features['android.hardware.touchscreen'] == 'false'
assert features['android.software.leanback'] == 'false'
assert any(item.get(key+'name') == 'android.intent.category.LEANBACK_LAUNCHER' for item in manifest.iter('category'))
gradle = (root/'app/build.gradle').read_text(encoding='utf-8')
assert 'minSdk 21' in gradle and 'targetSdk 36' in gradle
assert 'minifyEnabled true' in gradle and 'shrinkResources true' in gradle
assert 'applicationId "io.beam.android"' in gradle
assert 'universalApk true' in gradle
prefs = (root/'app/src/main/java/com/limelight/preferences/PreferenceConfiguration.java').read_text(encoding='utf-8')
assert 'DEFAULT_LANGUAGE = "default"' in prefs
assert 'prefs.getString(LANGUAGE_PREF_STRING, "ru")' in prefs
assert 'DEFAULT_DISABLE_TOASTS = true' in prefs
print(f"PASS: {len(baseline['transport_sha256'])} original streaming files; phone/TV eligibility; API 21; release shrinking")
