"""Verify the original transport source, without requiring submodule Git history."""
from pathlib import Path
import hashlib,json
C=Path(__file__).resolve().parents[2];S=C.parent/'server'
def digest(text):return hashlib.sha256(text.encode('utf-8')).hexdigest()
data=json.loads((Path(__file__).with_name('baseline_sources.json')).read_text())
pipeline=json.loads((Path(__file__).with_name('pipeline_sources.json')).read_text())
for entry in pipeline['files']:
    source=(C.parent/entry['path']).read_text(encoding='utf-8')
    if entry['path']=='client/app/streaming/video/ffmpeg.cpp':
        # A read-only observer at the existing stats boundary; no decoder/queue changes.
        observer='''
        // Beam read-only diagnostics: publish only at the existing statistics boundary.
        Session::get()->beamRecordVideoStats(m_ActiveWndVideoStats, m_StreamFps,
                                            m_GlobalVideoStats.lastRtt, m_GlobalVideoStats.lastRttVariance);
'''
        assert source.count(observer)==1
        assert 'addVideoStats(m_ActiveWndVideoStats, m_GlobalVideoStats);\n'+observer in source
        source=source.replace(observer,'')
    if entry['path']=='server/src/platform/windows/audio.cpp':
        # The only permitted edit is an opt-in dispatch to a separate process backend.
        # Still verify every byte of the original endpoint implementation against Apollo.
        include='#include "process_audio.h"\n'
        dispatch='''    std::unique_ptr<mic_t> microphone(const std::uint8_t *mapping, int channels, std::uint32_t sample_rate, std::uint32_t frame_size) override {
      // Beam opt-in application exclusion; the original backend remains the default.
      if (!config::audio.excluded_audio_app.empty()) {
        if (config::audio.audio_exclusion_mode == "devices")
          return process_audio::routed_microphone(config::audio.excluded_audio_app, config::audio.audio_capture_device,
            [this, channels, sample_rate, frame_size] { return microphone_unfiltered(nullptr, channels, sample_rate, frame_size); });
        return process_audio::microphone(config::audio.excluded_audio_app, channels, sample_rate, frame_size,
          [this, channels, sample_rate, frame_size] { return microphone_unfiltered(nullptr, channels, sample_rate, frame_size); });
      }
      return microphone_unfiltered(mapping, channels, sample_rate, frame_size);
    }

    std::unique_ptr<mic_t> microphone_unfiltered(const std::uint8_t *mapping, int channels, std::uint32_t sample_rate, std::uint32_t frame_size) {'''
        assert source.count(include)==1 and source.count(dispatch)==1
        source=source.replace(include,'').replace(dispatch,
            '    std::unique_ptr<mic_t> microphone(const std::uint8_t *mapping, int channels, std::uint32_t sample_rate, std::uint32_t frame_size) override {')
    if entry['path']=='server/src/nvenc/nvenc_base.cpp':
        # Only cache the existing initialization, after successful encoder creation.
        cache='    // Beam live rate control: retain all initial codec settings verbatim.\n    beam_rate_config = enc_config;\n    beam_rate_init = init_params;\n    beam_rate_init.encodeConfig = &beam_rate_config;\n'
        assert source.count(cache)==1
        source=source.replace(cache,'')
        # R8 optional periodic refresh is isolated in a tested initializer. Restore
        # the original call and still compare the complete file with upstream.
        include='#include "nvenc_intra_refresh.h"\n'
        refresh='''    // Beam optional refresh: keep the original presets and IDR/RFI recovery.
    const auto refresh = initialize_intra_refresh(init_params, enc_config, config, client_config.videoFormat,
      get_encoder_cap, [&](NV_ENC_INITIALIZE_PARAMS *params) { return nvenc->nvEncInitializeEncoder(encoder, params); });
    if (config.intra_refresh) {
      if (refresh.active) {
        BOOST_LOG(info) << "NvEnc: periodic intra refresh active: period " << config.intra_refresh_period
                        << ", count " << config.intra_refresh_count << "; IDR/RFI recovery retained";
      } else {
        BOOST_LOG(warning) << "NvEnc: periodic intra refresh unavailable or rejected; using original encoder configuration"
                           << (refresh.fallback ? " (initialization fallback)" : "");
      }
    }
    if (nvenc_failed(refresh.status)) {'''
        assert source.count(include)==1 and source.count(refresh)==1
        source=source.replace(include,'').replace(refresh,'    if (nvenc_failed(nvenc->nvEncInitializeEncoder(encoder, &init_params))) {')
    if entry['path']=='server/src/nvenc/nvenc_config.h':
        old='''    // Intra refresh for clients that doesn't request keyframe correctly
    bool intra_refresh = false;'''
        new='''    // Server override. False preserves client-negotiated legacy HEVC refresh.
    bool intra_refresh = false;

    // Periodic refresh: one wave every 16 frames, spread over 4 frames.
    int intra_refresh_period = 16;
    int intra_refresh_count = 4;'''
        assert source.count(new)==1
        source=source.replace(new,old)
    if entry['path']=='server/src/nvenc/nvenc_base.h':
        declaration='    /** @brief Change only rate-control values on the encoder owner thread. */\n    bool set_network_bitrate(int kbps);\n\n'
        storage='    // Beam live rate control: copies of the original settings, not a new preset.\n    NV_ENC_CONFIG beam_rate_config {};\n    NV_ENC_INITIALIZE_PARAMS beam_rate_init {};\n\n'
        assert source.count(declaration)==1 and source.count(storage)==1
        source=source.replace(declaration,'').replace(storage,'')
    assert digest(source)==entry['sha256'],entry['path']
