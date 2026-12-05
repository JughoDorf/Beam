/**
 * @file src/video.cpp
 * @brief Definitions for video.
 */
// standard includes
#include <algorithm>
#include <atomic>
#include <bitset>
#include <exception>
#include <list>
#include <mutex>
#include <new>
#include <thread>
#include <utility>

// lib includes
#include <boost/pointer_cast.hpp>

extern "C" {
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

// local includes
#include "process.h"
#include "src/beam/display_switch.h"
#include "src/beam/encoder_warmup.h"
#ifdef BEAM_RUST_HOST
  #include "src/beam/avcodec_encoder.h"
  #include "src/beam/capture_frames_rust.h"
  #include "src/beam/capture_pool_rust.h"
  #include "src/beam/capture_session_rust.h"
  #include "src/beam/capture_subscribers_rust.h"
  #include "src/beam/capture_worker_rust.h"
  #include "src/beam/encode_loop_rust.h"
  #include "src/beam/encoder_probe_rust.h"
  #include "src/beam/media_queue_rust.h"
#endif
#include "src/beam/capture_lifecycle.h"
#include "src/beam/capture_target.h"
#include "cbs.h"
#include "config.h"
#include "display_device.h"
#include "globals.h"
#include "input.h"
#include "logging.h"
#include "nvenc/nvenc_base.h"
#include "platform/common.h"
#include "sync.h"
#include "video.h"

#ifdef _WIN32
  #include "platform/windows/virtual_display.h"
  #ifdef BEAM_RUST_HOST
    #include "src/beam/software_capture_rust.h"
  #endif
extern "C" {
  #include <libavutil/hwcontext_d3d11va.h>
}
#endif

using namespace std::literals;

namespace video {

  /**
   * @brief Check if we can allow probing for the encoders.
   * @return True if there should be no issues with the probing, false if we should prevent it.
   */
  static bool allow_encoder_probing(const display_device::EnumeratedDeviceList &devices) {
    // // If there are no devices, then either the API is not working correctly or OS does not support the lib.
    // // Either way we should not block the probing in this case as we can't tell what's wrong.
    // if (devices.empty()) {
    //   return true;
    // }

    if (devices.empty()) {
      #ifdef _WIN32
      // We'll create a temporary virtual display for probing anyways.
      if (VDISPLAY::driverStatus() == VDISPLAY::DRIVER_STATUS::OK) {
        return false;
      }
      #endif
        return true;
    }

    // Since Windows 11 24H2, it is possible that there will be no active devices present
    // for some reason (probably a bug). Trying to probe encoders in such a state locks/breaks the DXGI
    // and also the display device for Windows. So we must have at least 1 active device.
    const bool at_least_one_device_is_active = std::any_of(std::begin(devices), std::end(devices), [](const auto &device) {
      // If device has additional info, it is active.
      return static_cast<bool>(device.m_info);
    });

    if (at_least_one_device_is_active) {
      return true;
    }

    BOOST_LOG(error) << "No display devices are active at the moment! Cannot probe the encoders.";
    return false;
  }

  bool allow_encoder_probing() {
    return allow_encoder_probing(display_device::enumerate_devices());
  }

  void free_ctx(AVCodecContext *ctx) {
    avcodec_free_context(&ctx);
  }

  void free_frame(AVFrame *frame) {
    av_frame_free(&frame);
  }

  void free_buffer(AVBufferRef *ref) {
    av_buffer_unref(&ref);
  }

  namespace nv {

    enum class profile_h264_e : int {
      high = 2,  ///< High profile
      high_444p = 3,  ///< High 4:4:4 Predictive profile
    };

    enum class profile_hevc_e : int {
      main = 0,  ///< Main profile
      main_10 = 1,  ///< Main 10 profile
      rext = 2,  ///< Rext profile
    };

  }  // namespace nv

  namespace qsv {

    enum class profile_h264_e : int {
      high = 100,  ///< High profile
      high_444p = 244,  ///< High 4:4:4 Predictive profile
    };

    enum class profile_hevc_e : int {
      main = 1,  ///< Main profile
      main_10 = 2,  ///< Main 10 profile
      rext = 4,  ///< RExt profile
    };

    enum class profile_av1_e : int {
      main = 1,  ///< Main profile
      high = 2,  ///< High profile
    };

  }  // namespace qsv

  util::Either<avcodec_buffer_t, int> dxgi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int> vaapi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int> cuda_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int> vt_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);

  class avcodec_software_encode_device_t: public platf::avcodec_encode_device_t {
  public:
    int convert(platf::img_t &img) override {
      // If we need to add aspect ratio padding, we need to scale into an intermediate output buffer
      bool requires_padding = (sw_frame->width != sws_output_frame->width || sw_frame->height != sws_output_frame->height);

      // Setup the input frame using the caller's img_t
      sws_input_frame->data[0] = img.data;
      sws_input_frame->linesize[0] = img.row_pitch;

#if defined(_WIN32) && defined(BEAM_RUST_HOST)
      // libswscale makes a deep copy when the input frame has no AVBufferRef.
      // Keep its original row padding for odd widths when resampling chroma.
      if (img.width % 2 == 0 && img.width == sws_input_frame->width && img.height == sws_input_frame->height) {
        sws_input_frame->buf[0] = platf::dxgi::share_capture_pixels(img);
      }
#endif

      // Perform color conversion and scaling to the final size
      auto status = sws_scale_frame(sws.get(), requires_padding ? sws_output_frame.get() : sw_frame.get(), sws_input_frame.get());
#if defined(_WIN32) && defined(BEAM_RUST_HOST)
      av_buffer_unref(&sws_input_frame->buf[0]);
#endif
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error) << "Couldn't scale frame: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
        return -1;
      }

      // If we require aspect ratio padding, copy the output frame into the final padded frame
      if (requires_padding) {
        auto fmt_desc = av_pix_fmt_desc_get((AVPixelFormat) sws_output_frame->format);
        auto planes = av_pix_fmt_count_planes((AVPixelFormat) sws_output_frame->format);
        for (int plane = 0; plane < planes; plane++) {
          auto shift_h = plane == 0 ? 0 : fmt_desc->log2_chroma_h;
          auto shift_w = plane == 0 ? 0 : fmt_desc->log2_chroma_w;
          auto offset = ((offsetW >> shift_w) * fmt_desc->comp[plane].step) + (offsetH >> shift_h) * sw_frame->linesize[plane];

          // Copy line-by-line to preserve leading padding for each row
          for (int line = 0; line < sws_output_frame->height >> shift_h; line++) {
            memcpy(sw_frame->data[plane] + offset + (line * sw_frame->linesize[plane]), sws_output_frame->data[plane] + (line * sws_output_frame->linesize[plane]), (size_t) (sws_output_frame->width >> shift_w) * fmt_desc->comp[plane].step);
          }
        }
      }

      // If frame is not a software frame, it means we still need to transfer from main memory
      // to vram memory
      if (frame->hw_frames_ctx) {
        auto status = av_hwframe_transfer_data(frame, sw_frame.get(), 0);
        if (status < 0) {
          char string[AV_ERROR_MAX_STRING_SIZE];
          BOOST_LOG(error) << "Failed to transfer image data to hardware frame: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
          return -1;
        }
      }

      return 0;
    }

    int set_frame(AVFrame *frame, AVBufferRef *hw_frames_ctx) override {
      this->frame = frame;

      // If it's a hwframe, allocate buffers for hardware
      if (hw_frames_ctx) {
        hw_frame.reset(frame);

        if (av_hwframe_get_buffer(hw_frames_ctx, frame, 0)) {
          return -1;
        }
      } else {
        sw_frame.reset(frame);
      }

      return 0;
    }

    void apply_colorspace() override {
      auto avcodec_colorspace = avcodec_colorspace_from_sunshine_colorspace(colorspace);
      sws_setColorspaceDetails(sws.get(), sws_getCoefficients(SWS_CS_DEFAULT), 0, sws_getCoefficients(avcodec_colorspace.software_format), avcodec_colorspace.range - 1, 0, 1 << 16, 1 << 16);
    }

    /**
     * When preserving aspect ratio, ensure that padding is black
     */
    void prefill() {
      auto frame = sw_frame ? sw_frame.get() : this->frame;
      av_frame_get_buffer(frame, 0);
      av_frame_make_writable(frame);
      ptrdiff_t linesize[4] = {frame->linesize[0], frame->linesize[1], frame->linesize[2], frame->linesize[3]};
      av_image_fill_black(frame->data, linesize, (AVPixelFormat) frame->format, frame->color_range, frame->width, frame->height);
    }

    int init(int in_width, int in_height, AVFrame *frame, AVPixelFormat format, bool hardware) {
      // If the device used is hardware, yet the image resides on main memory
      if (hardware) {
        sw_frame.reset(av_frame_alloc());

        sw_frame->width = frame->width;
        sw_frame->height = frame->height;
        sw_frame->format = format;
      } else {
        this->frame = frame;
      }

      // Fill aspect ratio padding in the destination frame
      prefill();

      auto out_width = frame->width;
      auto out_height = frame->height;

      // Ensure aspect ratio is maintained
      auto scalar = std::fminf((float) out_width / in_width, (float) out_height / in_height);
      out_width = in_width * scalar;
      out_height = in_height * scalar;

      sws_input_frame.reset(av_frame_alloc());
      sws_input_frame->width = in_width;
      sws_input_frame->height = in_height;
      sws_input_frame->format = AV_PIX_FMT_BGR0;

      sws_output_frame.reset(av_frame_alloc());
      sws_output_frame->width = out_width;
      sws_output_frame->height = out_height;
      sws_output_frame->format = format;

      // Result is always positive
      offsetW = (frame->width - out_width) / 2;
      offsetH = (frame->height - out_height) / 2;

      sws.reset(sws_alloc_context());
      if (!sws) {
        return -1;
      }

      AVDictionary *options {nullptr};
      av_dict_set_int(&options, "srcw", sws_input_frame->width, 0);
      av_dict_set_int(&options, "srch", sws_input_frame->height, 0);
      av_dict_set_int(&options, "src_format", sws_input_frame->format, 0);
      av_dict_set_int(&options, "dstw", sws_output_frame->width, 0);
      av_dict_set_int(&options, "dsth", sws_output_frame->height, 0);
      av_dict_set_int(&options, "dst_format", sws_output_frame->format, 0);
      av_dict_set_int(&options, "sws_flags", SWS_LANCZOS | SWS_ACCURATE_RND, 0);
      av_dict_set_int(&options, "threads", config::video.min_threads, 0);

      auto status = av_opt_set_dict(sws.get(), &options);
      av_dict_free(&options);
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error) << "Failed to set SWS options: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
        return -1;
      }

      status = sws_init_context(sws.get(), nullptr, nullptr);
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error) << "Failed to initialize SWS: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
        return -1;
      }

      return 0;
    }

    // Store ownership when frame is hw_frame
    avcodec_frame_t hw_frame;

    avcodec_frame_t sw_frame;
    avcodec_frame_t sws_input_frame;
    avcodec_frame_t sws_output_frame;
    sws_t sws;

    // Offset of input image to output frame in pixels
    int offsetW;
    int offsetH;
  };

  enum flag_e : uint32_t {
    DEFAULT = 0,  ///< Default flags
    PARALLEL_ENCODING = 1 << 1,  ///< Capture and encoding can run concurrently on separate threads
    H264_ONLY = 1 << 2,  ///< When HEVC is too heavy
    LIMITED_GOP_SIZE = 1 << 3,  ///< Some encoders don't like it when you have an infinite GOP_SIZE. e.g. VAAPI
    SINGLE_SLICE_ONLY = 1 << 4,  ///< Never use multiple slices. Older intel iGPU's ruin it for everyone else
    CBR_WITH_VBR = 1 << 5,  ///< Use a VBR rate control mode to simulate CBR
    RELAXED_COMPLIANCE = 1 << 6,  ///< Use FF_COMPLIANCE_UNOFFICIAL compliance mode
    NO_RC_BUF_LIMIT = 1 << 7,  ///< Don't set rc_buffer_size
    REF_FRAMES_INVALIDATION = 1 << 8,  ///< Support reference frames invalidation
    ALWAYS_REPROBE = 1 << 9,  ///< This is an encoder of last resort and we want to aggressively probe for a better one
    YUV444_SUPPORT = 1 << 10,  ///< Encoder may support 4:4:4 chroma sampling depending on hardware
    ASYNC_TEARDOWN = 1 << 11,  ///< Encoder supports async teardown on a different thread
  };

#ifdef BEAM_RUST_HOST
  static const beam::avcodec::codec avcodec_calls {
    [](const void *descriptor) noexcept {
      return static_cast<void *>(avcodec_alloc_context3(static_cast<const AVCodec *>(descriptor)));
    },
    [](void *context) noexcept {
      auto av_context = static_cast<AVCodecContext *>(context);
      avcodec_free_context(&av_context);
    },
    [](void *context, const void *descriptor, void **raw_options) noexcept {
      auto options = static_cast<AVDictionary *>(*raw_options);
      const auto status = avcodec_open2(static_cast<AVCodecContext *>(context),
        static_cast<const AVCodec *>(descriptor), &options);
      *raw_options = options;
      return status;
    },
    [](void *options) noexcept {
      auto dictionary = static_cast<AVDictionary *>(options);
      av_dict_free(&dictionary);
    },
    [](void *context, const void *frame) noexcept {
      return avcodec_send_frame(static_cast<AVCodecContext *>(context), static_cast<const AVFrame *>(frame));
    },
    [](void *context, void *packet) noexcept {
      return avcodec_receive_packet(static_cast<AVCodecContext *>(context), static_cast<AVPacket *>(packet));
    },
    []() noexcept { return static_cast<void *>(av_packet_alloc()); },
    [](void *packet) noexcept {
      auto av_packet = static_cast<AVPacket *>(packet);
      av_packet_free(&av_packet);
    },
    AVERROR(EAGAIN), AVERROR_EOF, AVERROR(ENOMEM),
  };
  using avcodec_owner_t = std::unique_ptr<void, decltype(&beam::avcodec::beam_avcodec_encoder_free)>;
#else
  using avcodec_owner_t = avcodec_ctx_t;
#endif

  class avcodec_encode_session_t: public encode_session_t {
  public:
    avcodec_encode_session_t(avcodec_owner_t &&encoder, std::unique_ptr<platf::avcodec_encode_device_t> encode_device, int inject):
        encoder {std::move(encoder)},
        device {std::move(encode_device)},
        inject {inject} {
    }

    ~avcodec_encode_session_t() {
#ifndef BEAM_RUST_HOST
      // Flush any remaining frames in the encoder
      if (avcodec_send_frame(encoder.get(), nullptr) == 0) {
        packet_raw_avcodec pkt;
        while (pkt.av_packet && avcodec_receive_packet(encoder.get(), pkt.av_packet) == 0);
      }
#endif

      // Order matters here because the context relies on the hwdevice still being valid
      encoder.reset();
      device.reset();
    }

    const AVCodecContext *context() const {
#ifdef BEAM_RUST_HOST
      return static_cast<const AVCodecContext *>(beam::avcodec::beam_avcodec_encoder_context(encoder.get()));
#else
      return encoder.get();
#endif
    }

    AVCodecContext *context() {
      return const_cast<AVCodecContext *>(std::as_const(*this).context());
    }

    int convert(platf::img_t &img) override {
      if (!device) {
        return -1;
      }
      return device->convert(img);
    }

    void request_idr_frame() override {
      if (device && device->frame) {
        auto &frame = device->frame;
        frame->pict_type = AV_PICTURE_TYPE_I;
        frame->flags |= AV_FRAME_FLAG_KEY;
      }
    }

    void request_normal_frame() override {
      if (device && device->frame) {
        auto &frame = device->frame;
        frame->pict_type = AV_PICTURE_TYPE_NONE;
        frame->flags &= ~AV_FRAME_FLAG_KEY;
      }
    }

    void invalidate_ref_frames(int64_t first_frame, int64_t last_frame) override {
      BOOST_LOG(error) << "Encoder doesn't support reference frame invalidation";
      request_idr_frame();
    }

    bool network_rate_supported() const override {
      auto *ctx = context();
      if (!ctx->codec) return false;
      const std::string_view name = ctx->codec->name;
      return name == "h264_qsv" || name == "hevc_qsv" || name == "av1_qsv";
    }

    bool set_network_rate_kbps(int kbps) override {
      if (!network_rate_supported() || kbps < 1 || kbps > 1000000) return false;
      auto &ctx = *context();
      if (!beam_original_rate) beam_original_rate = std::array<int64_t, 5> {
        ctx.bit_rate, ctx.rc_max_rate, ctx.rc_min_rate, ctx.rc_buffer_size, ctx.rc_initial_buffer_occupancy};
      const auto &base = *beam_original_rate;
      if (base[1] <= 0) return false;
      const int64_t bps = int64_t(kbps) * 1000;
      ctx.bit_rate = std::max<int64_t>(1, bps - std::max<int64_t>(0, base[1] - base[0]));
      ctx.rc_max_rate = bps;
      ctx.rc_min_rate = base[2] > 0 ? bps : 0;
      ctx.rc_buffer_size = base[3] > 0 ? int(std::max<int64_t>(1, base[3] * bps / base[1])) : 0;
      ctx.rc_initial_buffer_occupancy = base[4] > 0 ? int(base[4] * bps / base[1]) : 0;
      return true;  // FFmpeg QSV performs MFXVideoENCODE_Reset on the next frame.
    }

    std::optional<std::array<int64_t, 5>> beam_original_rate;

    avcodec_owner_t encoder;
    std::unique_ptr<platf::avcodec_encode_device_t> device;

    std::shared_ptr<const std::vector<packet_raw_t::replace_t>> replacements;

    // inject sps/vps data into idr pictures
    int inject;
  };

  class nvenc_encode_session_t: public encode_session_t {
  public:
    nvenc_encode_session_t(std::unique_ptr<platf::nvenc_encode_device_t> encode_device):
        device(std::move(encode_device)) {
    }

    int convert(platf::img_t &img) override {
      if (!device) {
        return -1;
      }
      return device->convert(img);
    }

    void request_idr_frame() override {
      force_idr = true;
    }

    void request_normal_frame() override {
      force_idr = false;
    }

    void invalidate_ref_frames(int64_t first_frame, int64_t last_frame) override {
      if (!device || !device->nvenc) {
        return;
      }

      if (!device->nvenc->invalidate_ref_frames(first_frame, last_frame)) {
        force_idr = true;
      }
    }

    bool network_rate_supported() const override { return device && device->nvenc; }
    bool set_network_rate_kbps(int kbps) override {
      return device && device->nvenc && device->nvenc->set_network_bitrate(kbps);
    }

    nvenc::nvenc_encoded_frame encode_frame(uint64_t frame_index) {
      if (!device || !device->nvenc) {
        return {};
      }

      auto result = device->nvenc->encode_frame(frame_index, force_idr);
      force_idr = false;
      return result;
    }

  private:
    std::unique_ptr<platf::nvenc_encode_device_t> device;
    bool force_idr = false;
  };

