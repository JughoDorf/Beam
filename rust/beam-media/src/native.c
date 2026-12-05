#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <errno.h>
#include <assert.h>
#include <stddef.h>
#include <windows.h>

#include "Limelight.h"
#include <libavcodec/avcodec.h>
#ifdef BEAM_MEDIA_VIEWER
#include "d3d11.h"
#include <libavutil/hwcontext_d3d11va.h>
#endif

typedef struct {
    AVCodecContext *codec;
    AVFrame *frame;
    AVBufferRef *device;
    int formats;
    int negotiated;
} beam_decoder;

#include "native_connection.h"

typedef struct {
    uint32_t decoded, width, height;
    uint32_t hardware;
} beam_sample;

static_assert(AV_INPUT_BUFFER_PADDING_SIZE == 64, "Update Rust FFmpeg padding");
static_assert(STREAM_CFG_REMOTE == 1 && STREAM_CFG_AUTO == 2, "Update Rust network mode flags");
static_assert(VIDEO_FORMAT_H264 == 0x0001 && SCM_H264 == VIDEO_FORMAT_H264 &&
    VIDEO_FORMAT_H265 == 0x0100 && SCM_HEVC == VIDEO_FORMAT_H265 &&
    VIDEO_FORMAT_AV1_MAIN8 == 0x1000 && SCM_AV1_MAIN8 == 0x10000, "Update Rust codec flags");

extern void beam_network_video_frame(uint32_t index, bool complete);
extern void beam_network_connection_poor(bool poor);
extern int beam_connection_prepare(PSERVER_INFORMATION host, PSTREAM_CONFIGURATION stream,
    PCONNECTION_LISTENER_CALLBACKS events, PDECODER_RENDERER_CALLBACKS video, PAUDIO_RENDERER_CALLBACKS audio);

static void networkConnectionStatus(int status)
{
    beam_network_connection_poor(status == CONN_STATUS_POOR);
}
extern void beam_transport_terminated(int error);

#ifdef BEAM_MEDIA_VIEWER
extern int beam_audio_start(int sample_rate, int channels, int streams, int coupled, int samples_per_frame, const uint8_t *mapping);
extern void beam_audio_packet(char *data, int bytes);
extern void beam_audio_stop(void);
extern void beam_viewer_rumble(uint16_t slot, uint16_t low, uint16_t high);
extern void beam_viewer_trigger_rumble(uint16_t slot, uint16_t left, uint16_t right);
extern void beam_viewer_controller_led(uint16_t slot, uint8_t r, uint8_t g, uint8_t b);

static int start_audio(int config, const POPUS_MULTISTREAM_CONFIGURATION opus, void *context, int flags)
{
    (void) config;
    (void) context;
    (void) flags;
    return beam_audio_start(opus->sampleRate, opus->channelCount, opus->streams, opus->coupledStreams,
        opus->samplesPerFrame, opus->mapping);
}
#endif

static AVCodecContext *open_codec(const AVCodec *codec, AVBufferRef *device,
    enum AVPixelFormat (*get_format)(AVCodecContext *, const enum AVPixelFormat *))
{
    AVCodecContext *context = avcodec_alloc_context3(codec);
    if (!context) return NULL;
    context->flags |= AV_CODEC_FLAG_LOW_DELAY;
    context->thread_type = FF_THREAD_SLICE;
    context->thread_count = device ? 1 : 2;
    if (device) {
        context->hw_device_ctx = av_buffer_ref(device);
        if (!context->hw_device_ctx) goto failed;
        context->get_format = get_format;
        // One frame can be awaiting presentation while another is rendered.
        context->extra_hw_frames = 2;
    }
    if (avcodec_open2(context, codec, NULL) >= 0) return context;
failed:
    avcodec_free_context(&context);
    return NULL;
}

static const AVCodec *find_codec(int format)
{
    switch (format) {
    case VIDEO_FORMAT_H264:
        return avcodec_find_decoder(AV_CODEC_ID_H264);
    case VIDEO_FORMAT_H265:
        return avcodec_find_decoder(AV_CODEC_ID_HEVC);
    case VIDEO_FORMAT_AV1_MAIN8:
        return avcodec_find_decoder_by_name("libdav1d");
    default:
        return NULL;
    }
}

int beam_available_video_formats(void)
{
    return (find_codec(VIDEO_FORMAT_H264) ? VIDEO_FORMAT_H264 : 0) |
        (find_codec(VIDEO_FORMAT_H265) ? VIDEO_FORMAT_H265 : 0) |
        (find_codec(VIDEO_FORMAT_AV1_MAIN8) ? VIDEO_FORMAT_AV1_MAIN8 : 0);
}

