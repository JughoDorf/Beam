"""Verify the original transport source, without requiring submodule Git history."""
from pathlib import Path
import hashlib,json
C=Path(__file__).resolve().parents[2];S=C.parent/'server'
def digest(text):return hashlib.sha256(text.encode('utf-8')).hexdigest()
data=json.loads((Path(__file__).with_name('baseline_sources.json')).read_text())
pipeline=json.loads((Path(__file__).with_name('pipeline_sources.json')).read_text())
for entry in pipeline['files']:
    assert digest((C.parent/entry['path']).read_text(encoding='utf-8'))==entry['sha256'],entry['path']
print('UPSTREAM PIPELINE PASS:',len(pipeline['files']),'unchanged capture/encoder/decoder/audio files')
for entry in pipeline['regions']:
    text=(C.parent/entry['path']).read_text(encoding='utf-8')
    a=-1
    for _ in range(entry['occurrence']+1):
        a=text.index(entry['start'],a+1)
    region=text[a:text.index(entry['end'],a)+len(entry['end'])]
    assert digest(region)==entry['sha256'],(entry['path'],entry['start'],entry['occurrence'])
print('ENCODER OPTIONS PASS:',len(pipeline['regions']),'pinned option sets, including the existing AMF build fix')
for entry in data['files']:
    assert digest((C/entry['path']).read_text(encoding='utf-8'))==entry['sha256'],entry['path']
    print('BASELINE IDENTITY PASS:',entry['path'])
text=(S/'src/stream.cpp').read_text(encoding='utf-8')
for entry in data['server_regions']:
    a=text.index(entry['start']);region=text[a:text.index(entry['end'],a)]
    assert digest(region)==entry['sha256'],entry['start']
    print('BASELINE IDENTITY PASS:',entry['start'].strip())
for term in ['beam_fec','beam_pacing_kbps','beam_network_recovery','beam_unstable_network']:
    assert term not in text,term
assert 'auto fecPercentage = config::stream.fec_percentage;' in text
assert 'fecPercentage, session->config.minRequiredFecPackets,' in text
for name in ['app/streaming/session.cpp','app/streaming/session.h','app/backend/nvhttp.cpp','app/gui/SettingsView.qml']:
    text=(C/name).read_text(encoding='utf-8')
    for term in ['beamNetworkMode','m_BeamUnstableNetwork','LiBeamSetDecodeQueueDepth','&beamnet=','beamNetworkTitle']:
        assert term not in text,(name,term)
assert 'LiBeamSetInputBlocked' in (C/'moonlight-common-c/moonlight-common-c/src/InputStream.c').read_text(encoding='utf-8')
print('BASELINE TRANSPORT PASS: original queues/recovery/audio, configured FEC and pacing; input gate retained')