#ifdef BEAM_RUST_HOST
  using encoded_video_queue_t = beam::media_queue;
#else
  using encoded_video_queue_t = safe::queue_t<packet_t>;
#endif

  struct sync_session_ctx_t {
    safe::signal_t *join_event;
    safe::mail_raw_t::event_t<bool> shutdown_event;
    encoded_video_queue_t *packets;
    safe::mail_raw_t::event_t<bool> idr_events;
    safe::mail_raw_t::event_t<hdr_info_t> hdr_events;
    safe::mail_raw_t::event_t<input::touch_port_t> touch_port_events;

    config_t config;
    int frame_nr;
    void *channel_data;
  };

  struct sync_session_t {
    sync_session_ctx_t *ctx;
    std::unique_ptr<encode_session_t> session;
  };

  using encode_session_ctx_queue_t = safe::queue_t<sync_session_ctx_t>;
  using encode_e = platf::capture_e;

#ifdef BEAM_RUST_HOST
  using capture_images_t = std::shared_ptr<beam::capture_frames::latest_frame<platf::img_t>>;
#else
  using capture_images_t = img_event_t;
#endif

  struct capture_ctx_t {
    capture_images_t images;
    config_t config;
  };

#ifdef BEAM_RUST_HOST
  namespace subscriptions = beam::capture_subscribers;
  using native_frame_t = std::shared_ptr<platf::img_t>;

  static constexpr subscriptions::Operations capture_subscriber_operations {
    .running = [](void *ctx) noexcept { return static_cast<capture_ctx_t *>(ctx)->images->running(); },
    .release = [](void *ctx) noexcept {
      std::unique_ptr<capture_ctx_t> subscriber {static_cast<capture_ctx_t *>(ctx)};
      subscriber->images->stop();
    },
    .publish = [](void *ctx, const void *frame) noexcept {
      static_cast<capture_ctx_t *>(ctx)->images->raise(*static_cast<const native_frame_t *>(frame));
    },
    .discard = [](void *ctx) noexcept { static_cast<capture_ctx_t *>(ctx)->images->discard(); },
    .copy_config = [](void *ctx, void *config) noexcept {
      try {
        static_cast<std::optional<config_t> *>(config)->emplace(static_cast<capture_ctx_t *>(ctx)->config);
        return true;
      } catch (...) {
        return false;
      }
    },
  };
#endif

  using beam::screens::capture_phase;

  struct capture_thread_async_ctx_t {
#ifdef BEAM_RUST_HOST
    std::unique_ptr<subscriptions::Feed, decltype(&subscriptions::beam_capture_subscribers_free)> subscribers {
      nullptr, subscriptions::beam_capture_subscribers_free
    };
#else
    std::shared_ptr<safe::queue_t<capture_ctx_t>> capture_ctx_queue;
#endif
    std::thread capture_thread;
    std::atomic<bool> stop_requested {false};

    bool running() const {
      return !stop_requested.load(std::memory_order_acquire);
    }

    void request_stop() {
      stop_requested.store(true, std::memory_order_release);
#ifdef BEAM_RUST_HOST
      subscriptions::beam_capture_subscribers_stop(subscribers.get());
#else
      capture_ctx_queue->stop();
#endif
    }

    beam::screens::capture_lifecycle lifecycle;
    const encoder_t *encoder_p;
    sync_util::sync_t<std::weak_ptr<platf::display_t>> display_wp;

    void publish_display(const std::shared_ptr<platf::display_t> &display, capture_phase phase) {
      auto lock = display_wp.lock();
      *display_wp = display;
      lifecycle.publish(phase);
    }

    std::shared_ptr<platf::display_t> ready_display() {
      auto lock = display_wp.lock();
      if (lifecycle.phase() != capture_phase::ready) return {};
      return display_wp->lock();
    }
  };

  struct capture_thread_sync_ctx_t {
    encode_session_ctx_queue_t encode_session_ctx_queue {30};
  };

  int start_capture_sync(capture_thread_sync_ctx_t &ctx);
  void end_capture_sync(capture_thread_sync_ctx_t &ctx);
  int start_capture_async(capture_thread_async_ctx_t &ctx);
  void end_capture_async(capture_thread_async_ctx_t &ctx);

  // Keep a reference counter to ensure the capture thread only runs when other threads have a reference to the capture thread
  auto capture_thread_async = safe::make_shared<capture_thread_async_ctx_t>(start_capture_async, end_capture_async);
  auto capture_thread_sync = safe::make_shared<capture_thread_sync_ctx_t>(start_capture_sync, end_capture_sync);

#ifdef _WIN32
  encoder_t nvenc {
    "nvenc"sv,
    std::make_unique<encoder_platform_formats_nvenc>(
      platf::mem_type_e::dxgi,
      platf::pix_fmt_e::nv12,
      platf::pix_fmt_e::p010,
      platf::pix_fmt_e::ayuv,
      platf::pix_fmt_e::yuv444p16
    ),
    {
      {},  // Common options
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_nvenc"s,
    },
    {
      {},  // Common options
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_nvenc"s,
    },
    {
      {},  // Common options
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "h264_nvenc"s,
    },
    PARALLEL_ENCODING | REF_FRAMES_INVALIDATION | YUV444_SUPPORT | ASYNC_TEARDOWN  // flags
  };
#elif !defined(__APPLE__)
  encoder_t nvenc {
    "nvenc"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
  #ifdef _WIN32
      AV_HWDEVICE_TYPE_D3D11VA,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_D3D11,
  #else
      AV_HWDEVICE_TYPE_CUDA,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_CUDA,
  #endif
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_NONE,
  #ifdef _WIN32
      dxgi_init_avcodec_hardware_input_buffer
  #else
      cuda_init_avcodec_hardware_input_buffer
  #endif
    ),
    {
      // Common options
      {
        {"delay"s, 0},
        {"forced-idr"s, 1},
        {"zerolatency"s, 1},
        {"surfaces"s, 1},
        {"cbr_padding"s, false},
        {"preset"s, &config::video.nv_legacy.preset},
        {"tune"s, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY},
        {"rc"s, NV_ENC_PARAMS_RC_CBR},
        {"multipass"s, &config::video.nv_legacy.multipass},
        {"aq"s, &config::video.nv_legacy.aq},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_nvenc"s,
    },
    {
      // Common options
      {
        {"delay"s, 0},
        {"forced-idr"s, 1},
        {"zerolatency"s, 1},
        {"surfaces"s, 1},
        {"cbr_padding"s, false},
        {"preset"s, &config::video.nv_legacy.preset},
        {"tune"s, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY},
        {"rc"s, NV_ENC_PARAMS_RC_CBR},
        {"multipass"s, &config::video.nv_legacy.multipass},
        {"aq"s, &config::video.nv_legacy.aq},
      },
      {
        // SDR-specific options
        {"profile"s, (int) nv::profile_hevc_e::main},
      },
      {
        // HDR-specific options
        {"profile"s, (int) nv::profile_hevc_e::main_10},
      },
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_nvenc"s,
    },
    {
      {
        {"delay"s, 0},
        {"forced-idr"s, 1},
        {"zerolatency"s, 1},
        {"surfaces"s, 1},
        {"cbr_padding"s, false},
        {"preset"s, &config::video.nv_legacy.preset},
        {"tune"s, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY},
        {"rc"s, NV_ENC_PARAMS_RC_CBR},
        {"coder"s, &config::video.nv_legacy.h264_coder},
        {"multipass"s, &config::video.nv_legacy.multipass},
        {"aq"s, &config::video.nv_legacy.aq},
      },
      {
        // SDR-specific options
        {"profile"s, (int) nv::profile_h264_e::high},
      },
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "h264_nvenc"s,
    },
    PARALLEL_ENCODING
  };
#endif