beam_decoder *beam_decoder_create(int formats)
{
    beam_decoder *decoder = calloc(1, sizeof(*decoder));
    if (!decoder) return NULL;
    decoder->formats = formats;
    decoder->frame = av_frame_alloc();
    if (decoder->frame) return decoder;
    free(decoder);
    return NULL;
}

#ifdef BEAM_MEDIA_VIEWER
static enum AVPixelFormat choose_d3d11(AVCodecContext *codec, const enum AVPixelFormat *formats)
{
    (void)codec;
    for (const enum AVPixelFormat *format = formats; *format != AV_PIX_FMT_NONE; ++format) {
        if (*format == AV_PIX_FMT_D3D11) return *format;
    }
    for (const enum AVPixelFormat *format = formats; *format != AV_PIX_FMT_NONE; ++format) {
        if (*format == AV_PIX_FMT_YUV420P || *format == AV_PIX_FMT_YUVJ420P) return *format;
    }
    return AV_PIX_FMT_NONE;
}

static void enter_d3d11(void *lock)
{
    ID3D11Multithread_Enter((ID3D11Multithread *)lock);
}

static void leave_d3d11(void *lock)
{
    ID3D11Multithread_Leave((ID3D11Multithread *)lock);
}

static void free_d3d11(AVHWDeviceContext *context)
{
    AVD3D11VADeviceContext *d3d = context->hwctx;
    ID3D11Multithread_Release((ID3D11Multithread *)d3d->lock_ctx);
    ID3D11Device_Release((ID3D11Device *)context->user_opaque);
}

bool beam_decoder_enable_d3d11(beam_decoder *decoder, ID3D11Device *device, ID3D11Multithread *lock)
{
    AVBufferRef *buffer = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (!buffer) return false;
    AVHWDeviceContext *context = (AVHWDeviceContext *)buffer->data;
    AVD3D11VADeviceContext *d3d = context->hwctx;
    ID3D11Device_AddRef(device);
    // FFmpeg releases its device before calling free. Keep the lock's device
    // alive independently, even if SDL had to recreate its renderer device.
    ID3D11Device_AddRef(device);
    ID3D11Multithread_AddRef(lock);
    context->free = free_d3d11;
    context->user_opaque = device;
    d3d->device = device;
    d3d->lock = enter_d3d11;
    d3d->unlock = leave_d3d11;
    d3d->lock_ctx = lock;
    if (av_hwdevice_ctx_init(buffer) < 0) {
        av_buffer_unref(&buffer);
        return false;
    }
    decoder->device = buffer;
    return true;
}

