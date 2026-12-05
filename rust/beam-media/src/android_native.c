#include <openssl/crypto.h>
#include "Limelight-internal.h"
#include "native_connection.h"

extern int beam_connection_prepare(PSERVER_INFORMATION host, PSTREAM_CONFIGURATION stream,
    PCONNECTION_LISTENER_CALLBACKS events, PDECODER_RENDERER_CALLBACKS video, PAUDIO_RENDERER_CALLBACKS audio);
extern void beam_transport_terminated(int error);
extern void beam_network_video_frame(uint32_t index, bool complete);
extern void beam_network_connection_poor(bool poor);
extern int beam_android_video_setup(int format, int width, int height, int fps);
extern int beam_android_audio_setup(int rate, int channels, int samples);
extern void beam_android_audio_packet(const char* data, int length);

_Static_assert(sizeof(SOCKET) == sizeof(int), "POSIX descriptor size");
_Static_assert(sizeof(struct sockaddr_storage) == 128, "Bionic sockaddr storage size");

static int setup_video(int format, int width, int height, int fps, void* context, int flags) {
    (void)context; (void)flags;
    return beam_android_video_setup(format, width, height, fps);
}

static int setup_audio(int configured, const POPUS_MULTISTREAM_CONFIGURATION config, void* context, int flags) {
    (void)configured; (void)context; (void)flags;
    return beam_android_audio_setup(config->sampleRate, config->channelCount, config->samplesPerFrame);
}

static void connection_status(int status) {
    beam_network_connection_poor(status == CONN_STATUS_POOR);
}

const char* beam_launch_extension(void) {
    return LiGetLaunchUrlQueryParameters();
}

int32_t beam_native_prepare(const beam_connection* request, int* formats) {
    SERVER_INFORMATION host;
    LiInitializeServerInformation(&host);
    host.address = request->address;
    host.serverInfoAppVersion = request->app_version;
    host.rtspSessionUrl = request->rtsp_url;
    host.serverCodecModeSupport = request->codec_modes;

    STREAM_CONFIGURATION stream;
    LiInitializeStreamConfiguration(&stream);
    stream.width = request->width;
    stream.height = request->height;
    stream.fps = request->fps;
    stream.bitrate = request->bitrate;
    stream.packetSize = request->packet_size;
    stream.streamingRemotely = request->network_mode;
    stream.audioConfiguration = request->audio_configuration;
    stream.supportedVideoFormats = *formats;
    stream.encryptionFlags = ENCFLG_ALL;
    memcpy(stream.remoteInputAesKey, request->key, sizeof(stream.remoteInputAesKey));
    memcpy(stream.remoteInputAesIv, request->iv, sizeof(stream.remoteInputAesIv));

    CONNECTION_LISTENER_CALLBACKS events;
    LiInitializeConnectionCallbacks(&events);
    events.connectionTerminated = beam_transport_terminated;
    events.beamVideoFrame = beam_network_video_frame;
    events.connectionStatusUpdate = connection_status;

    DECODER_RENDERER_CALLBACKS renderer;
    LiInitializeVideoCallbacks(&renderer);
    renderer.setup = setup_video;
    renderer.capabilities = CAPABILITY_PULL_RENDERER;

    AUDIO_RENDERER_CALLBACKS playback;
    LiInitializeAudioCallbacks(&playback);
    playback.init = setup_audio;
    playback.decodeAndPlaySample = (AudioRendererDecodeAndPlaySample)beam_android_audio_packet;
    const int result = beam_connection_prepare(&host, &stream, &events, &renderer,
        request->client_audio ? &playback : NULL);
    OPENSSL_cleanse(stream.remoteInputAesKey, sizeof(stream.remoteInputAesKey));
    OPENSSL_cleanse(stream.remoteInputAesIv, sizeof(stream.remoteInputAesIv));
    return result;
}