#ifdef _WIN32
  encoder_t quicksync {
    "quicksync"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_D3D11VA,
      AV_HWDEVICE_TYPE_QSV,
      AV_PIX_FMT_QSV,
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_VUYX,
      AV_PIX_FMT_XV30,
      dxgi_init_avcodec_hardware_input_buffer
    ),
    {
      // Common options
      {
        {"preset"s, &config::video.qsv.qsv_preset},
        {"forced_idr"s, 1},
        {"async_depth"s, 1},
        {"low_delay_brc"s, 1},
        {"low_power"s, 1},
      },
      {
        // SDR-specific options
        {"profile"s, (int) qsv::profile_av1_e::main},
      },
      {
        // HDR-specific options
        {"profile"s, (int) qsv::profile_av1_e::main},
      },
      {
        // YUV444 SDR-specific options
        {"profile"s, (int) qsv::profile_av1_e::high},
      },
      {
        // YUV444 HDR-specific options
        {"profile"s, (int) qsv::profile_av1_e::high},
      },
      {},  // Fallback options
      "av1_qsv"s,
    },
    {
      // Common options
      {
        {"preset"s, &config::video.qsv.qsv_preset},
        {"forced_idr"s, 1},
        {"async_depth"s, 1},
        {"low_delay_brc"s, 1},
        {"low_power"s, 1},
        {"recovery_point_sei"s, 0},
        {"pic_timing_sei"s, 0},
      },
      {
        // SDR-specific options
        {"profile"s, (int) qsv::profile_hevc_e::main},
      },
      {
        // HDR-specific options
        {"profile"s, (int) qsv::profile_hevc_e::main_10},
      },
      {
        // YUV444 SDR-specific options
        {"profile"s, (int) qsv::profile_hevc_e::rext},
      },
      {
        // YUV444 HDR-specific options
        {"profile"s, (int) qsv::profile_hevc_e::rext},
      },
      {
        // Fallback options
        {"low_power"s, []() {
           return config::video.qsv.qsv_slow_hevc ? 0 : 1;
         }},
      },
      "hevc_qsv"s,
    },
    {
      // Common options
      {
        {"preset"s, &config::video.qsv.qsv_preset},
        {"cavlc"s, &config::video.qsv.qsv_cavlc},
        {"forced_idr"s, 1},
        {"async_depth"s, 1},
        {"low_delay_brc"s, 1},
        {"low_power"s, 1},
        {"recovery_point_sei"s, 0},
        {"vcm"s, 1},
        {"pic_timing_sei"s, 0},
        {"max_dec_frame_buffering"s, 1},
      },
      {
        // SDR-specific options
        {"profile"s, (int) qsv::profile_h264_e::high},
      },
      {},  // HDR-specific options
      {
        // YUV444 SDR-specific options
        {"profile"s, (int) qsv::profile_h264_e::high_444p},
      },
      {},  // YUV444 HDR-specific options
      {
        // Fallback options
        {"low_power"s, 0},  // Some old/low-end Intel GPUs don't support low power encoding
      },
      "h264_qsv"s,
    },
    PARALLEL_ENCODING | CBR_WITH_VBR | RELAXED_COMPLIANCE | NO_RC_BUF_LIMIT | YUV444_SUPPORT
  };

  encoder_t amdvce {
    "amdvce"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_D3D11VA,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_D3D11,
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_NONE,
      dxgi_init_avcodec_hardware_input_buffer
    ),
    {
      // Common options
      {
        {"filler_data"s, false},
        {"forced_idr"s, 1},
        {"latency"s, "lowest_latency"s},
        {"async_depth"s, 1},
        {"skip_frame"s, 0},
        {"log_to_dbg"s, []() {
           return config::sunshine.min_log_level < 2 ? 1 : 0;
         }},
        {"preencode"s, &config::video.amd.amd_preanalysis},
        {"quality"s, &config::video.amd.amd_quality_av1},
        {"rc"s, &config::video.amd.amd_rc_av1},
        {"usage"s, &config::video.amd.amd_usage_av1},
        {"enforce_hrd"s, &config::video.amd.amd_enforce_hrd},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_amf"s,
    },
    {
      // Common options
      {
        {"filler_data"s, false},
        {"forced_idr"s, 1},
        {"latency"s, 1},
        {"async_depth"s, 1},
        {"skip_frame"s, 0},
        {"log_to_dbg"s, []() {
           return config::sunshine.min_log_level < 2 ? 1 : 0;
         }},
        {"gops_per_idr"s, 1},
        {"header_insertion_mode"s, "idr"s},
        {"preencode"s, &config::video.amd.amd_preanalysis},
        {"quality"s, &config::video.amd.amd_quality_hevc},
        {"rc"s, &config::video.amd.amd_rc_hevc},
        {"usage"s, &config::video.amd.amd_usage_hevc},
        {"vbaq"s, &config::video.amd.amd_vbaq},
        {"enforce_hrd"s, &config::video.amd.amd_enforce_hrd},
        {"level"s, [](const config_t &cfg) {
           auto size = cfg.width * cfg.height;
           // For 4K and below, try to use level 5.1 or 5.2 if possible
           if (size <= 8912896) {
             if (size * cfg.framerate <= 534773760) {
               return "5.1"s;
             } else if (size * cfg.framerate <= 1069547520) {
               return "5.2"s;
             }
           }
           return "auto"s;
         }},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_amf"s,
    },
    {
      // Common options
      {
        {"filler_data"s, false},
        {"forced_idr"s, 1},
        {"latency"s, 1},
        {"async_depth"s, 1},
        {"frame_skipping"s, 0},
        {"log_to_dbg"s, []() {
           return config::sunshine.min_log_level < 2 ? 1 : 0;
         }},
        {"preencode"s, &config::video.amd.amd_preanalysis},
        {"quality"s, &config::video.amd.amd_quality_h264},
        {"rc"s, &config::video.amd.amd_rc_h264},
        {"usage"s, &config::video.amd.amd_usage_h264},
        {"vbaq"s, &config::video.amd.amd_vbaq},
        {"coder"s, &config::video.amd.amd_coder},
        {"enforce_hrd"s, &config::video.amd.amd_enforce_hrd},
      },
      {},  // SDR-specific options (Beam: Beam's "profile" named a field video::config_t has not)
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {
        // Fallback options
        {"usage"s, 2 /* AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY */},  // Workaround for https://github.com/GPUOpen-LibrariesAndSDKs/AMF/issues/410
      },
      "h264_amf"s,
    },
    PARALLEL_ENCODING
  };
#endif

  encoder_t software {
    "software"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_NONE,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_YUV420P,
      AV_PIX_FMT_YUV420P10,
      AV_PIX_FMT_YUV444P,
      AV_PIX_FMT_YUV444P10,
      nullptr
    ),
    {
      // libsvtav1 takes different presets than libx264/libx265.
      // We set an infinite GOP length, use a low delay prediction structure,
      // force I frames to be key frames, and set max bitrate to default to work
      // around a FFmpeg bug with CBR mode.
      {
        {"svtav1-params"s, "keyint=-1:pred-struct=1:force-key-frames=1:mbr=0"s},
        {"preset"s, &config::video.sw.svtav1_preset},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options

#ifdef ENABLE_BROKEN_AV1_ENCODER
           // Due to bugs preventing on-demand IDR frames from working and very poor
           // real-time encoding performance, we do not enable libsvtav1 by default.
           // It is only suitable for testing AV1 until the IDR frame issue is fixed.
      "libsvtav1"s,
#else
      {},
#endif
    },
    {
      // x265's Info SEI is so long that it causes the IDR picture data to be
      // kicked to the 2nd packet in the frame, breaking Moonlight's parsing logic.
      // It also looks like gop_size isn't passed on to x265, so we have to set
      // 'keyint=-1' in the parameters ourselves.
      {
        {"forced-idr"s, 1},
        {"x265-params"s, "info=0:keyint=-1"s},
        {"preset"s, &config::video.sw.sw_preset},
        {"tune"s, &config::video.sw.sw_tune},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "libx265"s,
    },
    {
      // Common options
      {
        {"preset"s, &config::video.sw.sw_preset},
        {"tune"s, &config::video.sw.sw_tune},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "libx264"s,
    },
    H264_ONLY | PARALLEL_ENCODING | ALWAYS_REPROBE | YUV444_SUPPORT
  };

#ifdef __linux__
  encoder_t vaapi {
    "vaapi"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_VAAPI,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_VAAPI,
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_NONE,
      vaapi_init_avcodec_hardware_input_buffer
    ),
    {
      // Common options
      {
        {"async_depth"s, 1},
        {"idr_interval"s, std::numeric_limits<int>::max()},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_vaapi"s,
    },
    {
      // Common options
      {
        {"async_depth"s, 1},
        {"sei"s, 0},
        {"idr_interval"s, std::numeric_limits<int>::max()},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_vaapi"s,
    },
    {
      // Common options
      {
        {"async_depth"s, 1},
        {"sei"s, 0},
        {"idr_interval"s, std::numeric_limits<int>::max()},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "h264_vaapi"s,
    },
    PARALLEL_ENCODING
  };
#endif

#ifdef __APPLE__
  encoder_t videotoolbox {
    "videotoolbox"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_VIDEOTOOLBOX,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_VIDEOTOOLBOX,
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_NONE,
      vt_init_avcodec_hardware_input_buffer
    ),
    {
      // Common options
      {
        {"allow_sw"s, &config::video.vt.vt_allow_sw},
        {"require_sw"s, &config::video.vt.vt_require_sw},
        {"realtime"s, &config::video.vt.vt_realtime},
        {"prio_speed"s, 1},
        {"max_ref_frames"s, 1},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_videotoolbox"s,
    },
    {
      // Common options
      {
        {"allow_sw"s, &config::video.vt.vt_allow_sw},
        {"require_sw"s, &config::video.vt.vt_require_sw},
        {"realtime"s, &config::video.vt.vt_realtime},
        {"prio_speed"s, 1},
        {"max_ref_frames"s, 1},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_videotoolbox"s,
    },
    {
      // Common options
      {
        {"allow_sw"s, &config::video.vt.vt_allow_sw},
        {"require_sw"s, &config::video.vt.vt_require_sw},
        {"realtime"s, &config::video.vt.vt_realtime},
        {"prio_speed"s, 1},
        {"max_ref_frames"s, 1},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {
        // Fallback options
        {"flags"s, "-low_delay"},
      },
      "h264_videotoolbox"s,
    },
    DEFAULT
  };
#endif

  static const std::vector<encoder_t *> encoders {
#ifndef __APPLE__
    &nvenc,
#endif
#ifdef _WIN32
    &quicksync,
    &amdvce,
#endif
#ifdef __linux__
    &vaapi,
#endif
#ifdef __APPLE__
    &videotoolbox,
#endif
    &software
  };

  static encoder_t *chosen_encoder;
  static std::mutex probe_lock;
  int active_hevc_mode;
  int active_av1_mode;
  bool last_encoder_probe_supported_ref_frames_invalidation = false;
  std::array<bool, 3> last_encoder_probe_supported_yuv444_for_codec = {
    true,
    true,
    true
  };

  void reset_display(std::shared_ptr<platf::display_t> &disp, const platf::mem_type_e &type, const std::string &display_name, const config_t &config) {
    // We try this twice, in case we still get an error on reinitialization
    for (int x = 0; x < 2; ++x) {
      disp.reset();
      disp = platf::display(type, display_name, config);
      if (disp) {
        break;
      }

      // The capture code depends on us to sleep between failures
      std::this_thread::sleep_for(200ms);
    }
  }

  /**
   * @brief Update the list of display names before or during a stream.
   * @details This will attempt to keep `current_display_index` pointing at the same display.
   * @param dev_type The encoder device type used for display lookup.
   * @param display_names The list of display names to repopulate.
   * @param current_display_index The current display index or -1 if not yet known.
   */
  namespace {
    std::mutex beam_display_mutex;
    beam::screens::switch_state_t beam_display;  ///< Requested, opening and captured screen (capture names).
    std::vector<std::weak_ptr<beam::screens::capture_target_t>> beam_legacy_targets;

    std::string beam_requested() {
      std::lock_guard lock {beam_display_mutex};
      return beam_display.requested;
    }

    void beam_set_active(const std::string &name) {
      std::lock_guard lock {beam_display_mutex};
      beam_display.finish(name);
    }

    /**
     * @brief Record that the capture opened @p name after a switch.
     * @details All switch producers and consumption hold beam_display_mutex. Checking
     *          the event and raising a follow-up under the same lock preserves a newer hotkey.
     */
    void beam_switch_finished(const std::string &name, const std::vector<std::string> &display_names) {
      std::lock_guard lock {beam_display_mutex};
      beam_display.finish(name);
      auto event = mail::man->event<int>(mail::switch_display);
      if (beam_display.followup(display_names, event->peek())) {
        event->raise(-1);
      }
    }

    /** @brief When the switch being handled was requested over HTTP (nullopt for hotkeys). */
    std::optional<std::chrono::steady_clock::time_point> beam_switch_request_time() {
      std::lock_guard lock {beam_display_mutex};
      return beam_display.take_request_time();
    }

    /**
     * @brief Resolve a value of the switch_display event to a display index.
     * @details Non-negative values are indices (Ctrl+Alt+Shift+F-keys in Moonlight);
     *          a negative one means "the screen the Beam client asked for".
     */
    int beam_switch_index(const std::vector<std::string> &display_names, int current) {
      std::lock_guard lock {beam_display_mutex};
      int index = std::clamp(current, 0, (int) display_names.size() - 1);
      auto event = mail::man->event<int>(mail::switch_display);
      if (!event->peek()) return index;
      const auto pending = event->pop();
      if (!pending) return index;
      const int value = *pending;
      if (value >= 0) {
        index = std::clamp(value, 0, (int) display_names.size() - 1);
      } else if (const auto found = std::find(display_names.begin(), display_names.end(), beam_display.requested);
                 found != display_names.end()) {
        index = (int) (found - display_names.begin());
      } else {
        BOOST_LOG(warning) << "Beam: requested display ["sv << beam_display.requested << "] is not available"sv;
      }
      beam_display.begin(display_names[index], value >= 0);
      return index;
    }
  }  // namespace

  void beam_request_display(const std::string &capture_name) {
    std::lock_guard lock {beam_display_mutex};
    auto event = mail::man->event<int>(mail::switch_display);
    if (beam_independent_displays_supported() && !proc::proc.virtual_display && !capture_name.empty()) {
      // Old clients still switch together, but reuse the same per-monitor source
      // as independent windows. Windows permits only one duplication per output.
      beam_display.request(capture_name);
      beam_display.begin(capture_name, false);
      std::erase_if(beam_legacy_targets, [&](const auto &weak) {
        const auto target = weak.lock();
        if (target) target->request(capture_name);
        return !target;
      });
      event->pop(0ms);
      return;
    }
    if (beam_display.request(capture_name)) {
      event->raise(-1);
    } else {
      // A newer choice of the current/opening screen cancels a queued older
      // choice. Do not restart capture just to reopen the screen already selected.
      // Nonblocking consumption preserves a stopped event during shutdown.
      event->pop(0ms);
    }
  }

  void beam_request_display_index(int index) {
    if (beam_independent_displays_supported() && !proc::proc.virtual_display) {
      const auto names = platf::display_names(chosen_encoder->platform_formats->dev_type);
      if (!names.empty()) beam_request_display(names[std::clamp(index, 0, (int) names.size() - 1)]);
      return;
    }
    std::lock_guard lock {beam_display_mutex};
    beam_display.request_hotkey();
    mail::man->event<int>(mail::switch_display)->raise(index);
  }

  std::string beam_current_display() {
    std::lock_guard lock {beam_display_mutex};
    return beam_display.active;
  }

  void refresh_displays(platf::mem_type_e dev_type, std::vector<std::string> &display_names, int &current_display_index, const std::string &preferred_display_name) {
    // It is possible that the output name may be empty even if it wasn't before (device disconnected) or vice-versa
    const auto output_name { display_device::map_output_name(config::video.output_name) };
    std::string current_display_name = preferred_display_name;

    // If we have a current display index, let's start with that
    if (current_display_name.empty() && current_display_index >= 0 && current_display_index < display_names.size()) {
      current_display_name = display_names.at(current_display_index);
    }

    // Refresh the display names
    auto old_display_names = std::move(display_names);
    display_names = platf::display_names(dev_type);

    // If we now have no displays, let's put the old display array back and fail
    if (display_names.empty() && !old_display_names.empty()) {
      BOOST_LOG(error) << "No displays were found after reenumeration!"sv;
      display_names = std::move(old_display_names);
      return;
    } else if (display_names.empty()) {
      display_names.emplace_back(output_name);
    }

    // We now have a new display name list, so reset the index back to 0
    current_display_index = 0;

    if (current_display_name.empty()) {
      current_display_name = display_device::map_output_name(config::video.output_name);
    }

    // If we had a name previously, let's try to find it in the new list
    if (!current_display_name.empty()) {
      for (int x = 0; x < display_names.size(); ++x) {
        if (display_names[x] == current_display_name) {
          current_display_index = x;
          return;
        }
      }

      // The old display was removed, so we'll start back at the first display again
      BOOST_LOG(warning) << "Previous active display ["sv << current_display_name << "] is no longer present"sv;
    } else {
      for (int x = 0; x < display_names.size(); ++x) {
        if (display_names[x] == output_name) {
          current_display_index = x;
          return;
        }
      }
    }
  }

  void refresh_displays(platf::mem_type_e dev_type, std::vector<std::string> &display_names, int &current_display_index) {
    static std::string empty_str = "";
    refresh_displays(dev_type, display_names, current_display_index, empty_str);
  }

  class capture_worker_t {
    capture_thread_async_ctx_t &context;
    const std::string &fixed_display;
    const encoder_t &encoder;
#ifndef BEAM_RUST_HOST
    const std::shared_ptr<safe::queue_t<capture_ctx_t>> &capture_ctx_queue;
    std::vector<capture_ctx_t> capture_ctxs;
#endif
    const decltype(mail::man->event<int>(mail::switch_display)) switch_display_event;
    const bool independent;

    std::string capture_name;
    std::optional<config_t> display_config;
    std::vector<std::string> display_names;
    int display_p = -1;
    std::shared_ptr<platf::display_t> disp;
    std::optional<beam::screens::switch_timing_t> timing;
#ifdef BEAM_RUST_HOST
    beam::capture_pool::images<platf::display_t, platf::img_t> imgs;
#else
    std::list<std::shared_ptr<platf::img_t>> imgs {12};
    std::vector<std::optional<std::chrono::steady_clock::time_point>> imgs_used_timestamps;
#endif
    bool started = false;

#ifndef BEAM_RUST_HOST
    void trim_imgs() {
      size_t allocated_count = 0, used_count = 0;
      for (const auto &img : imgs) {
        if (img) {
          ++allocated_count;
          if (img.use_count() > 1) ++used_count;
        }
      }
      const auto now = std::chrono::steady_clock::now();
      if (imgs_used_timestamps.size() <= used_count) imgs_used_timestamps.resize(used_count + 1);
      imgs_used_timestamps[used_count] = now;
      size_t trim_target = used_count;
      for (size_t i = used_count; i < imgs_used_timestamps.size(); ++i) {
        if (imgs_used_timestamps[i] && now - *imgs_used_timestamps[i] < 3s) trim_target = i;
      }
      if (allocated_count <= trim_target) return;
      auto to_trim = allocated_count - trim_target;
      for (auto it = imgs.rbegin(); it != imgs.rend(); ++it) {
        if (*it && it->use_count() == 1) {
          it->reset();
          if (--to_trim == 0) break;
        }
      }
      imgs_used_timestamps.resize(trim_target + 1);
    }
#endif

    bool pull_frame(std::shared_ptr<platf::img_t> &out) {
      out.reset();
      while (running()) {
#ifdef BEAM_RUST_HOST
        out = imgs.acquire(*disp);
#else
        auto slot = std::find_if(imgs.begin(), imgs.end(), [](const auto &img) {
          return img && img.use_count() == 1;
        });
        if (slot == imgs.end()) {
          slot = std::find(imgs.begin(), imgs.end(), nullptr);
          if (slot != imgs.end()) *slot = disp->alloc_img();
        }
        if (slot != imgs.end() && *slot) {
          out = *slot;
          imgs.splice(imgs.begin(), imgs, slot);
          trim_imgs();
        }
#endif
        if (out) {
          out->frame_timestamp.reset();
          return true;
        }
        std::this_thread::sleep_for(1ms);
      }
      return false;
    }

  public:
    capture_worker_t(capture_thread_async_ctx_t &ctx, const std::string &display):
        context {ctx}, fixed_display {display}, encoder {*ctx.encoder_p},
#ifndef BEAM_RUST_HOST
        capture_ctx_queue {ctx.capture_ctx_queue},
#endif
        switch_display_event {mail::man->event<int>(mail::switch_display)},
        independent {!display.empty()} {}

    bool running() const { return context.running(); }

    bool open_initial() {
#ifdef BEAM_RUST_HOST
      if (!subscriptions::beam_capture_subscribers_initial(context.subscribers.get(), &display_config)) return false;
#else
      auto initial = capture_ctx_queue->pop();
      if (!initial) return false;
      capture_ctxs.emplace_back(std::move(*initial));
      display_config = capture_ctxs.front().config;
#endif
      if (independent) {
        // Never fall back to a different monitor: it might not be allowed by this account.
        capture_name = fixed_display;
        disp = platf::display(encoder.platform_formats->dev_type, capture_name, *display_config);
        if (!disp) return false;
        BOOST_LOG(info) << "Beam: independent capture opened [" << capture_name << ']';
      } else {
        capture_name = proc::capture_display_name();
        if (auto requested = beam_requested(); !requested.empty() && !proc::proc.virtual_display) {
          capture_name = std::move(requested);
        }
        if (!capture_name.empty()) {
          disp = platf::display(encoder.platform_formats->dev_type, capture_name, *display_config);
        }
        if (!disp) {
          refresh_displays(encoder.platform_formats->dev_type, display_names, display_p);
          disp = platf::display(encoder.platform_formats->dev_type, display_names[display_p], *display_config);
          if (!disp) return false;
          capture_name = display_names[display_p];
        }
        proc::set_capture_display_name(capture_name);
        beam_switch_finished(capture_name, display_names);
      }

      started = true;
      platf::adjust_thread_priority(platf::thread_priority_e::critical);
#ifdef BEAM_RUST_HOST
      BOOST_LOG(debug) << "Beam Rust capture worker active"sv;
#endif
      return true;
    }

    void publish(capture_phase phase) {
      if (phase == capture_phase::ready) {
        context.publish_display(disp, phase);
        return;
      }
      context.publish_display({}, phase);
      if (phase == capture_phase::stopped) {
        if (started && !independent) beam_set_active({});
        context.request_stop();
#ifndef BEAM_RUST_HOST
        for (auto &capture_ctx : capture_ctxs) capture_ctx.images->stop();
        for (auto &capture_ctx : capture_ctx_queue->unsafe()) capture_ctx.images->stop();
#endif
      }
    }

    bool capture_until_reopen() {
      bool requested_switch = false;
      const auto push = [&](std::shared_ptr<platf::img_t> &&img, bool frame_captured) {
        if (frame_captured && timing) {
          BOOST_LOG(info) << timing->summary(capture_name, std::chrono::steady_clock::now());
          timing.reset();
        }

#ifdef BEAM_RUST_HOST
        const auto capture_frame_rate = subscriptions::beam_capture_subscribers_frame(
          context.subscribers.get(), frame_captured ? &img : nullptr);
        if (!running()) return false;
#else
        for (auto it = capture_ctxs.begin(); it != capture_ctxs.end();) {
          if (!it->images->running()) {
            it = capture_ctxs.erase(it);
          } else {
            if (frame_captured) it->images->raise(img);
            ++it;
          }
        }
        if (!running()) return false;
        while (auto next = capture_ctx_queue->pop(0ms)) {
          capture_ctxs.emplace_back(std::move(*next));
        }

        // All subscribers share capture cadence, but encode at their own rates.
        int capture_frame_rate = 0;
        for (const auto &capture_ctx : capture_ctxs) {
          if (capture_ctx.images->running()) {
            capture_frame_rate = std::max(capture_frame_rate, capture_ctx.config.framerate);
          }
        }
#endif
        if (capture_frame_rate > 0) disp->set_capture_frame_rate(capture_frame_rate);

        requested_switch = !independent && switch_display_event->peek();
        return !requested_switch;
      };
      const auto pull = [this](std::shared_ptr<platf::img_t> &out) { return pull_frame(out); };
      const auto status = disp->capture(push, pull, &display_cursor);
      if (requested_switch && status != platf::capture_e::error) {
        const auto noticed = std::chrono::steady_clock::now();
        timing = beam::screens::switch_timing_t {
          std::min(beam_switch_request_time().value_or(noticed), noticed), noticed
        };
        return true;
      }
      switch (status) {
        case platf::capture_e::reinit: return true;
        case platf::capture_e::error:
        case platf::capture_e::ok:
        case platf::capture_e::timeout:
        case platf::capture_e::interrupted: return false;
        default:
          BOOST_LOG(error) << "Unrecognized capture status ["sv << int(status) << ']';
          return false;
      }
    }

    void clear_frames() {
#ifdef BEAM_RUST_HOST
      imgs.clear();
#else
      for (auto &img : imgs) img.reset();
#endif
    }

    bool drain_leases() {
      if (disp.use_count() != 1) {
#ifdef BEAM_RUST_HOST
        subscriptions::beam_capture_subscribers_discard(context.subscribers.get());
#else
        for (auto it = capture_ctxs.begin(); it != capture_ctxs.end();) {
          if (!it->images->running()) {
            it = capture_ctxs.erase(it);
          } else {
            // The encoders may consume the pending image simultaneously.
            // Never wait for another image from the display we are closing.
            it->images->pop(0ms);
            ++it;
          }
        }
#endif
      }
      return disp.use_count() == 1;
    }

    bool select_source() {
      if (disp && timing) timing->released = std::chrono::steady_clock::now();
      disp.reset();
      if (independent) {
        const auto names = platf::display_names(encoder.platform_formats->dev_type);
        if (std::find(names.begin(), names.end(), fixed_display) == names.end()) {
          BOOST_LOG(warning) << "Beam: independent monitor disconnected [" << fixed_display << ']';
          return false;
        }
        capture_name = fixed_display;
      } else {
        refresh_displays(encoder.platform_formats->dev_type, display_names, display_p, proc::capture_display_name());
        if (switch_display_event->peek()) display_p = beam_switch_index(display_names, display_p);
        capture_name = display_names[display_p];
      }
      if (timing) timing->enumerated = std::chrono::steady_clock::now();
#ifdef BEAM_RUST_HOST
      return subscriptions::beam_capture_subscribers_update_config(context.subscribers.get(), &display_config);
#else
      if (!capture_ctxs.empty()) display_config = capture_ctxs.front().config;
      return true;
#endif
    }

    bool open_source() {
      disp.reset();
      disp = platf::display(encoder.platform_formats->dev_type, capture_name, *display_config);
      if (!disp) return false;
      if (timing) timing->opened = std::chrono::steady_clock::now();
      if (!independent) {
        proc::set_capture_display_name(capture_name);
        beam_switch_finished(capture_name, display_names);
      }
      BOOST_LOG(info) << "Beam: capture reopened [" << capture_name << ']';
      return true;
    }
  };

  void captureThread(capture_thread_async_ctx_t &context, const std::string &fixed_display = {}) {
    capture_worker_t worker {context, fixed_display};
#ifdef BEAM_RUST_HOST
    static const auto get = [](void *ctx) noexcept -> capture_worker_t & {
      return *static_cast<capture_worker_t *>(ctx);
    };
    static constexpr beam::capture_worker::Callbacks callbacks {
      .running = [](void *ctx) noexcept { return get(ctx).running(); },
      .open_initial = [](void *ctx) noexcept {
        try { return get(ctx).open_initial(); } catch (...) { return false; }
      },
      .publish = [](void *ctx, std::uint8_t phase) noexcept {
        get(ctx).publish(static_cast<capture_phase>(phase));
      },
      .capture_until_reopen = [](void *ctx) noexcept {
        try { return get(ctx).capture_until_reopen(); } catch (...) { return false; }
      },
      .clear_frames = [](void *ctx) noexcept { get(ctx).clear_frames(); },
      .drain_leases = [](void *ctx) noexcept { return get(ctx).drain_leases(); },
      .select_source = [](void *ctx) noexcept {
        try { return get(ctx).select_source(); } catch (...) { return false; }
      },
      .open_source = [](void *ctx) noexcept {
        try { return get(ctx).open_source(); } catch (...) { return false; }
      },
    };
    const auto result = static_cast<beam::capture_worker::Exit>(
      beam::capture_worker::beam_capture_worker_run(&worker, &callbacks));
    if (result == beam::capture_worker::Exit::lease_timeout) {
      BOOST_LOG(warning) << "Beam: timed out waiting for previous capture frames; stopping source"sv;
    } else if (result == beam::capture_worker::Exit::open_timeout) {
      BOOST_LOG(warning) << "Beam: timed out reopening capture; stopping source"sv;
    }
#else
    auto stop = util::fail_guard([&] { worker.publish(capture_phase::stopped); });
    if (!worker.open_initial()) return;
    while (worker.running()) {
      worker.publish(capture_phase::ready);
      if (!worker.capture_until_reopen() || !worker.running()) return;
      worker.publish(capture_phase::reopening);
      worker.clear_frames();
      while (worker.running() && !worker.drain_leases()) std::this_thread::sleep_for(20ms);
      bool opened = false;
      while (worker.running() && !opened) {
        if (!worker.select_source()) return;
        for (int attempt = 0; attempt < 2; ++attempt) {
          opened = worker.open_source();
          if (opened) break;
          std::this_thread::sleep_for(200ms);
        }
      }
    }
#endif
  }

  static void publish_packet(safe::queue_t<packet_t> &packets, packet_t packet) {
    packets.raise(std::move(packet));
  }

#ifdef BEAM_RUST_HOST
  static void publish_packet(beam::media_queue &packets, packet_t packet) {
    auto *owner = packet->channel_data;
    packets.push(owner, packet.release());
  }
#endif

  template<class Queue>
  int encode_avcodec(int64_t frame_nr, avcodec_encode_session_t &session, Queue &packets, void *channel_data, std::optional<std::chrono::steady_clock::time_point> frame_timestamp) {
    auto &frame = session.device->frame;
    frame->pts = frame_nr;

    const auto report_send_error = [](int status) {
      char err_str[AV_ERROR_MAX_STRING_SIZE] {0};
      BOOST_LOG(error) << "Could not send a frame for encoding: "sv << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, status);
    };

    auto publish_encoded = [&](std::unique_ptr<packet_raw_avcodec> packet) {
      auto av_packet = packet->av_packet;
      if (av_packet->flags & AV_PKT_FLAG_KEY) {
        BOOST_LOG(debug) << "Frame "sv << frame_nr << ": IDR Keyframe (AV_FRAME_FLAG_KEY)"sv;
      }

      if ((frame->flags & AV_FRAME_FLAG_KEY) && !(av_packet->flags & AV_PKT_FLAG_KEY)) {
        BOOST_LOG(error) << "Encoder did not produce IDR frame when requested!"sv;
      }

      if (session.inject) {
        auto *ctx = session.context();
        auto replacements = std::make_shared<std::vector<packet_raw_t::replace_t>>();
        replacements->reserve(session.inject == 1 ? 1 : 2);
        const auto add_replacement = [&](cbs::nal_t nal) {
          if (nal.old.size() != 0 && nal._new.size() != 0) {
            replacements->emplace_back(std::move(nal.old), std::move(nal._new));
          }
        };
        if (session.inject == 1) {
          add_replacement(cbs::make_sps_h264(ctx, av_packet).sps);
        } else {
          auto hevc = cbs::make_sps_hevc(ctx, av_packet);
          add_replacement(std::move(hevc.vps));
          add_replacement(std::move(hevc.sps));
        }
        session.replacements = std::move(replacements);
        session.inject = 0;
      }

      if (av_packet->pts == frame_nr) {
        packet->frame_timestamp = frame_timestamp;
      }

      if (packet->is_idr()) packet->replacements = session.replacements;
      packet->channel_data = channel_data;
      session.observe_network_packet(av_packet->size);
      publish_packet(packets, std::move(packet));
    };

#ifdef BEAM_RUST_HOST
    const auto result = beam::avcodec::beam_avcodec_encoder_encode(session.encoder.get(), frame,
      &publish_encoded, [](void *sink, void *raw) noexcept -> std::int32_t {
        auto av_packet = static_cast<AVPacket *>(raw);
        auto packet = std::unique_ptr<packet_raw_avcodec> {new (std::nothrow) packet_raw_avcodec(av_packet)};
        if (!packet) {
          av_packet_free(&av_packet);
          return AVERROR(ENOMEM);
        }
        try {
          (*static_cast<decltype(publish_encoded) *>(sink))(std::move(packet));
        } catch (...) {
          return AVERROR_EXTERNAL;
        }
        return 0;
      });
    if (result.send_error < 0) {
      report_send_error(result.send_error);
      return -1;
    }
    return result.output_error;
#else
    auto *ctx = session.context();
    auto ret = avcodec_send_frame(ctx, frame);
    if (ret < 0) {
      report_send_error(ret);
      return -1;
    }
    while (true) {
      auto packet = std::make_unique<packet_raw_avcodec>();
      if (!packet->av_packet) {
        return AVERROR(ENOMEM);
      }
      ret = avcodec_receive_packet(ctx, packet->av_packet);
      if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
        return 0;
      }
      if (ret < 0) {
        return ret;
      }
      publish_encoded(std::move(packet));
    }
#endif
  }

  template<class Queue>
  int encode_nvenc(int64_t frame_nr, nvenc_encode_session_t &session, Queue &packets, void *channel_data, std::optional<std::chrono::steady_clock::time_point> frame_timestamp) {
    auto encoded_frame = session.encode_frame(frame_nr);
    if (encoded_frame.data.empty()) {
      BOOST_LOG(error) << "NvENC returned empty packet";
      return -1;
    }

    if (frame_nr != encoded_frame.frame_index) {
      BOOST_LOG(error) << "NvENC frame index mismatch " << frame_nr << " " << encoded_frame.frame_index;
    }

    auto packet = std::make_unique<packet_raw_generic>(std::move(encoded_frame.data), encoded_frame.frame_index, encoded_frame.idr);
    packet->channel_data = channel_data;
    packet->after_ref_frame_invalidation = encoded_frame.after_ref_frame_invalidation;
    packet->frame_timestamp = frame_timestamp;
    session.observe_network_packet(packet->data_size());
    publish_packet(packets, std::move(packet));

    return 0;
  }

  template<class Queue>
  int encode(int64_t frame_nr, encode_session_t &session, Queue &packets, void *channel_data, std::optional<std::chrono::steady_clock::time_point> frame_timestamp) {
    session.apply_network_rate();
    if (auto avcodec_session = dynamic_cast<avcodec_encode_session_t *>(&session)) {
      return encode_avcodec(frame_nr, *avcodec_session, packets, channel_data, frame_timestamp);
    } else if (auto nvenc_session = dynamic_cast<nvenc_encode_session_t *>(&session)) {
      return encode_nvenc(frame_nr, *nvenc_session, packets, channel_data, frame_timestamp);
    }

    return -1;
  }

  std::unique_ptr<avcodec_encode_session_t> make_avcodec_encode_session(
    platf::display_t *disp,
    const encoder_t &encoder,
    const config_t &config,
    int width,
    int height,
    std::unique_ptr<platf::avcodec_encode_device_t> encode_device
  ) {
    auto platform_formats = dynamic_cast<const encoder_platform_formats_avcodec *>(encoder.platform_formats.get());
    if (!platform_formats) {
      return nullptr;
    }

    bool hardware = platform_formats->avcodec_base_dev_type != AV_HWDEVICE_TYPE_NONE;

    auto &video_format = encoder.codec_from_config(config);
    if (!video_format[encoder_t::PASSED] || !disp->is_codec_supported(video_format.name, config)) {
      BOOST_LOG(error) << encoder.name << ": "sv << video_format.name << " mode not supported"sv;
      return nullptr;
    }

    if (config.dynamicRange && !video_format[encoder_t::DYNAMIC_RANGE]) {
      BOOST_LOG(error) << video_format.name << ": dynamic range not supported"sv;
      return nullptr;
    }

    if (config.chromaSamplingType == 1 && !video_format[encoder_t::YUV444]) {
      BOOST_LOG(error) << video_format.name << ": YUV 4:4:4 not supported"sv;
      return nullptr;
    }

    auto codec = avcodec_find_encoder_by_name(video_format.name.c_str());
    if (!codec) {
      BOOST_LOG(error) << "Couldn't open ["sv << video_format.name << ']';

      return nullptr;
    }

    auto colorspace = encode_device->colorspace;
    auto sw_fmt = (colorspace.bit_depth == 8 && config.chromaSamplingType == 0)  ? platform_formats->avcodec_pix_fmt_8bit :
                  (colorspace.bit_depth == 8 && config.chromaSamplingType == 1)  ? platform_formats->avcodec_pix_fmt_yuv444_8bit :
                  (colorspace.bit_depth == 10 && config.chromaSamplingType == 0) ? platform_formats->avcodec_pix_fmt_10bit :
                  (colorspace.bit_depth == 10 && config.chromaSamplingType == 1) ? platform_formats->avcodec_pix_fmt_yuv444_10bit :
                                                                                   AV_PIX_FMT_NONE;

    auto configure_context = [&](AVCodecContext *ctx, AVDictionary *&options, bool fallback) -> bool {
      ctx->width = config.width;
      ctx->height = config.height;
      ctx->time_base = AVRational {1, config.framerate};
      ctx->framerate = AVRational {config.framerate, 1};

      switch (config.videoFormat) {
        case 0:
          // 10-bit h264 encoding is not supported by our streaming protocol
          assert(!config.dynamicRange);
          ctx->profile = (config.chromaSamplingType == 1) ? AV_PROFILE_H264_HIGH_444_PREDICTIVE : AV_PROFILE_H264_HIGH;
          break;

        case 1:
          if (config.chromaSamplingType == 1) {
            // HEVC uses the same RExt profile for both 8 and 10 bit YUV 4:4:4 encoding
            ctx->profile = AV_PROFILE_HEVC_REXT;
          } else {
            ctx->profile = config.dynamicRange ? AV_PROFILE_HEVC_MAIN_10 : AV_PROFILE_HEVC_MAIN;
          }
          break;

        case 2:
          // AV1 supports both 8 and 10 bit encoding with the same Main profile
          // but YUV 4:4:4 sampling requires High profile
          ctx->profile = (config.chromaSamplingType == 1) ? AV_PROFILE_AV1_HIGH : AV_PROFILE_AV1_MAIN;
          break;
      }

      // B-frames delay decoder output, so never use them
      ctx->max_b_frames = 0;

      // Use an infinite GOP length since I-frames are generated on demand
      ctx->gop_size = encoder.flags & LIMITED_GOP_SIZE ?
                        std::numeric_limits<std::int16_t>::max() :
                        std::numeric_limits<int>::max();

      ctx->keyint_min = std::numeric_limits<int>::max();

      // Some client decoders have limits on the number of reference frames
      if (config.numRefFrames) {
        if (video_format[encoder_t::REF_FRAMES_RESTRICT]) {
          ctx->refs = config.numRefFrames;
        } else {
          BOOST_LOG(warning) << "Client requested reference frame limit, but encoder doesn't support it!"sv;
        }
      }

      // We forcefully reset the flags to avoid clash on reuse of AVCodecContext
      ctx->flags = 0;
      ctx->flags |= AV_CODEC_FLAG_CLOSED_GOP | AV_CODEC_FLAG_LOW_DELAY;

      ctx->flags2 |= AV_CODEC_FLAG2_FAST;

      auto avcodec_colorspace = avcodec_colorspace_from_sunshine_colorspace(colorspace);

      ctx->color_range = avcodec_colorspace.range;
      ctx->color_primaries = avcodec_colorspace.primaries;
      ctx->color_trc = avcodec_colorspace.transfer_function;
      ctx->colorspace = avcodec_colorspace.matrix;

      // Used by cbs::make_sps_hevc
      ctx->sw_pix_fmt = sw_fmt;

      if (hardware) {
        avcodec_buffer_t encoding_stream_context;

        ctx->pix_fmt = platform_formats->avcodec_dev_pix_fmt;

        // Create the base hwdevice context
        auto buf_or_error = platform_formats->init_avcodec_hardware_input_buffer(encode_device.get());
        if (buf_or_error.has_right()) {
          return false;
        }
        encoding_stream_context = std::move(buf_or_error.left());

        // If this encoder requires derivation from the base, derive the desired type
        if (platform_formats->avcodec_derived_dev_type != AV_HWDEVICE_TYPE_NONE) {
          avcodec_buffer_t derived_context;

          // Allow the hwdevice to prepare for this type of context to be derived
          if (encode_device->prepare_to_derive_context(platform_formats->avcodec_derived_dev_type)) {
            return false;
          }

          auto err = av_hwdevice_ctx_create_derived(&derived_context, platform_formats->avcodec_derived_dev_type, encoding_stream_context.get(), 0);
          if (err) {
            char err_str[AV_ERROR_MAX_STRING_SIZE] {0};
            BOOST_LOG(error) << "Failed to derive device context: "sv << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, err);

            return false;
          }

          encoding_stream_context = std::move(derived_context);
        }

        // Initialize avcodec hardware frames
        {
          avcodec_buffer_t frame_ref {av_hwframe_ctx_alloc(encoding_stream_context.get())};
          if (!frame_ref) {
            return false;
          }

          auto frame_ctx = (AVHWFramesContext *) frame_ref->data;
          frame_ctx->format = ctx->pix_fmt;
          frame_ctx->sw_format = sw_fmt;
          frame_ctx->height = ctx->height;
          frame_ctx->width = ctx->width;
          frame_ctx->initial_pool_size = 0;

          // Allow the hwdevice to modify hwframe context parameters
          encode_device->init_hwframes(frame_ctx);

          if (auto err = av_hwframe_ctx_init(frame_ref.get()); err < 0) {
            return false;
          }

          ctx->hw_frames_ctx = av_buffer_ref(frame_ref.get());
          if (!ctx->hw_frames_ctx) {
            return false;
          }
        }

        ctx->slices = config.slicesPerFrame;
      } else /* software */ {
        ctx->pix_fmt = sw_fmt;

        // Clients will request for the fewest slices per frame to get the
        // most efficient encode, but we may want to provide more slices than
        // requested to ensure we have enough parallelism for good performance.
        ctx->slices = std::max(config.slicesPerFrame, config::video.min_threads);
      }

      if (encoder.flags & SINGLE_SLICE_ONLY) {
        ctx->slices = 1;
      }

      ctx->thread_type = FF_THREAD_SLICE;
      ctx->thread_count = ctx->slices;

      auto handle_option = [&options, &config](const encoder_t::option_t &option) {
        std::visit(
          util::overloaded {
            [&](int v) {
              av_dict_set_int(&options, option.name.c_str(), v, 0);
            },
            [&](int *v) {
              av_dict_set_int(&options, option.name.c_str(), *v, 0);
            },
            [&](std::optional<int> *v) {
              if (*v) {
                av_dict_set_int(&options, option.name.c_str(), **v, 0);
              }
            },
            [&](const std::function<int()> &v) {
              av_dict_set_int(&options, option.name.c_str(), v(), 0);
            },
            [&](const std::string &v) {
              av_dict_set(&options, option.name.c_str(), v.c_str(), 0);
            },
            [&](std::string *v) {
              if (!v->empty()) {
                av_dict_set(&options, option.name.c_str(), v->c_str(), 0);
              }
            },
            [&](const std::function<const std::string(const config_t &cfg)> &v) {
              av_dict_set(&options, option.name.c_str(), v(config).c_str(), 0);
            }
          },
          option.value
        );
      };

      // Apply common options, then format-specific overrides
      for (auto &option : video_format.common_options) {
        handle_option(option);
      }
      for (auto &option : (config.dynamicRange ? video_format.hdr_options : video_format.sdr_options)) {
        handle_option(option);
      }
      if (config.chromaSamplingType == 1) {
        for (auto &option : (config.dynamicRange ? video_format.hdr444_options : video_format.sdr444_options)) {
          handle_option(option);
        }
      }
      if (fallback) {
        for (auto &option : video_format.fallback_options) {
          handle_option(option);
        }
      }

      auto bitrate = config.bitrate * 1000;
      ctx->rc_max_rate = bitrate;
      ctx->bit_rate = bitrate;

      if (encoder.flags & CBR_WITH_VBR) {
        // Ensure rc_max_bitrate != bit_rate to force VBR mode
        ctx->bit_rate--;
      } else {
        ctx->rc_min_rate = bitrate;
      }

      if (encoder.flags & RELAXED_COMPLIANCE) {
        ctx->strict_std_compliance = FF_COMPLIANCE_UNOFFICIAL;
      }

      if (!(encoder.flags & NO_RC_BUF_LIMIT)) {
        if (!hardware && (ctx->slices > 1 || config.videoFormat == 1)) {
          // Use a larger rc_buffer_size for software encoding when slices are enabled,
          // because libx264 can severely degrade quality if the buffer is too small.
          // libx265 encounters this issue more frequently, so always scale the
          // buffer by 1.5x for software HEVC encoding.
          ctx->rc_buffer_size = bitrate / ((config.framerate * 10) / 15);
        } else {
          ctx->rc_buffer_size = bitrate / config.framerate;

#ifndef __APPLE__
          if (encoder.name == "nvenc" && config::video.nv_legacy.vbv_percentage_increase > 0) {
            ctx->rc_buffer_size += ctx->rc_buffer_size * config::video.nv_legacy.vbv_percentage_increase / 100;
          }
#endif
        }
      }

      // Allow the encoding device a final opportunity to set/unset or override any options
      encode_device->init_codec_options(ctx, &options);
      return true;
    };

    const auto report_open_error = [&](int status, bool retry) {
      char err_str[AV_ERROR_MAX_STRING_SIZE] {0};
      const auto message = av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, status);
      if (retry) {
        BOOST_LOG(info) << "Retrying with fallback configuration options for ["sv
                        << video_format.name << "] after error: "sv << message;
      } else {
        BOOST_LOG(error) << "Could not open codec ["sv << video_format.name << "]: "sv << message;
      }
    };

    // On setup failure, free the codec before the video device it depends on.
    std::unique_ptr<platf::avcodec_encode_device_t> encode_device_final;
    const bool allow_fallback = !video_format.fallback_options.empty();
#ifdef BEAM_RUST_HOST
    struct Setup {
      decltype(configure_context) &configure;
      const decltype(report_open_error) &report;
      std::exception_ptr error;
    } setup {configure_context, report_open_error, {}};
    avcodec_owner_t owner {
      beam::avcodec::beam_avcodec_encoder_create(&avcodec_calls, codec, &setup,
        [](void *user, void *ctx, void **raw_options, bool fallback) noexcept {
          auto &setup = *static_cast<Setup *>(user);
          AVDictionary *options = nullptr;
          bool ready = false;
          try {
            ready = setup.configure(static_cast<AVCodecContext *>(ctx), options, fallback);
          } catch (...) {
            setup.error = std::current_exception();
          }
          *raw_options = options;
          return ready;
        },
        [](void *user, std::int32_t status, bool retry) noexcept {
          static_cast<Setup *>(user)->report(status, retry);
        },
        allow_fallback),
      beam::avcodec::beam_avcodec_encoder_free
    };
    if (setup.error) std::rethrow_exception(setup.error);
    if (!owner) {
      return nullptr;
    }
    auto *ctx = static_cast<AVCodecContext *>(beam::avcodec::beam_avcodec_encoder_context(owner.get()));
#else
    avcodec_owner_t owner;
    for (bool fallback : {false, true}) {
      owner.reset();
      owner.reset(avcodec_alloc_context3(codec));
      if (!owner) {
        report_open_error(AVERROR(ENOMEM), false);
        return nullptr;
      }
      AVDictionary *options = nullptr;
      auto release_options = util::fail_guard([&] { av_dict_free(&options); });
      if (!configure_context(owner.get(), options, fallback)) {
        return nullptr;
      }
      const auto status = avcodec_open2(owner.get(), codec, &options);
      if (status == 0) break;
      const bool retry = allow_fallback && !fallback;
      report_open_error(status, retry);
      if (!retry) {
        return nullptr;
      }
    }
    auto *ctx = owner.get();
#endif

    avcodec_frame_t frame {av_frame_alloc()};
    if (!frame) {
      return nullptr;
    }
    frame->format = ctx->pix_fmt;
    frame->width = ctx->width;
    frame->height = ctx->height;
    frame->color_range = ctx->color_range;
    frame->color_primaries = ctx->color_primaries;
    frame->color_trc = ctx->color_trc;
    frame->colorspace = ctx->colorspace;
    frame->chroma_location = ctx->chroma_sample_location;

    // Attach HDR metadata to the AVFrame
    if (colorspace_is_hdr(colorspace)) {
      SS_HDR_METADATA hdr_metadata;
      if (disp->get_hdr_metadata(hdr_metadata)) {
        auto mdm = av_mastering_display_metadata_create_side_data(frame.get());

        mdm->display_primaries[0][0] = av_make_q(hdr_metadata.displayPrimaries[0].x, 50000);
        mdm->display_primaries[0][1] = av_make_q(hdr_metadata.displayPrimaries[0].y, 50000);
        mdm->display_primaries[1][0] = av_make_q(hdr_metadata.displayPrimaries[1].x, 50000);
        mdm->display_primaries[1][1] = av_make_q(hdr_metadata.displayPrimaries[1].y, 50000);
        mdm->display_primaries[2][0] = av_make_q(hdr_metadata.displayPrimaries[2].x, 50000);
        mdm->display_primaries[2][1] = av_make_q(hdr_metadata.displayPrimaries[2].y, 50000);

        mdm->white_point[0] = av_make_q(hdr_metadata.whitePoint.x, 50000);
        mdm->white_point[1] = av_make_q(hdr_metadata.whitePoint.y, 50000);

        mdm->min_luminance = av_make_q(hdr_metadata.minDisplayLuminance, 10000);
        mdm->max_luminance = av_make_q(hdr_metadata.maxDisplayLuminance, 1);

        mdm->has_luminance = hdr_metadata.maxDisplayLuminance != 0 ? 1 : 0;
        mdm->has_primaries = hdr_metadata.displayPrimaries[0].x != 0 ? 1 : 0;

        if (hdr_metadata.maxContentLightLevel != 0 || hdr_metadata.maxFrameAverageLightLevel != 0) {
          auto clm = av_content_light_metadata_create_side_data(frame.get());

          clm->MaxCLL = hdr_metadata.maxContentLightLevel;
          clm->MaxFALL = hdr_metadata.maxFrameAverageLightLevel;
        }
      } else {
        BOOST_LOG(error) << "Couldn't get display hdr metadata when colorspace selection indicates it should have one";
      }
    }

    if (!encode_device->data) {
      auto software_encode_device = std::make_unique<avcodec_software_encode_device_t>();

      if (software_encode_device->init(width, height, frame.get(), sw_fmt, hardware)) {
        return nullptr;
      }
      software_encode_device->colorspace = colorspace;

      encode_device_final = std::move(software_encode_device);
    } else {
      encode_device_final = std::move(encode_device);
    }

    if (encode_device_final->set_frame(frame.release(), ctx->hw_frames_ctx)) {
      return nullptr;
    }

    encode_device_final->apply_colorspace();

    auto session = std::make_unique<avcodec_encode_session_t>(
      std::move(owner),
      std::move(encode_device_final),

      // 0 ==> don't inject, 1 ==> inject for h264, 2 ==> inject for hevc
      config.videoFormat <= 1 ? (1 - (int) video_format[encoder_t::VUI_PARAMETERS]) * (1 + config.videoFormat) : 0
    );

    return session;
  }

  std::unique_ptr<nvenc_encode_session_t> make_nvenc_encode_session(const config_t &client_config, std::unique_ptr<platf::nvenc_encode_device_t> encode_device) {
    if (!encode_device->init_encoder(client_config, encode_device->colorspace)) {
      return nullptr;
    }

    return std::make_unique<nvenc_encode_session_t>(std::move(encode_device));
  }

  std::unique_ptr<encode_session_t> make_encode_session(platf::display_t *disp, const encoder_t &encoder, const config_t &config, int width, int height, std::unique_ptr<platf::encode_device_t> encode_device) {
    std::unique_ptr<encode_session_t> result;
    if (dynamic_cast<platf::avcodec_encode_device_t *>(encode_device.get())) {
      auto avcodec_encode_device = boost::dynamic_pointer_cast<platf::avcodec_encode_device_t>(std::move(encode_device));
      result = make_avcodec_encode_session(disp, encoder, config, width, height, std::move(avcodec_encode_device));
    } else if (dynamic_cast<platf::nvenc_encode_device_t *>(encode_device.get())) {
      auto nvenc_encode_device = boost::dynamic_pointer_cast<platf::nvenc_encode_device_t>(std::move(encode_device));
      result = make_nvenc_encode_session(config, std::move(nvenc_encode_device));
    }
    if (result) result->bind_network(config.beam_network, config.bitrate);
    return result;
  }

#ifdef BEAM_RUST_HOST
  struct native_encode_loop {
    encode_session_t &session;
    platf::display_t &display;
    const config_t &config;
    const beam::screens::capture_lifecycle &lifecycle;
    const capture_images_t &images;
    encoded_video_queue_t &packets;
    void *channel;
    decltype(std::declval<safe::mail_t>()->event<bool>(mail::shutdown)) shutdown;
    decltype(std::declval<safe::mail_t>()->event<bool>(mail::idr)) idr;
    decltype(std::declval<safe::mail_t>()->event<std::pair<int64_t, int64_t>>(mail::invalidate_ref_frames)) invalidate;
    std::shared_ptr<platf::img_t> current_image;
    bool warned_timestamp = false;

    static std::int64_t time_ns(std::chrono::steady_clock::time_point time) noexcept {
      return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
    }

    static native_encode_loop &get(void *context) noexcept {
      return *static_cast<native_encode_loop *>(context);
    }

    static constexpr beam::encode_loop::Operations operations {
      .now = [](void *) noexcept { return time_ns(std::chrono::steady_clock::now()); },
      .load_dummy = [](void *context) noexcept {
        auto &self = get(context);
        try {
          auto dummy = self.display.alloc_img();
          return dummy && !self.display.dummy_img(dummy.get()) && !self.session.convert(*dummy);
        } catch (...) {
          return false;
        }
      },
      .state = [](void *context, beam::encode_loop::State *out) noexcept {
        auto &self = get(context);
        out->shutdown = self.shutdown->peek();
        out->running = self.images->running();
        out->phase = static_cast<std::uint8_t>(self.lifecycle.phase());
        const auto &network = self.config.beam_network;
        const bool active = network && network->backend.load(std::memory_order_acquire) == 1;
        out->limit_fps = active ? network->frame_limit_fps.load(std::memory_order_relaxed) : 0;
        out->narrow_recovery = active &&
          network->target_kbps.load(std::memory_order_relaxed) > 0 &&
          network->budget_kbps.load(std::memory_order_relaxed) <= 2000;
      },
      .recovery = [](void *context) noexcept -> std::int32_t {
        auto &self = get(context);
        try {
          while (self.invalidate->peek()) {
            if (auto frames = self.invalidate->pop(0ms)) {
              self.session.invalidate_ref_frames(frames->first, frames->second);
            }
          }
          if (self.idr->peek()) {
            self.idr->pop();
            self.session.queue_idr();
          }
          return self.session.prepare_idr() ? 1 : 0;
        } catch (...) {
          return -1;
        }
      },
      .image_ready = [](void *context) noexcept { return get(context).images->peek(); },
      .read_image = [](void *context, std::int64_t delay, std::int64_t *timestamp) noexcept -> std::int32_t {
        auto &self = get(context);
        try {
          self.current_image = self.images->pop(std::chrono::nanoseconds(delay));
          if (!self.current_image) return self.images->running() ? 0 : 2;
          if (!self.current_image->frame_timestamp && !self.warned_timestamp) {
            BOOST_LOG(warning) << "Encoder received image without frame timestamp; substituting steady_clock::now()"sv;
            self.warned_timestamp = true;
          }
          const auto &captured = self.current_image->frame_timestamp;
          *timestamp = time_ns(captured ? *captured : std::chrono::steady_clock::now());
          return 1;
        } catch (...) {
          return -1;
        }
      },
      .finish_image = [](void *context, bool consume) noexcept {
        auto &self = get(context);
        auto image = std::move(self.current_image);
        if (!consume) return true;
        try {
          if (image && !self.session.convert(*image)) return true;
          BOOST_LOG(error) << "Could not convert image"sv;
        } catch (...) {
        }
        return false;
      },
      .encode = [](void *context, std::int32_t frame, std::int64_t timestamp) noexcept {
        auto &self = get(context);
        try {
          std::optional<std::chrono::steady_clock::time_point> time;
          if (timestamp != beam::encode_loop::no_timestamp) {
            time.emplace(std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(timestamp)));
          }
          if (!video::encode(frame, self.session, self.packets, self.channel, time)) return true;
          BOOST_LOG(error) << "Could not encode video packet"sv;
        } catch (...) {
        }
        return false;
      },
      .submitted_idr = [](void *context) noexcept { get(context).session.idr_submitted(); },
      .request_normal = [](void *context) noexcept { get(context).session.request_normal_frame(); },
      .report = [](void *context, const beam::encode_loop::Counters *counters, double elapsed, std::int32_t limit) noexcept {
        try {
          BOOST_LOG(info) << std::format("Beam: video pipeline target {} FPS, captured {:.1f} FPS, encoded {:.1f} FPS, pacing-filtered {} frames",
                                        get(context).config.framerate, counters->captured / elapsed,
                                        counters->encoded / elapsed, counters->timing_filtered);
          if (limit > 0 || counters->network_filtered > 0) {
            BOOST_LOG(info) << std::format("Beam: emergency network cadence {} FPS, omitted {} raw frames", limit, counters->network_filtered);
          }
        } catch (...) {
        }
      },
    };
  };
#endif

  bool encode_run(
    int &frame_nr,  // Store progress of the frame number
    safe::mail_t mail,
    capture_images_t images,
    config_t config,
    std::shared_ptr<platf::display_t> disp,
    std::unique_ptr<platf::encode_device_t> encode_device,
    const beam::screens::capture_lifecycle &lifecycle,
    const encoder_t &encoder,
    void *channel_data,
    encoded_video_queue_t &packets
  ) {
    auto session = make_encode_session(disp.get(), encoder, config, disp->width, disp->height, std::move(encode_device));
    if (!session) {
      return false;
    }

    // As a workaround for NVENC hangs and to generally speed up encoder reinit,
    // we will complete the encoder teardown in a separate thread if supported.
    // This will move expensive processing off the encoder thread to allow us
    // to restart encoding as soon as possible. For cases where the NVENC driver
    // hang occurs, this thread may probably never exit, but it will allow
    // streaming to continue without requiring a full restart of Sunshine.
    auto fail_guard = util::fail_guard([&encoder, &session] {
      if (encoder.flags & ASYNC_TEARDOWN) {
        std::thread encoder_teardown_thread {[session = std::move(session)]() mutable {
          BOOST_LOG(info) << "Starting async encoder teardown";
          session.reset();
          BOOST_LOG(info) << "Async encoder teardown complete";
        }};
        encoder_teardown_thread.detach();
      }
    });

#ifdef BEAM_RUST_HOST
    native_encode_loop bridge {
      *session, *disp, config, lifecycle, images, packets, channel_data,
      mail->event<bool>(mail::shutdown), mail->event<bool>(mail::idr),
      mail->event<std::pair<int64_t, int64_t>>(mail::invalidate_ref_frames), {}
    };
    const beam::encode_loop::Options options {
      config::video.minimum_fps_target, config.encodingFramerate, config.input_only
    };
    if (config.input_only) {
      BOOST_LOG(info) << "Input only session, video will not be captured."sv;
    }
    return beam::encode_loop::beam_encode_loop_run(&bridge, &bridge.operations, &options, &frame_nr);
#else
    // set max frame time based on client-requested target framerate.
    double minimum_fps_target = (config::video.minimum_fps_target > 0.0) ? config::video.minimum_fps_target * 1000 : std::max(config.encodingFramerate / 5, 10000);
    auto max_frametime = std::chrono::nanoseconds(1000ms) * 1000 / minimum_fps_target;
    auto encode_frame_threshold = std::chrono::nanoseconds(1000ms) * 1000 / config.encodingFramerate;
    auto frame_variation_threshold = encode_frame_threshold / 4;
    auto min_frame_diff = encode_frame_threshold - frame_variation_threshold;
    BOOST_LOG(info) << "Minimum FPS target set to ~"sv << (minimum_fps_target / 2000) << "fps ("sv << max_frametime * 2 << ")"sv;
    BOOST_LOG(info) << "Encoding Frame threshold: "sv << encode_frame_threshold;

    auto shutdown_event = mail->event<bool>(mail::shutdown);
    auto idr_events = mail->event<bool>(mail::idr);
    auto invalidate_ref_frames_events = mail->event<std::pair<int64_t, int64_t>>(mail::invalidate_ref_frames);

    {
      // Load a dummy image into the AVFrame to ensure we have something to encode
      // even if we timeout waiting on the first frame. This is a relatively large
      // allocation which can be freed immediately after convert(), so we do this
      // in a separate scope.
      auto dummy_img = disp->alloc_img();
      if (!dummy_img || disp->dummy_img(dummy_img.get()) || session->convert(*dummy_img)) {
        return false;
      }
    }

    if (config.input_only) {
      BOOST_LOG(info) << "Input only session, video will not be captured."sv;

      // Encode the dummy img only once
      if (encode(frame_nr++, *session, packets, channel_data, std::chrono::steady_clock::now())) {
        BOOST_LOG(error) << "Could not encode dummy video packet"sv;
        return false;
      }

      while (true) {
        if (shutdown_event->peek() || !images->running() || lifecycle.phase() != capture_phase::ready) {
          return true;
        } else {
          std::this_thread::sleep_for(300ms);
        }
      }
    }

    std::chrono::steady_clock::time_point encode_frame_timestamp;
    bool missing_frame_timestamp_warning_logged = false;
    auto beam_stats_start = std::chrono::steady_clock::now();
    auto beam_last_encoded = beam_stats_start;
    std::uint64_t beam_captured_frames = 0, beam_encoded_frames = 0, beam_filtered_frames = 0;
    std::uint64_t beam_network_filtered_frames = 0;
    beam::network::frame_admission_t beam_frame_admission;

    while (true) {
      // Break out of the encoding loop if any of the following are true:
      // a) The stream is ending
      // b) Sunshine is quitting
      // c) The capture side is waiting to reinit and we've encoded at least one frame
      //
      // If we have to reinit before we have received any captured frames, we will encode
      // the blank dummy frame just to let Moonlight know that we're alive.
      const auto phase = lifecycle.phase();
      if (shutdown_event->peek() || !images->running() || phase == capture_phase::stopped ||
          (phase == capture_phase::reopening && frame_nr > 1)) {
        break;
      }

      const bool beam_adapted = config.beam_network && config.beam_network->backend.load(std::memory_order_acquire) == 1;
      const int beam_frame_limit = beam_adapted ?
        config.beam_network->frame_limit_fps.load(std::memory_order_relaxed) : 0;
      auto beam_frame_wait = [&] {
        if (beam_frame_limit <= 0) return std::chrono::nanoseconds(beam_frame_admission.wait_ns(0, 0));
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        return std::chrono::nanoseconds(beam_frame_admission.wait_ns(
          std::chrono::duration_cast<std::chrono::nanoseconds>(now).count(), beam_frame_limit));
      };

      while (invalidate_ref_frames_events->peek()) {
        if (auto frames = invalidate_ref_frames_events->pop(0ms)) {
          session->invalidate_ref_frames(frames->first, frames->second);
        }
      }

      if (idr_events->peek()) {
        idr_events->pop();
        session->queue_idr();
      }
      const bool requested_idr_frame = session->prepare_idr();

      std::optional<std::chrono::steady_clock::time_point> frame_timestamp;

      // A pending IDR can reuse the last image. When cadence defers it,
      // wait for a new image or its deadline instead of cycling on an empty queue.
      auto idr_wait = requested_idr_frame && beam_frame_limit > 0 ? beam_frame_wait() : 0ns;
      if (requested_idr_frame && beam_adapted &&
          config.beam_network->target_kbps.load(std::memory_order_relaxed) > 0 &&
          config.beam_network->budget_kbps.load(std::memory_order_relaxed) <= 2000) {
        // On a narrow link, put recovery on the next captured frame when possible.
        // Reuse the last image after one frame interval if capture is idle.
        const auto remaining = beam_last_encoded + encode_frame_threshold - std::chrono::steady_clock::now();
        idr_wait = std::max(idr_wait, std::chrono::duration_cast<std::chrono::nanoseconds>(remaining));
      }
      if (!requested_idr_frame || idr_wait > 0ns || images->peek()) {
        const auto image_wait = idr_wait > 0ns ? idr_wait : max_frametime;
        if (auto img = images->pop(image_wait)) {
          ++beam_captured_frames;
          frame_timestamp = img->frame_timestamp;
          if (!frame_timestamp) {
            if (!missing_frame_timestamp_warning_logged) {
              BOOST_LOG(warning) << "Encoder received image without frame timestamp; substituting steady_clock::now()"sv;
              missing_frame_timestamp_warning_logged = true;
            }
            frame_timestamp = std::chrono::steady_clock::now();
          }

          auto current_timestamp = *frame_timestamp;
          auto time_diff = current_timestamp - encode_frame_timestamp;

          if (beam_frame_limit > 0 && beam_frame_wait() > 0ns) {
            ++beam_network_filtered_frames;
            continue;  // Only raw images; a pending IDR flag survives until encode.
          }

          // If new frame comes in way too fast, just drop
          if (time_diff < -frame_variation_threshold) {
            ++beam_filtered_frames;
            continue;
          }

          if (session->convert(*img)) {
            BOOST_LOG(error) << "Could not convert image"sv;
            return false;
          }

          if (time_diff < frame_variation_threshold) {
            *frame_timestamp = encode_frame_timestamp;
          } else {
            encode_frame_timestamp = current_timestamp;
          }

          encode_frame_timestamp += encode_frame_threshold;
        } else if (!images->running()) {
          break;
        }
      }

      // Also gate duplicate/IDR frames without a newly captured image. Flags are
      // cleared only after an encoded frame, exactly as in the original path.
      if (beam_frame_wait() > 0ns) continue;
      const auto beam_encode_started = beam_frame_limit > 0 ? std::chrono::steady_clock::now().time_since_epoch() : std::chrono::steady_clock::duration::zero();
      if (encode(frame_nr++, *session, packets, channel_data, frame_timestamp)) {
        BOOST_LOG(error) << "Could not encode video packet"sv;
        return false;
      }
      if (requested_idr_frame) session->idr_submitted();

      beam_frame_admission.sent(std::chrono::duration_cast<std::chrono::nanoseconds>(beam_encode_started).count());

      ++beam_encoded_frames;
      const auto beam_now = std::chrono::steady_clock::now();
      beam_last_encoded = beam_now;
      const auto beam_elapsed = std::chrono::duration<double>(beam_now - beam_stats_start).count();
      if (beam_elapsed >= 5.0) {
        BOOST_LOG(info) << std::format("Beam: video pipeline target {} FPS, captured {:.1f} FPS, encoded {:.1f} FPS, pacing-filtered {} frames",
                                      config.framerate, beam_captured_frames / beam_elapsed,
                                      beam_encoded_frames / beam_elapsed, beam_filtered_frames);
        beam_stats_start = beam_now;
        beam_captured_frames = beam_encoded_frames = beam_filtered_frames = 0;
        if (beam_frame_limit > 0 || beam_network_filtered_frames > 0) {
          BOOST_LOG(info) << std::format("Beam: emergency network cadence {} FPS, omitted {} raw frames", beam_frame_limit, beam_network_filtered_frames);
        }
        beam_network_filtered_frames = 0;
      }
      session->request_normal_frame();
    }
    return true;
#endif
  }

  input::touch_port_t make_port(platf::display_t *display, const config_t &config) {
    float wd = display->width;
    float hd = display->height;

    float wt = config.width;
    float ht = config.height;

    auto scalar = std::fminf(wt / wd, ht / hd);

    auto w2 = scalar * wd;
    auto h2 = scalar * hd;

    auto offsetX = (config.width - w2) * 0.5f;
    auto offsetY = (config.height - h2) * 0.5f;

    return input::touch_port_t {
      {
        display->offset_x,
        display->offset_y,
        config.width,
        config.height,
      },
      display->env_width,
      display->env_height,
      offsetX,
      offsetY,
      1.0f / scalar,
    };
  }

  std::unique_ptr<platf::encode_device_t> make_encode_device(platf::display_t &disp, const encoder_t &encoder, const config_t &config) {
    std::unique_ptr<platf::encode_device_t> result;

    auto colorspace = colorspace_from_client_config(config, disp.is_hdr());

    platf::pix_fmt_e pix_fmt;
    if (config.chromaSamplingType == 1) {
      // YUV 4:4:4
      if (!(encoder.flags & YUV444_SUPPORT)) {
        // Encoder can't support YUV 4:4:4 regardless of hardware capabilities
        return {};
      }
      pix_fmt = (colorspace.bit_depth == 10) ?
                  encoder.platform_formats->pix_fmt_yuv444_10bit :
                  encoder.platform_formats->pix_fmt_yuv444_8bit;
    } else {
      // YUV 4:2:0
      pix_fmt = (colorspace.bit_depth == 10) ?
                  encoder.platform_formats->pix_fmt_10bit :
                  encoder.platform_formats->pix_fmt_8bit;
    }

    {
      auto encoder_name = encoder.codec_from_config(config).name;

      BOOST_LOG(info) << "Creating encoder " << logging::bracket(encoder_name);

      auto color_coding = colorspace.colorspace == colorspace_e::bt2020    ? "HDR (Rec. 2020 + SMPTE 2084 PQ)" :
                          colorspace.colorspace == colorspace_e::rec601    ? "SDR (Rec. 601)" :
                          colorspace.colorspace == colorspace_e::rec709    ? "SDR (Rec. 709)" :
                          colorspace.colorspace == colorspace_e::bt2020sdr ? "SDR (Rec. 2020)" :
                                                                             "unknown";

      BOOST_LOG(info) << "Color coding: " << color_coding;
      BOOST_LOG(info) << "Color depth: " << colorspace.bit_depth << "-bit";
      BOOST_LOG(info) << "Color range: " << (colorspace.full_range ? "JPEG" : "MPEG");
    }

    if (dynamic_cast<const encoder_platform_formats_avcodec *>(encoder.platform_formats.get())) {
      result = disp.make_avcodec_encode_device(pix_fmt);
    } else if (dynamic_cast<const encoder_platform_formats_nvenc *>(encoder.platform_formats.get())) {
      result = disp.make_nvenc_encode_device(pix_fmt);
    }

    if (result) {
      result->colorspace = colorspace;
    }

    return result;
  }

  std::optional<sync_session_t> make_synced_session(platf::display_t *disp, const encoder_t &encoder, platf::img_t &img, sync_session_ctx_t &ctx) {
    sync_session_t encode_session;

    encode_session.ctx = &ctx;

    auto encode_device = make_encode_device(*disp, encoder, ctx.config);
    if (!encode_device) {
      return std::nullopt;
    }

    // absolute mouse coordinates require that the dimensions of the screen are known
    ctx.touch_port_events->raise(make_port(disp, ctx.config));

    // Update client with our current HDR display state
    hdr_info_t hdr_info = std::make_unique<hdr_info_raw_t>(false);
    if (colorspace_is_hdr(encode_device->colorspace)) {
      if (disp->get_hdr_metadata(hdr_info->metadata)) {
        hdr_info->enabled = true;
      } else {
        BOOST_LOG(error) << "Couldn't get display hdr metadata when colorspace selection indicates it should have one";
      }
    }
    ctx.hdr_events->raise(std::move(hdr_info));

    auto session = make_encode_session(disp, encoder, ctx.config, img.width, img.height, std::move(encode_device));
    if (!session) {
      return std::nullopt;
    }

    // Load the initial image to prepare for encoding
    if (session->convert(img)) {
      BOOST_LOG(error) << "Could not convert initial image"sv;
      return std::nullopt;
    }

    encode_session.session = std::move(session);

    return encode_session;
  }

  encode_e encode_run_sync(
    std::vector<std::unique_ptr<sync_session_ctx_t>> &synced_session_ctxs,
    encode_session_ctx_queue_t &encode_session_ctx_queue,
    std::vector<std::string> &display_names,
    int &display_p
  ) {
    const auto &encoder = *chosen_encoder;

    std::shared_ptr<platf::display_t> disp;

    auto switch_display_event = mail::man->event<int>(mail::switch_display);

    if (synced_session_ctxs.empty()) {
      auto ctx = encode_session_ctx_queue.pop();
      if (!ctx) {
        return encode_e::ok;
      }

      synced_session_ctxs.emplace_back(std::make_unique<sync_session_ctx_t>(std::move(*ctx)));
    }

    while (encode_session_ctx_queue.running()) {
      // Refresh display names since a display removal might have caused the reinitialization
      refresh_displays(encoder.platform_formats->dev_type, display_names, display_p);

      // Process any pending display switch with the new list of displays
      if (switch_display_event->peek()) {
        display_p = beam_switch_index(display_names, display_p);
      }

      // reset_display() will sleep between retries
      reset_display(disp, encoder.platform_formats->dev_type, display_names[display_p], synced_session_ctxs.front()->config);
      if (disp) {
        break;
      }
    }

    if (!disp) {
      return encode_e::error;
    }

    auto img = disp->alloc_img();
    if (!img || disp->dummy_img(img.get())) {
      return encode_e::error;
    }

    std::vector<sync_session_t> synced_sessions;
    for (auto &ctx : synced_session_ctxs) {
      auto synced_session = make_synced_session(disp.get(), encoder, *img, *ctx);
      if (!synced_session) {
        return encode_e::error;
      }

      synced_sessions.emplace_back(std::move(*synced_session));
    }

    auto ec = platf::capture_e::ok;
    while (encode_session_ctx_queue.running()) {
      auto push_captured_image_callback = [&](std::shared_ptr<platf::img_t> &&img, bool frame_captured) -> bool {
        while (encode_session_ctx_queue.peek()) {
          auto encode_session_ctx = encode_session_ctx_queue.pop();
          if (!encode_session_ctx) {
            return false;
          }

          synced_session_ctxs.emplace_back(std::make_unique<sync_session_ctx_t>(std::move(*encode_session_ctx)));

          auto encode_session = make_synced_session(disp.get(), encoder, *img, *synced_session_ctxs.back());
          if (!encode_session) {
            ec = platf::capture_e::error;
            return false;
          }

          synced_sessions.emplace_back(std::move(*encode_session));
        }

        KITTY_WHILE_LOOP(auto pos = std::begin(synced_sessions), pos != std::end(synced_sessions), {
          auto ctx = pos->ctx;
          if (ctx->shutdown_event->peek()) {
            // Let waiting thread know it can delete shutdown_event
            ctx->join_event->raise(true);

            pos = synced_sessions.erase(pos);
            synced_session_ctxs.erase(std::find_if(std::begin(synced_session_ctxs), std::end(synced_session_ctxs), [&ctx_p = ctx](auto &ctx) {
              return ctx.get() == ctx_p;
            }));

            if (synced_sessions.empty()) {
              return false;
            }

            continue;
          }

          if (ctx->idr_events->peek()) {
            ctx->idr_events->pop();
            pos->session->queue_idr();
          }
          const bool requested_idr_frame = pos->session->prepare_idr();

          if (frame_captured && pos->session->convert(*img)) {
            BOOST_LOG(error) << "Could not convert image"sv;
            ctx->shutdown_event->raise(true);

            continue;
          }

          std::optional<std::chrono::steady_clock::time_point> frame_timestamp;
          if (img) {
            frame_timestamp = img->frame_timestamp;
          }

          if (encode(ctx->frame_nr++, *pos->session, *ctx->packets, ctx->channel_data, frame_timestamp)) {
            BOOST_LOG(error) << "Could not encode video packet"sv;
            ctx->shutdown_event->raise(true);

            continue;
          }

          if (requested_idr_frame) pos->session->idr_submitted();
          pos->session->request_normal_frame();

          ++pos;
        })

        if (switch_display_event->peek()) {
          ec = platf::capture_e::reinit;
          return false;
        }

        return true;
      };

      auto pull_free_image_callback = [&img](std::shared_ptr<platf::img_t> &img_out) -> bool {
        img_out = img;
        img_out->frame_timestamp.reset();
        return true;
      };

      auto status = disp->capture(push_captured_image_callback, pull_free_image_callback, &display_cursor);
      switch (status) {
        case platf::capture_e::reinit:
        case platf::capture_e::error:
        case platf::capture_e::ok:
        case platf::capture_e::timeout:
        case platf::capture_e::interrupted:
          return ec != platf::capture_e::ok ? ec : status;
      }
    }

    return encode_e::ok;
  }

  void captureThreadSync() {
    auto ref = capture_thread_sync.ref();

    std::vector<std::unique_ptr<sync_session_ctx_t>> synced_session_ctxs;

    auto &ctx = ref->encode_session_ctx_queue;
    auto lg = util::fail_guard([&]() {
      ctx.stop();

      for (auto &ctx : synced_session_ctxs) {
        ctx->shutdown_event->raise(true);
        ctx->join_event->raise(true);
      }

      for (auto &ctx : ctx.unsafe()) {
        ctx.shutdown_event->raise(true);
        ctx.join_event->raise(true);
      }
    });

    // Encoding and capture takes place on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::high);

    std::vector<std::string> display_names;
    int display_p = -1;
    while (encode_run_sync(synced_session_ctxs, ctx, display_names, display_p) == encode_e::reinit) {}
  }

  int start_capture_async_named(capture_thread_async_ctx_t &ctx, const std::string &name);

  /** The legacy safe::shared_t is static-zero-initialized. Independent groups use
   * standard shared ownership so heap instances have no implicit zero-init dependency. */
  struct beam_capture_owner_t {
    capture_thread_async_ctx_t context;
    explicit beam_capture_owner_t(const std::string &name) { start_capture_async_named(context, name); }
    ~beam_capture_owner_t() { end_capture_async(context); }
  };
#ifdef BEAM_RUST_HOST
  const std::unique_ptr<void, decltype(&beam_capture_registry_free)> beam_captures {
    beam_capture_registry_create(), beam_capture_registry_free
  };
#else
  beam::screens::capture_registry_t<beam_capture_owner_t> beam_captures;
#endif

  bool beam_independent_displays_supported() {
#ifdef _WIN32
    return chosen_encoder && (chosen_encoder->flags & PARALLEL_ENCODING);
#else
    return false;
#endif
  }

  static std::unique_ptr<platf::encode_device_t> prepare_capture_encoder(
      platf::display_t &display, const encoder_t &encoder, const config_t &config, const safe::mail_t &mail) {
    auto device = make_encode_device(display, encoder, config);
    if (!device) return {};
    mail->event<input::touch_port_t>(mail::touch_port)->raise(make_port(&display, config));
    auto hdr_info = std::make_unique<hdr_info_raw_t>(false);
    if (colorspace_is_hdr(device->colorspace)) {
      if (display.get_hdr_metadata(hdr_info->metadata)) {
        hdr_info->enabled = true;
      } else {
        BOOST_LOG(error) << "Couldn't get display hdr metadata when colorspace selection indicates it should have one";
      }
    }
    mail->event<hdr_info_t>(mail::hdr)->raise(std::move(hdr_info));
    return device;
  }

#ifdef BEAM_RUST_HOST
  struct native_capture_binding_t {
    const safe::mail_t &mail;
    const config_t &config;
    void *channel;
    encoded_video_queue_t &packets;
    const std::shared_ptr<beam::screens::capture_target_t> &target;
    bool legacy_physical;
    std::shared_ptr<safe::event_t<bool>> shutdown;

    capture_images_t images {};
    std::optional<safe::shared_t<capture_thread_async_ctx_t>::ptr_t> legacy_ref {};
    capture_thread_async_ctx_t *source = nullptr;
    std::shared_ptr<platf::display_t> display {};
    std::atomic<bool> interrupted {false};

    static native_capture_binding_t &get(void *context) noexcept {
      return *static_cast<native_capture_binding_t *>(context);
    }

    static constexpr beam::capture_session::Callbacks callbacks {
      .stopping = [](void *context) noexcept {
        return bool(get(context).shutdown->view(0ms));
      },
      .begin = [](void *context) noexcept {
        try {
          auto &self = get(context);
          self.interrupted.store(false, std::memory_order_relaxed);
          self.images = std::make_shared<capture_images_t::element_type>();
          return true;
        } catch (...) {
          return false;
        }
      },
      .interrupt = [](void *context) noexcept {
        auto &self = get(context);
        self.interrupted.store(true, std::memory_order_release);
        self.images->stop();
      },
      .finish = [](void *context) noexcept {
        auto &self = get(context);
        self.images->stop();
        self.display.reset();
        self.source = nullptr;
        self.legacy_ref.reset();
        self.images.reset();
      },
      .create_source = [](void *, const char *name, std::size_t size) noexcept -> void * {
        try {
          return new beam_capture_owner_t {std::string {name, size}};
        } catch (...) {
          return nullptr;
        }
      },
      .destroy_source = [](void *source) noexcept { delete static_cast<beam_capture_owner_t *>(source); },
      .attach = [](void *context, void *owner) noexcept {
        auto &self = get(context);
        try {
          if (owner) {
            self.source = &static_cast<beam_capture_owner_t *>(owner)->context;
          } else {
            self.legacy_ref.emplace(capture_thread_async.ref());
            self.source = self.legacy_ref->get();
          }
          if (!self.source || !self.source->running()) return false;
          auto subscriber = new capture_ctx_t {self.images, self.config};
          if (!subscriptions::beam_capture_subscribers_enqueue(
                self.source->subscribers.get(), subscriber, self.config.framerate)) return false;
          platf::adjust_thread_priority(platf::thread_priority_e::high);
          return self.source->running();
        } catch (...) {
          return false;
        }
      },
      .active = [](void *context) noexcept {
        const auto &self = get(context);
        return self.source->running() && !self.interrupted.load(std::memory_order_acquire);
      },
      .wait_display = [](void *context, std::uint32_t timeout) noexcept -> std::uint8_t {
        using Result = beam::capture_session::Display;
        auto &self = get(context);
        const auto phase = self.source->lifecycle.wait(std::chrono::milliseconds(timeout));
        if (phase == capture_phase::stopped) return std::uint8_t(Result::ended);
        if (phase != capture_phase::ready) return std::uint8_t(Result::waiting);
        self.display = self.source->ready_display();
        return std::uint8_t(self.display ? Result::ready : Result::waiting);
      },
      .encode = [](void *context, std::int32_t *frame) noexcept -> std::uint8_t {
        using Result = beam::capture_session::Encode;
        auto &self = get(context);
        auto display = std::move(self.display);
        try {
          const auto &encoder = *self.source->encoder_p;
          if (self.target) {
            if (self.legacy_physical) beam_set_active(self.target->active());
            self.mail->event<bool>(mail::idr)->raise(true);
          }
          auto device = prepare_capture_encoder(*display, encoder, self.config, self.mail);
          if (!device) return std::uint8_t(Result::fatal);
          const auto done = encode_run(
            *frame, self.mail, self.images, self.config, display, std::move(device),
            self.source->lifecycle, encoder, self.channel, self.packets);
          return std::uint8_t(done ? Result::finished : Result::failed);
        } catch (...) {
          return std::uint8_t(Result::fatal);
        }
      },
      .source_ready = [](void *context) noexcept {
        const auto ready = get(context).source->lifecycle.phase() == capture_phase::ready;
        if (ready) BOOST_LOG(error) << "Video encoder failed while capture was ready; ending the session"sv;
        return ready;
      },
    };
  };
#endif

  void capture_async(
    safe::mail_t mail,
    config_t &config,
    void *channel_data,
    encoded_video_queue_t &packets
  ) {
    auto shutdown_event = mail->event<bool>(mail::shutdown);

    auto session_guard = util::fail_guard([&]() { shutdown_event->raise(true); });
    auto target = config.beam_target;
    const bool legacy_physical = !target && beam_independent_displays_supported() && !proc::proc.virtual_display;
    if (legacy_physical) {
      std::vector<std::string> names;
      int index = -1;
      refresh_displays(chosen_encoder->platform_formats->dev_type, names, index, proc::capture_display_name());
      std::lock_guard lock {beam_display_mutex};
      const auto &name = beam_display.requested.empty() ? names[index] : beam_display.requested;
      target = std::make_shared<beam::screens::capture_target_t>(name);
      beam_legacy_targets.emplace_back(target);
    }
    auto legacy_guard = util::fail_guard([&]() {
      if (!legacy_physical) return;
      std::lock_guard lock {beam_display_mutex};
      std::erase_if(beam_legacy_targets, [&](const auto &weak) {
        const auto value = weak.lock();
        return !value || value == target;
      });
      if (beam_legacy_targets.empty()) beam_display.finish({});
    });
#ifdef BEAM_RUST_HOST
    native_capture_binding_t binding {mail, config, channel_data, packets, target, legacy_physical, shutdown_event};
    beam::capture_session::beam_capture_session_run(
      &binding, &binding.callbacks, beam_captures.get(), target ? target->handle() : nullptr);
#else
    int frame_nr = 1;

    while (!shutdown_event->peek()) {
      const auto selection = target ? target->selection() : beam::screens::capture_target_t::selection_t {};
      const auto &name = selection.name;
      auto images = std::make_shared<capture_images_t::element_type>();
      auto image_guard = util::fail_guard([&]() {
        if (target) target->unbind();
        images->stop();
      });
      if (target && !target->bind(selection, [weak = std::weak_ptr(images)]() {
            if (const auto event = weak.lock()) event->stop();
          })) continue;

      auto owner = target ? beam_captures.acquire(name, [&]() {
        return target->revision() == selection.revision
          ? std::make_shared<beam_capture_owner_t>(name)
          : std::shared_ptr<beam_capture_owner_t> {};
      }) : nullptr;
      if (target && target->revision() != selection.revision) continue;
      auto legacy_ref = target ? safe::shared_t<capture_thread_async_ctx_t>::ptr_t {} : capture_thread_async.ref();
      auto *ref = owner ? &owner->context : legacy_ref.get();
      if (!ref) return;
      ref->capture_ctx_queue->raise(capture_ctx_t {images, config});
      if (!ref->running()) return;

      // Encoding takes place on this thread
      platf::adjust_thread_priority(platf::thread_priority_e::high);

      while (!shutdown_event->peek() && images->running()) {
        // Wake as soon as capture publishes the display. The timeout allows
        // checking this subscriber's cancellation while other viewers wait.
        const auto phase = ref->lifecycle.wait(20ms);
        if (phase == capture_phase::stopped) break;
        if (phase != capture_phase::ready || shutdown_event->peek() || !images->running()) continue;
        auto display = ref->ready_display();
        if (!display) continue;

        const auto &encoder = *ref->encoder_p;
        if (target) {
          if (!target->opened(selection)) break;
          if (legacy_physical) beam_set_active(name);
          mail->event<bool>(mail::idr)->raise(true);
        }

        auto encode_device = prepare_capture_encoder(*display, encoder, config, mail);
        if (!encode_device) {
          return;
        }

        if (!encode_run(
          frame_nr,
          mail,
          images,
          config,
          display,
          std::move(encode_device),
          ref->lifecycle,
          *ref->encoder_p,
          channel_data,
          packets
        ) && ref->lifecycle.phase() == capture_phase::ready && images->running()) {
          BOOST_LOG(error) << "Video encoder failed while capture was ready; ending the session"sv;
          return;
        }
      }
      if (!target || target->revision() == selection.revision) return;
    }
#endif
  }

#ifdef BEAM_RUST_HOST
  void capture(safe::mail_t mail, config_t config, void *channel_data, beam::media_queue &packets) {
#else
  void capture(safe::mail_t mail, config_t config, void *channel_data) {
    const auto queue = mail::man->queue<packet_t>(mail::video_packets);
    auto &packets = *queue;
#endif
    auto idr_events = mail->event<bool>(mail::idr);

    idr_events->raise(true);
    if (chosen_encoder->flags & PARALLEL_ENCODING) {
      capture_async(std::move(mail), config, channel_data, packets);
    } else {
      safe::signal_t join_event;
      auto ref = capture_thread_sync.ref();
      ref->encode_session_ctx_queue.raise(sync_session_ctx_t {
        &join_event,
        mail->event<bool>(mail::shutdown),
        &packets,
        std::move(idr_events),
        mail->event<hdr_info_t>(mail::hdr),
        mail->event<input::touch_port_t>(mail::touch_port),
        config,
        1,
        channel_data,
      });

      // Wait for join signal
      join_event.view();
    }
  }

  enum validate_flag_e {
    VUI_PARAMS = 0x01,  ///< VUI parameters
  };

  int validate_config(std::shared_ptr<platf::display_t> disp, const encoder_t &encoder, const config_t &config) {
    auto encode_device = make_encode_device(*disp, encoder, config);
    if (!encode_device) {
      return -1;
    }

    auto session = make_encode_session(disp.get(), encoder, config, disp->width, disp->height, std::move(encode_device));
    if (!session) {
      return -1;
    }

    {
      // Image buffers are large, so we use a separate scope to free it immediately after convert()
      auto img = disp->alloc_img();
      if (!img || disp->dummy_img(img.get()) || session->convert(*img)) {
        return -1;
      }
    }

    session->request_idr_frame();

    safe::queue_t<packet_t> packets;
    while (!packets.peek()) {
      if (encode(1, *session, packets, nullptr, {})) {
        return -1;
      }
    }

    auto packet = packets.pop();
    if (!packet->is_idr()) {
      BOOST_LOG(error) << "First packet type is not an IDR frame"sv;

      return -1;
    }

    int flag = 0;

    // This check only applies for H.264 and HEVC
    if (config.videoFormat <= 1) {
      if (auto packet_avcodec = dynamic_cast<packet_raw_avcodec *>(packet.get())) {
        if (cbs::validate_sps(packet_avcodec->av_packet, config.videoFormat ? AV_CODEC_ID_H265 : AV_CODEC_ID_H264)) {
          flag |= VUI_PARAMS;
        }
      } else {
        // Don't check it for non-avcodec encoders.
        flag |= VUI_PARAMS;
      }
    }

    return flag;
  }

#ifdef BEAM_RUST_HOST
  std::vector<beam::auto_tune::smoke_sample_t> smoke_encoders(unsigned only_backend) {
    std::lock_guard guard {probe_lock};
    std::vector<beam::auto_tune::smoke_sample_t> samples;
    if (!allow_encoder_probing()) return samples;

    const auto output_name = display_device::map_output_name(config::video.output_name);
    for (const auto *backend : encoders) {
      const auto name = backend->name;
      const unsigned id = name == "nvenc"sv ? 1 : name == "quicksync"sv ? 2 :
        name == "amdvce"sv ? 3 : name == "software"sv ? 4 : 0;
      if (!id || (only_backend && only_backend != id)) continue;

      const std::uint32_t width = id == 4 ? 1280 : 1920;
      const std::uint32_t height = id == 4 ? 720 : 1080;
      auto encoder = *backend;
      for (unsigned codec = 0; codec < 3; ++codec) {
        auto &sample = samples.emplace_back(beam::auto_tune::smoke_sample_t {id, codec, 0, 0});
        if (codec && (encoder.flags & H264_ONLY)) continue;
        config_t mode {static_cast<int>(width), static_cast<int>(height), 60, 8000, 1, 0, 1, static_cast<int>(codec), 0, 0};
        auto &format = codec == 0 ? encoder.h264 : codec == 1 ? encoder.hevc : encoder.av1;
        format.capabilities.set();
        std::shared_ptr<platf::display_t> display;
        reset_display(display, encoder.platform_formats->dev_type, output_name, mode);
        if (!display || !display->is_codec_supported(format.name, mode)) continue;
        auto device = make_encode_device(*display, encoder, mode);
        if (!device) continue;
        auto session = make_encode_session(display.get(), encoder, mode, display->width, display->height, std::move(device));
        if (!session) continue;
        auto image = display->alloc_img();
        if (!image || display->dummy_img(image.get())) continue;

        safe::queue_t<packet_t> packets {8};
        std::array<std::chrono::steady_clock::time_point, 13> submitted;
        session->request_idr_frame();
        for (int seq = 1; seq <= 12 && sample.frames < 6; ++seq) {
          if (session->convert(*image)) break;
          submitted[seq] = std::chrono::steady_clock::now();
          if (encode(seq, *session, packets, nullptr, {})) break;
          session->request_normal_frame();
          while (packets.peek()) {
            auto packet = packets.pop();
            const auto frame = packet->frame_index();
            if ((!sample.frames && !packet->is_idr()) || packet->data_size() == 0 || frame < 1 || frame > seq) break;
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - submitted[frame]).count() + (seq - frame) * 1'000'000 / mode.framerate;
            sample.worst_us = std::max(sample.worst_us, static_cast<std::uint32_t>(std::clamp<std::int64_t>(elapsed, 1, UINT32_MAX)));
            ++sample.frames;
          }
        }
        BOOST_LOG(info) << "Beam Auto-Config: " << name << " / " << format.name
                        << ": " << sample.frames << " frames, max " << sample.worst_us << " us";
      }
    }
    return samples;
  }
#endif

  bool validate_encoder(encoder_t &encoder, bool expect_failure) {
    const auto output_name {display_device::map_output_name(config::video.output_name)};
    std::shared_ptr<platf::display_t> disp;

    BOOST_LOG(info) << "Trying encoder ["sv << encoder.name << ']';
    auto fg = util::fail_guard([&]() {
      BOOST_LOG(info) << "Encoder ["sv << encoder.name << "] failed"sv;
    });

    auto test_hevc = active_hevc_mode >= 2 || (active_hevc_mode == 0 && !(encoder.flags & H264_ONLY));
    auto test_av1 = active_av1_mode >= 2 || (active_av1_mode == 0 && !(encoder.flags & H264_ONLY));

    encoder.h264.capabilities.set();
    encoder.hevc.capabilities.set();
    encoder.av1.capabilities.set();

    // First, test encoder viability
    config_t config_max_ref_frames {1920, 1080, 60, 1000, 1, 1, 1, 0, 0, 0};
    config_t config_autoselect {1920, 1080, 60, 1000, 1, 0, 1, 0, 0, 0};

    // If the encoder isn't supported at all (not even H.264), bail early
    reset_display(disp, encoder.platform_formats->dev_type, output_name, config_autoselect);
    if (!disp) {
      return false;
    }
    if (!disp->is_codec_supported(encoder.h264.name, config_autoselect)) {
      fg.disable();
      BOOST_LOG(info) << "Encoder ["sv << encoder.name << "] is not supported on this GPU"sv;
      return false;
    }

    // If we're expecting failure, use the autoselect ref config first since that will always succeed
    // if the encoder is available.
    auto max_ref_frames_h264 = expect_failure ? -1 : validate_config(disp, encoder, config_max_ref_frames);
    auto autoselect_h264 = max_ref_frames_h264 >= 0 ? max_ref_frames_h264 : validate_config(disp, encoder, config_autoselect);
    if (autoselect_h264 < 0) {
      return false;
    } else if (expect_failure) {
      // We expected failure, but actually succeeded. Do the max_ref_frames probe we skipped.
      max_ref_frames_h264 = validate_config(disp, encoder, config_max_ref_frames);
    }

    std::vector<std::pair<validate_flag_e, encoder_t::flag_e>> packet_deficiencies {
      {VUI_PARAMS, encoder_t::VUI_PARAMETERS},
    };

    for (auto [validate_flag, encoder_flag] : packet_deficiencies) {
      encoder.h264[encoder_flag] = (max_ref_frames_h264 & validate_flag && autoselect_h264 & validate_flag);
    }

    encoder.h264[encoder_t::REF_FRAMES_RESTRICT] = max_ref_frames_h264 >= 0;
    encoder.h264[encoder_t::PASSED] = true;

    if (test_hevc) {
      config_max_ref_frames.videoFormat = 1;
      config_autoselect.videoFormat = 1;

      if (disp->is_codec_supported(encoder.hevc.name, config_autoselect)) {
        auto max_ref_frames_hevc = validate_config(disp, encoder, config_max_ref_frames);

        // If H.264 succeeded with max ref frames specified, assume that we can count on
        // HEVC to also succeed with max ref frames specified if HEVC is supported.
        auto autoselect_hevc = (max_ref_frames_hevc >= 0 || max_ref_frames_h264 >= 0) ?
                                 max_ref_frames_hevc :
                                 validate_config(disp, encoder, config_autoselect);

        for (auto [validate_flag, encoder_flag] : packet_deficiencies) {
          encoder.hevc[encoder_flag] = (max_ref_frames_hevc & validate_flag && autoselect_hevc & validate_flag);
        }

        encoder.hevc[encoder_t::REF_FRAMES_RESTRICT] = max_ref_frames_hevc >= 0;
        encoder.hevc[encoder_t::PASSED] = max_ref_frames_hevc >= 0 || autoselect_hevc >= 0;
      } else {
        BOOST_LOG(info) << "Encoder ["sv << encoder.hevc.name << "] is not supported on this GPU"sv;
        encoder.hevc.capabilities.reset();
      }
    } else {
      // Clear all cap bits for HEVC if we didn't probe it
      encoder.hevc.capabilities.reset();
    }

    if (test_av1) {
      config_max_ref_frames.videoFormat = 2;
      config_autoselect.videoFormat = 2;

      if (disp->is_codec_supported(encoder.av1.name, config_autoselect)) {
        auto max_ref_frames_av1 = validate_config(disp, encoder, config_max_ref_frames);

        // If H.264 succeeded with max ref frames specified, assume that we can count on
        // AV1 to also succeed with max ref frames specified if AV1 is supported.
        auto autoselect_av1 = (max_ref_frames_av1 >= 0 || max_ref_frames_h264 >= 0) ?
                                max_ref_frames_av1 :
                                validate_config(disp, encoder, config_autoselect);

        for (auto [validate_flag, encoder_flag] : packet_deficiencies) {
          encoder.av1[encoder_flag] = (max_ref_frames_av1 & validate_flag && autoselect_av1 & validate_flag);
        }

        encoder.av1[encoder_t::REF_FRAMES_RESTRICT] = max_ref_frames_av1 >= 0;
        encoder.av1[encoder_t::PASSED] = max_ref_frames_av1 >= 0 || autoselect_av1 >= 0;
      } else {
        BOOST_LOG(info) << "Encoder ["sv << encoder.av1.name << "] is not supported on this GPU"sv;
        encoder.av1.capabilities.reset();
      }
    } else {
      // Clear all cap bits for AV1 if we didn't probe it
      encoder.av1.capabilities.reset();
    }

    // Test HDR and YUV444 support
    {
      // H.264 is special because encoders may support YUV 4:4:4 without supporting 10-bit color depth
      if (encoder.flags & YUV444_SUPPORT) {
        config_t config_h264_yuv444 {1920, 1080, 60, 1000, 1, 0, 1, 0, 0, 1};
        encoder.h264[encoder_t::YUV444] = disp->is_codec_supported(encoder.h264.name, config_h264_yuv444) &&
                                          validate_config(disp, encoder, config_h264_yuv444) >= 0;
      } else {
        encoder.h264[encoder_t::YUV444] = false;
      }

      const config_t generic_hdr_config = {1920, 1080, 60, 1000, 1, 0, 3, 1, 1, 0};

      // Reset the display since we're switching from SDR to HDR
      reset_display(disp, encoder.platform_formats->dev_type, output_name, generic_hdr_config);
      if (!disp) {
        return false;
      }

      auto test_hdr_and_yuv444 = [&](auto &flag_map, auto video_format) {
        auto config = generic_hdr_config;
        config.videoFormat = video_format;

        if (!flag_map[encoder_t::PASSED]) {
          return;
        }

        auto encoder_codec_name = encoder.codec_from_config(config).name;

        // Test 4:4:4 HDR first. If 4:4:4 is supported, 4:2:0 should also be supported.
        config.chromaSamplingType = 1;
        if ((encoder.flags & YUV444_SUPPORT) &&
            disp->is_codec_supported(encoder_codec_name, config) &&
            validate_config(disp, encoder, config) >= 0) {
          flag_map[encoder_t::DYNAMIC_RANGE] = true;
          flag_map[encoder_t::YUV444] = true;
          return;
        } else {
          flag_map[encoder_t::YUV444] = false;
        }

        // Test 4:2:0 HDR
        config.chromaSamplingType = 0;
        if (disp->is_codec_supported(encoder_codec_name, config) &&
            validate_config(disp, encoder, config) >= 0) {
          flag_map[encoder_t::DYNAMIC_RANGE] = true;
        } else {
          flag_map[encoder_t::DYNAMIC_RANGE] = false;
        }
      };

      // HDR is not supported with H.264. Don't bother even trying it.
      encoder.h264[encoder_t::DYNAMIC_RANGE] = false;

      test_hdr_and_yuv444(encoder.hevc, 1);
      test_hdr_and_yuv444(encoder.av1, 2);
    }

    encoder.h264[encoder_t::VUI_PARAMETERS] = encoder.h264[encoder_t::VUI_PARAMETERS] && !config::sunshine.flags[config::flag::FORCE_VIDEO_HEADER_REPLACE];
    encoder.hevc[encoder_t::VUI_PARAMETERS] = encoder.hevc[encoder_t::VUI_PARAMETERS] && !config::sunshine.flags[config::flag::FORCE_VIDEO_HEADER_REPLACE];

    if (!encoder.h264[encoder_t::VUI_PARAMETERS]) {
      BOOST_LOG(warning) << encoder.name << ": h264 missing sps->vui parameters"sv;
    }
    if (encoder.hevc[encoder_t::PASSED] && !encoder.hevc[encoder_t::VUI_PARAMETERS]) {
      BOOST_LOG(warning) << encoder.name << ": hevc missing sps->vui parameters"sv;
    }

    fg.disable();
    return true;
  }

  /// Beam: launches and the early probe before the first session (beam/encoder_warmup.h)
  /// never test encoders at the same time.
  static beam::encoder_capabilities::publication_t advertised_encoder_capabilities;
  static bool encoder_capabilities_initialized = false;  ///< Accessed only under probe_lock.

#ifdef _WIN32
  struct encoder_environment_t {
    display_device::EnumeratedDeviceList displays;
    std::string output;
    std::string adapter;
    std::string capture;
    std::string encoder;
    int hevc_mode;
    int av1_mode;

    bool operator==(const encoder_environment_t &) const = default;
  };

  // Accessed only under probe_lock. Kept only for a successful probe that ran
  // against a known display environment and a current DXGI factory.
  static std::optional<encoder_environment_t> validated_encoder_environment;

  static encoder_environment_t encoder_environment(display_device::EnumeratedDeviceList displays) {
    std::ranges::sort(displays, {}, &display_device::EnumeratedDevice::m_device_id);
    return {std::move(displays), config::video.output_name, config::video.adapter_name, config::video.capture,
            config::video.encoder, config::video.hevc_mode, config::video.av1_mode};
  }
#endif

  beam::encoder_capabilities::snapshot_t encoder_capabilities() {
    return advertised_encoder_capabilities.load();
  }

  /// Read probing state only while probe_lock is held; HTTP readers use the publication above.
  static beam::encoder_capabilities::snapshot_t encoder_capabilities_unlocked() {
    using beam::encoder_capabilities::backend_e;
    auto backend = backend_e::unknown;
    if (chosen_encoder == &software) backend = backend_e::software;
    else if (chosen_encoder) {
      const auto name = chosen_encoder->name;
      if (name == "nvenc"sv) backend = backend_e::nvenc;
      else if (name == "quicksync"sv) backend = backend_e::quicksync;
      else if (name == "amdvce"sv || name == "amf"sv) backend = backend_e::amf;
      else backend = backend_e::hardware;
    }
    return {active_hevc_mode, active_av1_mode, last_encoder_probe_supported_ref_frames_invalidation,
            last_encoder_probe_supported_yuv444_for_codec, beam_independent_displays_supported(), backend};
  }

  static int probe_encoders_unlocked() {
    // Restart encoder selection
    auto previous_encoder = chosen_encoder;
    chosen_encoder = nullptr;
    active_hevc_mode = config::video.hevc_mode;
    active_av1_mode = config::video.av1_mode;
    last_encoder_probe_supported_ref_frames_invalidation = false;

#ifdef BEAM_RUST_HOST
    const auto configured = std::ranges::find_if(encoders, [](const auto *encoder) {
      return encoder->name == config::video.encoder;
    }) - encoders.begin();
    const auto previous = std::ranges::find(encoders, previous_encoder) - encoders.begin();
    std::exception_ptr probe_error;
    BOOST_LOG(info) << "// Testing for available encoders, this may generate errors. You can safely ignore those errors. //"sv;
    const auto selected = beam_encoder_select(
      encoders.size(), configured, previous, {active_hevc_mode, active_av1_mode}, &probe_error,
      [](void *context, std::size_t index, bool expect_failure) noexcept -> beam_encoder_probe_result {
        auto &error = *static_cast<std::exception_ptr *>(context);
        if (error) return {};
        auto &encoder = *encoders[index];
        try {
          if (!validate_encoder(encoder, expect_failure)) return {};
          const auto supported_mode = [](const auto &codec) -> int {
            if (!codec[encoder_t::PASSED]) return 1;
            return codec[encoder_t::DYNAMIC_RANGE] ? 3 : 2;
          };
          return {{supported_mode(encoder.hevc), supported_mode(encoder.av1)}, true};
        } catch (...) {
          error = std::current_exception();
          return {};
        }
      }
    );
    if (probe_error) std::rethrow_exception(probe_error);
    if (!config::video.encoder.empty() && (selected.index == encoders.size() || selected.index != configured)) {
      BOOST_LOG(error) << "Couldn't find any working encoder matching ["sv << config::video.encoder << ']';
    }
    if (selected.index < encoders.size()) {
      chosen_encoder = encoders[selected.index];
      const bool hevc_downgraded = active_hevc_mode >= 2 && selected.modes.hevc < active_hevc_mode;
      const bool av1_downgraded = active_av1_mode >= 2 && selected.modes.av1 < active_av1_mode;
      if (hevc_downgraded || av1_downgraded) {
        BOOST_LOG(warning) << "Encoder ["sv << chosen_encoder->name << "] cannot meet the configured codec or HDR requirements"sv;
      }
      active_hevc_mode = selected.modes.hevc;
      active_av1_mode = selected.modes.av1;
    }
#else
    auto encoder_list = encoders;
    auto adjust_encoder_constraints = [&](encoder_t *encoder) {
      // If we can't satisfy both the encoder and codec requirement, prefer the encoder over codec support
      if (active_hevc_mode == 3 && !encoder->hevc[encoder_t::DYNAMIC_RANGE]) {
        BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support HEVC Main10 on this system"sv;
        active_hevc_mode = 0;
      } else if (active_hevc_mode == 2 && !encoder->hevc[encoder_t::PASSED]) {
        BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support HEVC on this system"sv;
        active_hevc_mode = 0;
      }

      if (active_av1_mode == 3 && !encoder->av1[encoder_t::DYNAMIC_RANGE]) {
        BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support AV1 Main10 on this system"sv;
        active_av1_mode = 0;
      } else if (active_av1_mode == 2 && !encoder->av1[encoder_t::PASSED]) {
        BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support AV1 on this system"sv;
        active_av1_mode = 0;
      }
    };

    if (!config::video.encoder.empty()) {
      // If there is a specific encoder specified, use it if it passes validation
      KITTY_WHILE_LOOP(auto pos = std::begin(encoder_list), pos != std::end(encoder_list), {
        auto encoder = *pos;

        if (encoder->name == config::video.encoder) {
          // Remove the encoder from the list entirely if it fails validation
          if (!validate_encoder(*encoder, previous_encoder && previous_encoder != encoder)) {
            pos = encoder_list.erase(pos);
            break;
          }

          // We will return an encoder here even if it fails one of the codec requirements specified by the user
          adjust_encoder_constraints(encoder);

          chosen_encoder = encoder;
          break;
        }

        pos++;
      });

      if (chosen_encoder == nullptr) {
        BOOST_LOG(error) << "Couldn't find any working encoder matching ["sv << config::video.encoder << ']';
      }
    }

    BOOST_LOG(info) << "// Testing for available encoders, this may generate errors. You can safely ignore those errors. //"sv;

    // If we haven't found an encoder yet, but we want one with specific codec support, search for that now.
    if (chosen_encoder == nullptr && (active_hevc_mode >= 2 || active_av1_mode >= 2)) {
      KITTY_WHILE_LOOP(auto pos = std::begin(encoder_list), pos != std::end(encoder_list), {
        auto encoder = *pos;

        // Remove the encoder from the list entirely if it fails validation
        if (!validate_encoder(*encoder, previous_encoder && previous_encoder != encoder)) {
          pos = encoder_list.erase(pos);
          continue;
        }

        // Skip it if it doesn't support the specified codec at all
        if ((active_hevc_mode >= 2 && !encoder->hevc[encoder_t::PASSED]) ||
            (active_av1_mode >= 2 && !encoder->av1[encoder_t::PASSED])) {
          pos++;
          continue;
        }

        // Skip it if it doesn't support HDR on the specified codec
        if ((active_hevc_mode == 3 && !encoder->hevc[encoder_t::DYNAMIC_RANGE]) ||
            (active_av1_mode == 3 && !encoder->av1[encoder_t::DYNAMIC_RANGE])) {
          pos++;
          continue;
        }

        chosen_encoder = encoder;
        break;
      });

      if (chosen_encoder == nullptr) {
        BOOST_LOG(error) << "Couldn't find any working encoder that meets HEVC/AV1 requirements"sv;
      }
    }

    // If no encoder was specified or the specified encoder was unusable, keep trying
    // the remaining encoders until we find one that passes validation.
    if (chosen_encoder == nullptr) {
      KITTY_WHILE_LOOP(auto pos = std::begin(encoder_list), pos != std::end(encoder_list), {
        auto encoder = *pos;

        // If we've used a previous encoder and it's not this one, we expect this encoder to
        // fail to validate. It will use a slightly different order of checks to more quickly
        // eliminate failing encoders.
        if (!validate_encoder(*encoder, previous_encoder && previous_encoder != encoder)) {
          pos = encoder_list.erase(pos);
          continue;
        }

        // We will return an encoder here even if it fails one of the codec requirements specified by the user
        adjust_encoder_constraints(encoder);

        chosen_encoder = encoder;
        break;
      });
    }

#endif
    if (chosen_encoder == nullptr) {
      const auto output_name {display_device::map_output_name(config::video.output_name)};
      BOOST_LOG(fatal) << "Unable to find display or encoder during startup."sv;
      if (!config::video.adapter_name.empty() || !output_name.empty()) {
        BOOST_LOG(fatal) << "Please ensure your manually chosen GPU and monitor are connected and powered on."sv;
      } else {
        BOOST_LOG(fatal) << "Please check that a display is connected and powered on."sv;
      }
      return -1;
    }

    BOOST_LOG(info);
    BOOST_LOG(info) << "// Ignore any errors mentioned above, they are not relevant. //"sv;
    BOOST_LOG(info);

    auto &encoder = *chosen_encoder;

    last_encoder_probe_supported_ref_frames_invalidation = (encoder.flags & REF_FRAMES_INVALIDATION);
    last_encoder_probe_supported_yuv444_for_codec[0] = encoder.h264[encoder_t::PASSED] &&
                                                       encoder.h264[encoder_t::YUV444];
    last_encoder_probe_supported_yuv444_for_codec[1] = encoder.hevc[encoder_t::PASSED] &&
                                                       encoder.hevc[encoder_t::YUV444];
    last_encoder_probe_supported_yuv444_for_codec[2] = encoder.av1[encoder_t::PASSED] &&
                                                       encoder.av1[encoder_t::YUV444];

    BOOST_LOG(debug) << "------  h264 ------"sv;
    for (int x = 0; x < encoder_t::MAX_FLAGS; ++x) {
      auto flag = (encoder_t::flag_e) x;
      BOOST_LOG(debug) << encoder_t::from_flag(flag) << (encoder.h264[flag] ? ": supported"sv : ": unsupported"sv);
    }
    BOOST_LOG(debug) << "-------------------"sv;
    BOOST_LOG(info) << "Found H.264 encoder: "sv << encoder.h264.name << " ["sv << encoder.name << ']';

    if (encoder.hevc[encoder_t::PASSED]) {
      BOOST_LOG(debug) << "------  hevc ------"sv;
      for (int x = 0; x < encoder_t::MAX_FLAGS; ++x) {
        auto flag = (encoder_t::flag_e) x;
        BOOST_LOG(debug) << encoder_t::from_flag(flag) << (encoder.hevc[flag] ? ": supported"sv : ": unsupported"sv);
      }
      BOOST_LOG(debug) << "-------------------"sv;

      BOOST_LOG(info) << "Found HEVC encoder: "sv << encoder.hevc.name << " ["sv << encoder.name << ']';
    }

    if (encoder.av1[encoder_t::PASSED]) {
      BOOST_LOG(debug) << "------  av1 ------"sv;
      for (int x = 0; x < encoder_t::MAX_FLAGS; ++x) {
        auto flag = (encoder_t::flag_e) x;
        BOOST_LOG(debug) << encoder_t::from_flag(flag) << (encoder.av1[flag] ? ": supported"sv : ": unsupported"sv);
      }
      BOOST_LOG(debug) << "-------------------"sv;

      BOOST_LOG(info) << "Found AV1 encoder: "sv << encoder.av1.name << " ["sv << encoder.name << ']';
    }

    if (active_hevc_mode == 0) {
      active_hevc_mode = encoder.hevc[encoder_t::PASSED] ? (encoder.hevc[encoder_t::DYNAMIC_RANGE] ? 3 : 2) : 1;
    }

    if (active_av1_mode == 0) {
      active_av1_mode = encoder.av1[encoder_t::PASSED] ? (encoder.av1[encoder_t::DYNAMIC_RANGE] ? 3 : 2) : 1;
    }

    return 0;
  }

  static int probe_encoders_and_publish_unlocked() {
    if (!encoder_capabilities_initialized) {
      // Configuration is parsed before the first startup probe. Preserve that original
      // initial advertisement even when no connected display can be probed yet.
      advertised_encoder_capabilities.publish_after_probe(0, encoder_capabilities_unlocked());
      encoder_capabilities_initialized = true;
    }
#ifdef _WIN32
    auto environment = encoder_environment(display_device::enumerate_devices());
    if (!allow_encoder_probing(environment.displays)) {
      validated_encoder_environment.reset();
      return -1;
    }

    // Start tracking DXGI before the startup probe, so driver or adapter
    // changes during probing also invalidate the result.
    const bool graphics_changed = platf::needs_encoder_reenumeration();
    const bool boot_complete = std::chrono::milliseconds(GetTickCount64()) >= beam::encoder_warmup::boot_settled;
    const bool cacheable = boot_complete && !environment.displays.empty();
#ifdef BEAM_RUST_HOST
    const bool reuse_probe = chosen_encoder && beam_encoder_reuse_probe(
      boot_complete, !environment.displays.empty(), graphics_changed, validated_encoder_environment == environment,
      chosen_encoder->flags & ALWAYS_REPROBE, chosen_encoder->name == config::video.encoder);
#else
    const bool reuse_probe = cacheable && chosen_encoder && !(chosen_encoder->flags & ALWAYS_REPROBE) && !graphics_changed &&
                             validated_encoder_environment == environment;
#endif
    if (reuse_probe) {
      BOOST_LOG(debug) << "Beam: reusing encoder probe for the current display configuration"sv;
      return 0;
    }
    validated_encoder_environment.reset();
#else
    if (!allow_encoder_probing()) {
      return -1;
    }
    if (chosen_encoder && !(chosen_encoder->flags & ALWAYS_REPROBE) && !platf::needs_encoder_reenumeration()) {
      return 0;
    }
#endif
    const auto result = probe_encoders_unlocked();
#ifdef _WIN32
    if (result == 0 && cacheable && !platf::needs_encoder_reenumeration() &&
        encoder_environment(display_device::enumerate_devices()) == environment) {
      validated_encoder_environment = std::move(environment);
    }
#endif
    advertised_encoder_capabilities.publish_after_probe(result, encoder_capabilities_unlocked());
    return result;
  }

  int probe_encoders() {
    std::lock_guard probe_guard {probe_lock};
    return probe_encoders_and_publish_unlocked();
  }

  int probe_encoders_ahead() {
    std::lock_guard probe_guard {probe_lock};
    const auto hevc_mode = active_hevc_mode;
    const auto av1_mode = active_av1_mode;
    const auto ref_frames_invalidation = last_encoder_probe_supported_ref_frames_invalidation;
    const auto yuv444 = last_encoder_probe_supported_yuv444_for_codec;
    const auto result = probe_encoders_and_publish_unlocked();
    if (result) {
      // Keep advertising what the last good probe found; no encoder is chosen now,
      // so the next launch probes again exactly as without the early probe.
      active_hevc_mode = hevc_mode;
      active_av1_mode = av1_mode;
      last_encoder_probe_supported_ref_frames_invalidation = ref_frames_invalidation;
      last_encoder_probe_supported_yuv444_for_codec = yuv444;
    }
    return result;
  }

  // Linux only declaration
  typedef int (*vaapi_init_avcodec_hardware_input_buffer_fn)(platf::avcodec_encode_device_t *encode_device, AVBufferRef **hw_device_buf);

  util::Either<avcodec_buffer_t, int> vaapi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    // If an egl hwdevice
    if (encode_device->data) {
      if (((vaapi_init_avcodec_hardware_input_buffer_fn) encode_device->data)(encode_device, &hw_device_buf)) {
        return -1;
      }

      return hw_device_buf;
    }

    auto render_device = config::video.adapter_name.empty() ? nullptr : config::video.adapter_name.c_str();

    auto status = av_hwdevice_ctx_create(&hw_device_buf, AV_HWDEVICE_TYPE_VAAPI, render_device, nullptr, 0);
    if (status < 0) {
      char string[AV_ERROR_MAX_STRING_SIZE];
      BOOST_LOG(error) << "Failed to create a VAAPI device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
      return -1;
    }

    return hw_device_buf;
  }

  util::Either<avcodec_buffer_t, int> cuda_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    auto status = av_hwdevice_ctx_create(&hw_device_buf, AV_HWDEVICE_TYPE_CUDA, nullptr, nullptr, 1 /* AV_CUDA_USE_PRIMARY_CONTEXT */);
    if (status < 0) {
      char string[AV_ERROR_MAX_STRING_SIZE];
      BOOST_LOG(error) << "Failed to create a CUDA device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
      return -1;
    }

    return hw_device_buf;
  }

  util::Either<avcodec_buffer_t, int> vt_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    auto status = av_hwdevice_ctx_create(&hw_device_buf, AV_HWDEVICE_TYPE_VIDEOTOOLBOX, nullptr, nullptr, 0);
    if (status < 0) {
      char string[AV_ERROR_MAX_STRING_SIZE];
      BOOST_LOG(error) << "Failed to create a VideoToolbox device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
      return -1;
    }

    return hw_device_buf;
  }