static bool supports_d3d11(const AVCodec *codec)
{
    const AVCodecHWConfig *config;
    for (int i = 0; (config = avcodec_get_hw_config(codec, i)); ++i) {
        if (config->pix_fmt == AV_PIX_FMT_D3D11 &&
            config->device_type == AV_HWDEVICE_TYPE_D3D11VA &&
            (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) return true;
    }
    return false;
}
#endif

static int setup_video(int format, int width, int height, int fps, void *context, int flags)
{
    (void)width;
    (void)height;
    (void)fps;
    (void)flags;
    beam_decoder *decoder = context;
    const AVCodec *codec = find_codec(format);
    if (!codec || !(decoder->formats & format)) return -1;
    avcodec_free_context(&decoder->codec);
#ifdef BEAM_MEDIA_VIEWER
    const AVCodec *hardware = format == VIDEO_FORMAT_AV1_MAIN8 ? avcodec_find_decoder_by_name("av1") : codec;
    if (decoder->device && hardware && supports_d3d11(hardware)) {
        decoder->codec = open_codec(hardware, decoder->device, choose_d3d11);
    }
#endif
    if (!decoder->codec) decoder->codec = open_codec(codec, NULL, NULL);
    if (!decoder->codec) return -1;
    decoder->negotiated = format;
    return 0;
}

int beam_decoder_negotiated(const beam_decoder *decoder)
{
    return decoder->negotiated;
}

bool beam_decoder_is_hardware(const beam_decoder *decoder)
{
    return decoder->codec && decoder->codec->hw_device_ctx;
}

bool beam_decoder_use_software(beam_decoder *decoder)
{
    if (!decoder->codec->hw_device_ctx) return true;
    const AVCodec *codec = find_codec(decoder->negotiated);
    AVCodecContext *software = codec ? open_codec(codec, NULL, NULL) : NULL;
    if (!software) return false;
    avcodec_free_context(&decoder->codec);
    av_buffer_unref(&decoder->device);
    decoder->codec = software;
    LiRequestIdrFrame();
    return true;
}

void beam_decoder_free(beam_decoder *decoder)
{
    av_frame_free(&decoder->frame);
    avcodec_free_context(&decoder->codec);
    av_buffer_unref(&decoder->device);
    free(decoder);
}

const char *beam_launch_extension(void)
{
    return LiGetLaunchUrlQueryParameters();
}

int32_t beam_native_prepare(const beam_connection *request, beam_decoder *decoder)
{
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
    stream.supportedVideoFormats = decoder->formats;
    stream.encryptionFlags = ENCFLG_ALL;
    memcpy(stream.remoteInputAesKey, request->key, sizeof(stream.remoteInputAesKey));
    memcpy(stream.remoteInputAesIv, request->iv, sizeof(stream.remoteInputAesIv));

    CONNECTION_LISTENER_CALLBACKS events;
    LiInitializeConnectionCallbacks(&events);
    events.connectionTerminated = beam_transport_terminated;
    events.beamVideoFrame = beam_network_video_frame;
    events.connectionStatusUpdate = networkConnectionStatus;
#ifdef BEAM_MEDIA_VIEWER
    if (request->gamepad) {
        events.rumble = beam_viewer_rumble;
        events.rumbleTriggers = beam_viewer_trigger_rumble;
        events.setControllerLED = beam_viewer_controller_led;
    }
#endif
    DECODER_RENDERER_CALLBACKS renderer;
    LiInitializeVideoCallbacks(&renderer);
    renderer.setup = setup_video;
    renderer.capabilities = CAPABILITY_PULL_RENDERER;

    PAUDIO_RENDERER_CALLBACKS audio = NULL;
#ifdef BEAM_MEDIA_VIEWER
    AUDIO_RENDERER_CALLBACKS playback;
    if (request->client_audio) {
        LiInitializeAudioCallbacks(&playback);
        playback.init = start_audio;
        playback.decodeAndPlaySample = beam_audio_packet;
        playback.cleanup = beam_audio_stop;
        audio = &playback;
    }
#endif
    const int result = beam_connection_prepare(&host, &stream, &events, &renderer, audio);
    SecureZeroMemory(stream.remoteInputAesKey, sizeof(stream.remoteInputAesKey));
    SecureZeroMemory(stream.remoteInputAesIv, sizeof(stream.remoteInputAesIv));
    return result;
}

void beam_frame_free(AVFrame *frame)
{
    av_frame_free(&frame);
}

#ifdef BEAM_MEDIA_VIEWER
bool beam_copy_preview(const AVFrame *frame, uint8_t *output, int width, int height)
{
    if (frame->width != width || frame->height != height ||
        (frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUVJ420P)) {
        return false;
    }
    for (int plane = 0; plane < 3; ++plane) {
        const int row_bytes = plane ? width / 2 : width;
        const int rows = plane ? height / 2 : height;
        if (!frame->data[plane] || frame->linesize[plane] < row_bytes) return false;
        for (int row = 0; row < rows; ++row) {
            memcpy(output, frame->data[plane] + (size_t)row * frame->linesize[plane], row_bytes);
            output += row_bytes;
        }
    }
    return true;
}
#endif

int beam_decode_frame(beam_decoder *decoder, const uint8_t *data, int length,
    bool keyframe, beam_sample *sample, AVFrame **output)
{
    if (!data || length <= 0) {
        avcodec_flush_buffers(decoder->codec);
        return AVERROR_INVALIDDATA;
    }
    AVPacket packet = {0};
    packet.data = (uint8_t *)data;
    packet.size = length;
    packet.pts = packet.dts = AV_NOPTS_VALUE;
    if (keyframe) packet.flags = AV_PKT_FLAG_KEY;

    int result = avcodec_send_packet(decoder->codec, &packet);
    if (result < 0) goto failed;
    while ((result = avcodec_receive_frame(decoder->codec, decoder->frame)) == 0) {
        ++sample->decoded;
        sample->hardware = decoder->frame->format == AV_PIX_FMT_D3D11;
        sample->width = (uint32_t) decoder->frame->width;
        sample->height = (uint32_t) decoder->frame->height;
        if (output) {
            if (!*output) *output = av_frame_alloc();
            if (*output) {
                av_frame_unref(*output);
                av_frame_move_ref(*output, decoder->frame);
            }
        }
        av_frame_unref(decoder->frame);
    }
    if (result == AVERROR(EAGAIN)) return 0;
failed:
    avcodec_flush_buffers(decoder->codec);
    return result;
}