print('UPSTREAM PIPELINE PASS:',len(pipeline['files']),'original implementations; exact optional audio dispatch, stats observer, NVENC cache and optional refresh initializer verified separately')
for entry in pipeline['regions']:
    text=(C.parent/entry['path']).read_text(encoding='utf-8')
    a=-1
    for _ in range(entry['occurrence']+1):
        a=text.index(entry['start'],a+1)
    region=text[a:text.index(entry['end'],a)+len(entry['end'])]
    assert digest(region)==entry['sha256'],(entry['path'],entry['start'],entry['occurrence'])
print('ENCODER OPTIONS PASS:',len(pipeline['regions']),'pinned option sets, including the existing AMF build fix')
for entry in data['files']:
    source=(C/entry['path']).read_text(encoding='utf-8')
    if entry['path'].endswith('/ControlStream.c'):
        observers=[
            '\n    // Beam read-only observer, including frames that cannot be reconstructed.\n'
            '    if (ListenerCallbacks.beamVideoFrame) ListenerCallbacks.beamVideoFrame(frameIndex, false);\n',
        ]
        assert 'ListenerCallbacks.beamVideoFrame(frameIndex, true)' not in source
        assert 'uint64_t now = PltGetMillis();\n'+observers[0] in source
        for observer in observers:
            assert source.count(observer)==1
            source=source.replace(observer,'')
    if entry['path'].endswith('/RtpVideoQueue.c'):
        observer=('                // Beam read-only transport completion, before reference/decoder drops.\n'
                  '                if (ListenerCallbacks.beamVideoFrame) ListenerCallbacks.beamVideoFrame(queue->currentFrameNumber, true);\n\n')
        assert source.count(observer)==1
        assert '            else {\n'+observer+'                // Submit all FEC blocks to the depacketizer\n                submitCompletedFrame(queue);' in source
        source=source.replace(observer,'')
    if entry['path'].endswith('/Limelight.h'):
        observer='    // Beam read-only observer on the video receive thread. Optional; must not block.\n    void (*beamVideoFrame)(uint32_t frameIndex, bool complete);\n'
        assert source.count(observer)==1
        source=source.replace(observer,'')
    assert digest(source)==entry['sha256'],entry['path']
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
entry=data['server_frame_admission']
text=(S/entry['path']).read_text(encoding='utf-8')
a=text.index(entry['start']);region=text[a:text.index(entry['end'],a)]
for addition in entry['additions']:
    assert region.count(addition)==1,'Unreviewed emergency admission change'
    region=region.replace(addition,'')
assert digest(region)==entry['sha256'],'Original encode_run changed outside emergency admission'
print('FRAME ADMISSION PASS: pre-R6 encode_run preserved after exact emergency additions')
print('BASELINE TRANSPORT PASS: original queues/recovery/audio, configured FEC and pacing; input gate retained')