#ifdef _WIN32
}

void do_nothing(void *) {
}

namespace video {
  util::Either<avcodec_buffer_t, int> dxgi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t ctx_buf {av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA)};
    auto ctx = (AVD3D11VADeviceContext *) ((AVHWDeviceContext *) ctx_buf->data)->hwctx;

    std::fill_n((std::uint8_t *) ctx, sizeof(AVD3D11VADeviceContext), 0);

    auto device = (ID3D11Device *) encode_device->data;

    device->AddRef();
    ctx->device = device;

    ctx->lock_ctx = (void *) 1;
    ctx->lock = do_nothing;
    ctx->unlock = do_nothing;

    auto err = av_hwdevice_ctx_init(ctx_buf.get());
    if (err) {
      char err_str[AV_ERROR_MAX_STRING_SIZE] {0};
      BOOST_LOG(error) << "Failed to create FFMpeg hardware device context: "sv << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, err);

      return err;
    }

    return ctx_buf;
  }
#endif

  int start_capture_async_named(capture_thread_async_ctx_t &capture_thread_ctx, const std::string &name) {
    capture_thread_ctx.encoder_p = chosen_encoder;
    capture_thread_ctx.stop_requested.store(false, std::memory_order_relaxed);

#ifdef BEAM_RUST_HOST
    capture_thread_ctx.subscribers.reset(subscriptions::beam_capture_subscribers_create(&capture_subscriber_operations));
#else
    capture_thread_ctx.capture_ctx_queue = std::make_shared<safe::queue_t<capture_ctx_t>>(30);
#endif

    capture_thread_ctx.capture_thread = std::thread {
      captureThread,
      std::ref(capture_thread_ctx),
      name
    };

    return 0;
  }

  int start_capture_async(capture_thread_async_ctx_t &ctx) {
    return start_capture_async_named(ctx, {});
  }

  void end_capture_async(capture_thread_async_ctx_t &capture_thread_ctx) {
    capture_thread_ctx.request_stop();

    capture_thread_ctx.capture_thread.join();
  }

  int start_capture_sync(capture_thread_sync_ctx_t &ctx) {
    std::thread {&captureThreadSync}.detach();
    return 0;
  }

  void end_capture_sync(capture_thread_sync_ctx_t &ctx) {
  }

  platf::mem_type_e map_base_dev_type(AVHWDeviceType type) {
    switch (type) {
      case AV_HWDEVICE_TYPE_D3D11VA:
        return platf::mem_type_e::dxgi;
      case AV_HWDEVICE_TYPE_VAAPI:
        return platf::mem_type_e::vaapi;
      case AV_HWDEVICE_TYPE_CUDA:
        return platf::mem_type_e::cuda;
      case AV_HWDEVICE_TYPE_NONE:
        return platf::mem_type_e::system;
      case AV_HWDEVICE_TYPE_VIDEOTOOLBOX:
        return platf::mem_type_e::videotoolbox;
      default:
        return platf::mem_type_e::unknown;
    }

    return platf::mem_type_e::unknown;
  }

  platf::pix_fmt_e map_pix_fmt(AVPixelFormat fmt) {
    switch (fmt) {
      case AV_PIX_FMT_VUYX:
        return platf::pix_fmt_e::ayuv;
      case AV_PIX_FMT_XV30:
        return platf::pix_fmt_e::y410;
      case AV_PIX_FMT_YUV420P10:
        return platf::pix_fmt_e::yuv420p10;
      case AV_PIX_FMT_YUV420P:
        return platf::pix_fmt_e::yuv420p;
      case AV_PIX_FMT_NV12:
        return platf::pix_fmt_e::nv12;
      case AV_PIX_FMT_P010:
        return platf::pix_fmt_e::p010;
      default:
        return platf::pix_fmt_e::unknown;
    }

    return platf::pix_fmt_e::unknown;
  }

}  // namespace video
