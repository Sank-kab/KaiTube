// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/native_player.hpp"
#include "newpipe/audio_sink.hpp"
#include "newpipe/http_client.hpp"
#include "newpipe/log.hpp"
#include "newpipe/native_text.hpp"
#include "newpipe/resume_store.hpp"
#include "newpipe/settings_store.hpp"
#include "newpipe/ui_text.hpp"
#include <SDL2/SDL.h>
#ifdef __SWITCH__
#include <switch.h>
#include <switch2/video/decoder.h>
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <future>
#include <iomanip>
#include <locale>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace newpipe {
namespace {
using Wall = std::chrono::steady_clock;
using Packet = std::shared_ptr<AVPacket>;
using Frame = std::shared_ptr<AVFrame>;
static Packet packet_new() {
  return Packet(av_packet_alloc(), [](AVPacket *p) { av_packet_free(&p); });
}
static Frame frame_new() {
  return Frame(av_frame_alloc(), [](AVFrame *p) { av_frame_free(&p); });
}
static std::string av_error(int rc) {
  char s[AV_ERROR_MAX_STRING_SIZE];
  av_strerror(rc, s, sizeof(s));
  return s;
}
static std::string time_text(double seconds) {
  int s = std::max(0, static_cast<int>(seconds));
  char text[32];
  if (s >= 3600)
    std::snprintf(text, sizeof(text), "%d:%02d:%02d", s / 3600, s / 60 % 60,
                  s % 60);
  else
    std::snprintf(text, sizeof(text), "%d:%02d", s / 60, s % 60);
  return text;
}
static std::string speed_text(double rate) {
  std::ostringstream oss;
  oss.imbue(std::locale::classic());
  oss << rate << "x";
  return oss.str();
}
template <class T> class Queue {
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<T> data_;
  size_t limit_;
  bool closed_ = false;

public:
  explicit Queue(size_t limit) : limit_(limit) {}
  bool push(T value, const std::atomic_bool &stop) {
    std::unique_lock<std::mutex> l(mutex_);
    cv_.wait(l,
             [&] { return data_.size() < limit_ || stop.load() || closed_; });
    if (stop || closed_)
      return false;
    data_.push_back(std::move(value));
    cv_.notify_all();
    return true;
  }
  bool pop(T &value, const std::atomic_bool &stop) {
    std::unique_lock<std::mutex> l(mutex_);
    cv_.wait(l, [&] { return !data_.empty() || closed_ || stop.load(); });
    if (stop || data_.empty())
      return false;
    value = std::move(data_.front());
    data_.pop_front();
    cv_.notify_all();
    return true;
  }
  bool take(T &value) {
    std::lock_guard<std::mutex> l(mutex_);
    if (data_.empty())
      return false;
    value = std::move(data_.front());
    data_.pop_front();
    cv_.notify_all();
    return true;
  }
  bool front(T &value) {
    std::lock_guard<std::mutex> l(mutex_);
    if (data_.empty())
      return false;
    value = data_.front();
    return true;
  }
  size_t size() {
    std::lock_guard<std::mutex> l(mutex_);
    return data_.size();
  }
  void reset() {
    std::lock_guard<std::mutex> l(mutex_); data_.clear();closed_=false;cv_.notify_all();
  }
  void close() {
    std::lock_guard<std::mutex> l(mutex_);
    closed_ = true;
    cv_.notify_all();
  }
};
#ifdef __SWITCH__
struct HwDecoderOwner {
  VideoDecoder decoder{};
  std::mutex mutex;
  std::atomic<int> held_frames{0};
  bool open = false;
  ~HwDecoderOwner() {
    if (open) {
      videoDecoderClose(&decoder);
      open = false;
    }
  }
};
struct HwFrameRef {
  std::shared_ptr<HwDecoderOwner> owner;
  VideoFrame raw{};
  AVColorRange color_range = AVCOL_RANGE_UNSPECIFIED;
  AVColorSpace colorspace = AVCOL_SPC_UNSPECIFIED;
  AVRational sar{1, 1};
  ~HwFrameRef() {
    if (owner && owner->open) {
      {
        std::lock_guard<std::mutex> lock(owner->mutex);
        videoDecoderReleaseFrame(&owner->decoder, &raw);
      }
      owner->held_frames.fetch_sub(1);
    }
  }
};
#endif
struct Video {
  Frame frame;
#ifdef __SWITCH__
  std::shared_ptr<HwFrameRef> hw_frame;
#endif
  double pts = 0;
};
struct PCM {
  std::vector<int16_t> samples;
  double pts = 0;
  double rate = 1.0;
};
struct Input {
  NativeMediaInput source;
  AVFormatContext *format = nullptr;
  AVIOContext *io = nullptr;
  std::atomic_bool *stop = nullptr;
  int video = -1, audio = -1;
  ~Input() {
    avformat_close_input(&format);
    if (io) {
      av_freep(&io->buffer);
      avio_context_free(&io);
    }
  }
  static int read(void *p, uint8_t *data, int size) {
    auto &i = *static_cast<Input *>(p);
    if (*i.stop)
      return AVERROR_EXIT;
    try {
      int64_t n =
          i.source.read(i.source.cookie, reinterpret_cast<char *>(data), size);
      return n > 0     ? static_cast<int>(n)
             : n == -2 ? AVERROR_EXIT
             : n < 0   ? AVERROR(EIO)
                       : AVERROR_EOF;
    } catch (...) {
      return AVERROR(EIO);
    }
  }
  static int64_t seek(void *p, int64_t off, int whence) {
    auto &i = *static_cast<Input *>(p);
    if (*i.stop)
      return AVERROR_EXIT;
    return i.source.seek(i.source.cookie, off, whence);
  }
  static int interrupt(void *p) {
    return static_cast<Input *>(p)->stop->load() ? 1 : 0;
  }
  bool open(std::string &error) {
    format = avformat_alloc_context();
    if (!format) {
      error = "No demux memory";
      return false;
    }
    const bool is_manifest =
        !source.read &&
        (source.url.find(".m3u8") != std::string::npos ||
         source.url.find(".mpd") != std::string::npos ||
         source.url.find("/manifest/") != std::string::npos);
    const bool is_uhd =
        source.quality.find("2160") != std::string::npos ||
        source.quality.find("4K") != std::string::npos ||
        source.quality.find("1440") != std::string::npos;
    format->interrupt_callback = {interrupt, this};
    format->probesize =
        is_uhd ? (1024 * 1024) : is_manifest ? (512 * 1024) : (256 * 1024);
    format->max_analyze_duration =
        is_uhd ? 1500000 : is_manifest ? (1 * AV_TIME_BASE) : 800000;
    if (source.read) {
      auto *memory = static_cast<uint8_t *>(av_malloc(65536));
      if (!memory) {
        error = "No IO memory";
        return false;
      }
      io = avio_alloc_context(memory, 65536, 0, this, read, nullptr,
                              source.seek ? seek : nullptr);
      if (!io) {
        av_free(memory);
        error = "No IO context";
        return false;
      }
      // Skip eager MOV fragment-index scans over a growing cache, while
      // retaining the seek callback for positions already downloaded.
      format->flags |= AVFMT_FLAG_IGNIDX;
      format->pb = io;
      format->flags |= AVFMT_FLAG_CUSTOM_IO;
    }
    AVDictionary *options = nullptr;
    av_dict_set(&options, "tls_verify", "1", 0);
    av_dict_set(&options, "probesize",
                is_uhd ? "1048576" : is_manifest ? "524288" : "262144", 0);
    av_dict_set(&options, "analyzeduration",
                is_uhd ? "1500000" : is_manifest ? "1000000" : "800000", 0);
    if (!is_manifest && !is_uhd) {
      av_dict_set(&options, "fpsprobesize", "0", 0);
    }
    if (source.read) {
      av_dict_set(&options, "use_mfra_for", "0", 0);
    } else {
      av_dict_set(&options, "http_persistent", "1", 0);
      av_dict_set(&options, "multiple_requests", "1", 0);
      av_dict_set(&options, "reconnect", "1", 0);
      av_dict_set(&options, "reconnect_streamed", "1", 0);
      av_dict_set(&options, "reconnect_delay_max", "3", 0);
    }
#ifdef __SWITCH__
    av_dict_set(&options, "ca_file", "romfs:/certs/cacert.pem", 0);
#endif
    av_dict_set(&options, "rw_timeout", is_uhd ? "12000000" : "8000000", 0);
    if (!source.user_agent.empty())
      av_dict_set(&options, "user_agent", source.user_agent.c_str(), 0);
    if (!source.referer.empty())
      av_dict_set(&options, "referer", source.referer.c_str(), 0);
    int rc = avformat_open_input(
        &format, source.read ? nullptr : source.url.c_str(), nullptr, &options);
    av_dict_free(&options);
    if (rc >= 0)
      rc = avformat_find_stream_info(format, nullptr);
    if(rc>=0) {
      bool incomplete=format->nb_streams==0;
      for(unsigned i=0;i<format->nb_streams;++i) {
        auto* par=format->streams[i]->codecpar;
        incomplete=incomplete || par->codec_id==AV_CODEC_ID_NONE ||
          (par->codec_type==AVMEDIA_TYPE_VIDEO && (par->width<=0 || par->height<=0)) ||
          (par->codec_type==AVMEDIA_TYPE_AUDIO && par->sample_rate<=0);
      }
      if(incomplete && (!source.cancelled || !source.cancelled->load())) {
        format->probesize=5*1024*1024;format->max_analyze_duration=5*AV_TIME_BASE;
        rc=avformat_find_stream_info(format,nullptr);
      }
    }
    if (rc < 0) {
      error = "Open media: " + av_error(rc);
      return false;
    }
    video = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    audio = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    return true;
  }
};
struct CaptionsState {
  std::mutex mutex;
  std::vector<CaptionCue> cues;
  std::string status;
  std::atomic<int> generation{0};
};

// Shared audio tempo + resample pipeline (always outputs 48 kHz packed stereo S16).
// Used by both Player::audio_loop() and process_audio_speed_test_pcm().
class AudioFilterPipeline {
  AVFilterGraph *graph_ = nullptr;
  AVFilterContext *source_ = nullptr;
  AVFilterContext *sink_ = nullptr;
  Frame filtered_ = frame_new();
  int configured_rate_hz_ = 0;
  int configured_fmt_ = AV_SAMPLE_FMT_NONE;
  std::string configured_layout_;
  double configured_tempo_ = 1.0;
  int64_t in_samples_ = 0;

  static int16_t clamp_float_to_s16(double v) {
    const double clamped = std::clamp(v, -1.0, 1.0);
    const double scaled = clamped * 32767.0;
    return static_cast<int16_t>(std::lround(scaled));
  }

  static bool extract_stereo_s16(const AVFrame *f, std::vector<int16_t> &out) {
    if (!f || f->nb_samples <= 0 || !f->data[0])
      return false;
    const int n = f->nb_samples;
    const int ch = f->ch_layout.nb_channels;
    out.resize(static_cast<size_t>(n) * 2);
    if (f->format == AV_SAMPLE_FMT_S16 && ch == 2) {
      const auto *src = reinterpret_cast<const int16_t *>(f->data[0]);
      out.assign(src, src + static_cast<size_t>(n) * 2);
      return true;
    }
    if (f->format == AV_SAMPLE_FMT_S16 && ch == 1) {
      const auto *src = reinterpret_cast<const int16_t *>(f->data[0]);
      for (int i = 0; i < n; ++i) {
        out[static_cast<size_t>(i) * 2] = src[i];
        out[static_cast<size_t>(i) * 2 + 1] = src[i];
      }
      return true;
    }
    if (f->format == AV_SAMPLE_FMT_S16P && ch >= 1) {
      const auto *l = reinterpret_cast<const int16_t *>(f->data[0]);
      const auto *r =
          (ch >= 2 && f->data[1]) ? reinterpret_cast<const int16_t *>(f->data[1]) : l;
      for (int i = 0; i < n; ++i) {
        out[static_cast<size_t>(i) * 2] = l[i];
        out[static_cast<size_t>(i) * 2 + 1] = r[i];
      }
      return true;
    }
    if (f->format == AV_SAMPLE_FMT_FLT && ch >= 1) {
      const auto *src = reinterpret_cast<const float *>(f->data[0]);
      for (int i = 0; i < n; ++i) {
        const float lv = src[static_cast<size_t>(i) * ch];
        const float rv =
            ch >= 2 ? src[static_cast<size_t>(i) * ch + 1] : lv;
        out[static_cast<size_t>(i) * 2] = clamp_float_to_s16(lv);
        out[static_cast<size_t>(i) * 2 + 1] = clamp_float_to_s16(rv);
      }
      return true;
    }
    if (f->format == AV_SAMPLE_FMT_FLTP && ch >= 1) {
      const auto *l = reinterpret_cast<const float *>(f->data[0]);
      const auto *r =
          (ch >= 2 && f->data[1]) ? reinterpret_cast<const float *>(f->data[1]) : l;
      for (int i = 0; i < n; ++i) {
        out[static_cast<size_t>(i) * 2] = clamp_float_to_s16(l[i]);
        out[static_cast<size_t>(i) * 2 + 1] = clamp_float_to_s16(r[i]);
      }
      return true;
    }
    return false;
  }

  static std::string describe_layout(AVFrame *decoded) {
    if (decoded->ch_layout.nb_channels <= 0) {
      av_channel_layout_default(&decoded->ch_layout, 2);
    } else if (decoded->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
      const int nb = decoded->ch_layout.nb_channels;
      av_channel_layout_uninit(&decoded->ch_layout);
      av_channel_layout_default(&decoded->ch_layout, nb);
    }
    char buf[128]{};
    if (av_channel_layout_describe(&decoded->ch_layout, buf, sizeof(buf)) < 0 ||
        buf[0] == '\0') {
      return decoded->ch_layout.nb_channels == 1 ? "mono" : "stereo";
    }
    return buf;
  }

public:
  ~AudioFilterPipeline() { reset(); }

  void reset() {
    avfilter_graph_free(&graph_);
    source_ = nullptr;
    sink_ = nullptr;
    configured_rate_hz_ = 0;
    configured_fmt_ = AV_SAMPLE_FMT_NONE;
    configured_layout_.clear();
    in_samples_ = 0;
  }

  bool active() const { return graph_ != nullptr && source_ != nullptr && sink_ != nullptr; }
  double current_rate() const { return configured_tempo_; }

  bool needs_rebuild(AVFrame *decoded, double desired_rate) const {
    if (!active())
      return true;
    if (std::abs(desired_rate - configured_tempo_) > 0.001)
      return true;
    if (decoded->sample_rate != configured_rate_hz_ ||
        decoded->format != configured_fmt_)
      return true;
    return describe_layout(decoded) != configured_layout_;
  }

  bool configure(AVFrame *decoded, double desired_rate, std::string &error) {
    reset();
    if (!filtered_) {
      error = "No audio frame memory";
      return false;
    }
    const double clamped_rate = std::clamp(desired_rate, 0.5, 2.0);
    const std::string layout = describe_layout(decoded);
    const char *fmt_name =
        av_get_sample_fmt_name(static_cast<AVSampleFormat>(decoded->format));
    if (!fmt_name || decoded->sample_rate <= 0) {
      error = "Invalid decoded audio parameters";
      return false;
    }

    graph_ = avfilter_graph_alloc();
    if (!graph_) {
      error = "No audio graph memory";
      return false;
    }

    std::string args =
        "time_base=1/" + std::to_string(decoded->sample_rate) +
        ":sample_rate=" + std::to_string(decoded->sample_rate) +
        ":sample_fmt=" + fmt_name +
        ":channel_layout=" + layout;
    int rc = avfilter_graph_create_filter(
        &source_, avfilter_get_by_name("abuffer"), "source", args.c_str(),
        nullptr, graph_);
    if (rc >= 0) {
      rc = avfilter_graph_create_filter(
          &sink_, avfilter_get_by_name("abuffersink"), "sink", nullptr,
          nullptr, graph_);
    }

    AVFilterInOut *in = avfilter_inout_alloc();
    AVFilterInOut *out = avfilter_inout_alloc();
    if (!in || !out) {
      avfilter_inout_free(&in);
      avfilter_inout_free(&out);
      reset();
      error = "Audio filter memory";
      return false;
    }
    out->name = av_strdup("in");
    out->filter_ctx = source_;
    out->pad_idx = 0;
    in->name = av_strdup("out");
    in->filter_ctx = sink_;
    in->pad_idx = 0;

    std::string filters;
    if (std::abs(clamped_rate - 1.0) < 0.001) {
      filters =
          "aresample=48000,aformat=sample_fmts=s16:channel_layouts=stereo:sample_rates=48000";
    } else {
      // Resample to canonical 48 kHz packed float stereo BEFORE atempo so
      // WSOLA overlap-add always operates in full float headroom without
      // planar/rate quirks, then convert cleanly to 48 kHz packed stereo S16.
      std::ostringstream tempo;
      tempo.imbue(std::locale::classic());
      tempo << std::fixed << std::setprecision(4) << clamped_rate;
      filters =
          "aresample=48000,"
          "aformat=sample_fmts=flt:channel_layouts=stereo:sample_rates=48000,"
          "atempo=" + tempo.str() + ","
          "aformat=sample_fmts=s16:channel_layouts=stereo:sample_rates=48000";
    }

    if (rc >= 0)
      rc = avfilter_graph_parse_ptr(graph_, filters.c_str(), &in, &out, nullptr);
    avfilter_inout_free(&in);
    avfilter_inout_free(&out);
    if (rc >= 0)
      rc = avfilter_graph_config(graph_, nullptr);
    if (rc < 0) {
      reset();
      error = "Audio filters: " + av_error(rc);
      return false;
    }

    configured_rate_hz_ = decoded->sample_rate;
    configured_fmt_ = decoded->format;
    configured_layout_ = layout;
    configured_tempo_ = clamped_rate;
    in_samples_ = 0;
    return true;
  }

  template <class EmitFn>
  bool drain(EmitFn &&emit, std::string &error) {
    if (!active())
      return true;
    while (true) {
      int rc = av_buffersink_get_frame(sink_, filtered_.get());
      if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF)
        return true;
      if (rc < 0) {
        error = "Audio filter output: " + av_error(rc);
        return false;
      }
      std::vector<int16_t> pcm;
      const int nb_samples = filtered_->nb_samples;
      const bool ok = extract_stereo_s16(filtered_.get(), pcm);
      av_frame_unref(filtered_.get());
      if (!ok) {
        error = "Unexpected filtered audio format";
        return false;
      }
      if (nb_samples > 0 && !emit(std::move(pcm), nb_samples, configured_tempo_)) {
        return false;
      }
    }
  }

  template <class EmitFn>
  bool push_frame(AVFrame *decoded, EmitFn &&emit, std::string &error) {
    if (!active()) {
      error = "Audio filter not configured";
      return false;
    }
    // Use strictly monotonic sample-counter PTS into abuffer (time_base=1/sr)
    // so negative Opus pre-skip or 1ms container jitter never perturbs aresample/atempo.
    decoded->pts = in_samples_;
    in_samples_ += decoded->nb_samples;
    int rc = av_buffersrc_add_frame_flags(source_, decoded,
                                          AV_BUFFERSRC_FLAG_KEEP_REF);
    if (rc < 0) {
      error = "Audio filter input: " + av_error(rc);
      return false;
    }
    return drain(std::forward<EmitFn>(emit), error);
  }

  template <class EmitFn>
  bool flush(EmitFn &&emit, std::string &error) {
    if (!active())
      return true;
    int rc = av_buffersrc_add_frame_flags(source_, nullptr, 0);
    if (rc < 0 && rc != AVERROR_EOF) {
      error = "Audio filter flush: " + av_error(rc);
      return false;
    }
    return drain(std::forward<EmitFn>(emit), error);
  }
};
class Player {
  SDL_Window *window_;
  NativeMediaInput source_;
  NativePlaybackState local_, &state_;
  SDL_Renderer *renderer_ = nullptr;
  SDL_Texture *texture_ = nullptr;
  std::unique_ptr<NativeText> text_;
  int texture_w_ = 0, texture_h_ = 0;
  bool texture_planar_ = false;
  SwsContext *scaler_ = nullptr;
  AVCodecContext *video_ = nullptr, *audio_ = nullptr;
  Input media_, external_;
  Input *audio_input_ = nullptr;
  Queue<Packet> video_packets_{128}, audio_packets_{256};
  Queue<Video> pictures_{8};
  Queue<std::shared_ptr<PCM>> sounds_{48};
  std::atomic_bool stop_{false}, video_done_{false}, audio_done_{false};
  std::mutex error_mutex_;
  std::string error_;
  std::thread demux_, extra_demux_, video_thread_, audio_thread_;
  AudioSink sink_;
  bool has_audio_ = false, started_ = false, paused_ = false, quit_ = false,
       restarting_ = false;
  std::shared_ptr<PCM> pending_audio_;
  size_t audio_offset_ = 0;
  bool audio_flushed_ = false;
  bool has_displayed_ = false;
  int displayed_w_ = 0, displayed_h_ = 0;
  AVRational displayed_sar_{1, 1};
  double displayed_pts_ = 0, duration_ = 0, clock_base_ = 0, position_ = 0;
  double origin_ = 0;
  Wall::time_point wall_base_, pause_start_,
      hud_until_ = Wall::now() + std::chrono::seconds(4);
  Wall::time_point notice_until_{}, volume_until_{};
  std::atomic<double> rate_{1.0};
  double active_clock_rate_ = 1.0;
  struct ClockSegment {
    uint64_t sample_start = 0;
    double pts_base = 0;
    double rate = 1.0;
  };
  std::deque<ClockSegment> clock_segments_;
  bool sponsorblock_enabled_ = false;
  bool sponsor_polled_ = false;
  std::vector<bool> skipped_segments_;
  float volume_ = 1;
  bool menu_ = false;
  std::atomic<int> decoder_mode_{0};
  std::atomic<uint64_t> decoded_frames_{0}, video_read_ms_{0}, video_read_slow_{0};
  uint64_t upload_us_ = 0;
  Uint32 texture_format_ = 0;
  int menu_row_ = 0, quality_choice_ = 0, initial_quality_choice_ = 0,
      speed_choice_ = 2, caption_choice_ = -1;
  std::thread caption_thread_;
  std::mutex caption_job_mutex_;
  std::condition_variable caption_job_cv_;
  bool caption_stop_ = false;
  int caption_pending_ = -2, caption_pending_generation_ = 0;
  // 0 = Auto (capped to video's max available height), followed by ascending
  // available heights for the active video (fallback: 360..2160).
  std::vector<int> qualities_{0, 360, 720, 1080, 1440, 2160};
  inline static constexpr double speeds_[7] = {0.5, 0.75, 1, 1.25,
                                               1.5, 1.75, 2};
  static constexpr int kMenuRows = 4;
  std::string notice_;
  uint64_t frames_ = 0, dropped_ = 0;
  bool first_audio_ = false, audio_tail_ = false;
  bool rebuffering_ = false;
  Wall::time_point rebuffer_start_{}, loop_started_{};
  bool scrubbing_ = false, dragging_seek_ = false;
  double seek_preview_ = 0, pending_seek_ = -1;
  bool seeking_ = false, seek_frame_pending_ = false, controls_hidden_ = false;
  double tail_clock_ = 0;
  Wall::time_point tail_wall_;
  std::shared_ptr<CaptionsState> captions_ = std::make_shared<CaptionsState>();
#ifdef __SWITCH__
  PadState pad_{};
  bool a_released_ = false;
  AppletOperationMode last_op_mode_ = AppletOperationMode_Handheld;
#endif
  void set_error(const std::string &message) {
    std::lock_guard<std::mutex> l(error_mutex_);
    if (error_.empty())
      error_ = message;
  }
  void clear_error() {
    std::lock_guard<std::mutex> l(error_mutex_);
    error_.clear();
  }
  std::string get_error() {
    std::lock_guard<std::mutex> l(error_mutex_);
    return error_;
  }
  void set_cancelled(bool value) {
    if (source_.cancelled)
      source_.cancelled->store(value);
    if (source_.audio && source_.audio->cancelled)
      source_.audio->cancelled->store(value);
  }
  void show_notice(const std::string &message, int seconds = 3) {
    notice_ = message;
    notice_until_ = Wall::now() + std::chrono::seconds(seconds);
  }
  void check_operation_mode() {
#ifdef __SWITCH__
    const AppletOperationMode mode = appletGetOperationMode();
    if (mode != last_op_mode_) {
      last_op_mode_ = mode;
      const int target_w = mode == AppletOperationMode_Console ? 1920 : 1280;
      const int target_h = mode == AppletOperationMode_Console ? 1080 : 720;
      logf("player3: operation mode changed -> %dx%d", target_w, target_h);
      SDL_SetWindowSize(window_, target_w, target_h);
    }
#endif
  }
  bool fail(const std::string &message) {
    set_error(message);
    stop_ = true;
    set_cancelled(true);
    wake();
    logf("player3: error %s", message.c_str());
    return false;
  }
  void wake() {
    video_packets_.close();
    audio_packets_.close();
    pictures_.close();
    sounds_.close();
  }
  bool codec(Input &input, int index, AVCodecContext **out) {
    const auto *parameters = input.format->streams[index]->codecpar;
    const auto *c = avcodec_find_decoder(parameters->codec_id);
    if (!c)
      return fail("Codec unavailable");
    *out = avcodec_alloc_context3(c);
    if (!*out)
      return fail("No codec memory");
    int rc = avcodec_parameters_to_context(*out, parameters);
    (*out)->thread_count = 4;
    if (rc >= 0)
      rc = avcodec_open2(*out, c, nullptr);
    logf("player3: codec=%s rc=%d", c->name, rc);
    return rc >= 0 || fail(av_error(rc));
  }
  void demux(Input *input, bool video, bool audio) {
    while (!stop_) {
      auto p = packet_new();
      if (!p) {
        fail("No packet memory");
        break;
      }
      auto read_start=Wall::now();
      int rc = av_read_frame(input->format, p.get());
      if(video){auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(Wall::now()-read_start).count();video_read_ms_+=ms;if(ms>100)++video_read_slow_;}
      if (rc == AVERROR_EOF)
        break;
      if (rc < 0) {
        if (!stop_)
          fail("Read media: " + av_error(rc));
        break;
      }
      if (video && p->stream_index == input->video) {
        if (!video_packets_.push(p, stop_))
          break;
      } else if (audio && p->stream_index == input->audio) {
        if (!audio_packets_.push(p, stop_))
          break;
      }
    }
    if (video)
      video_packets_.close();
    if (audio)
      audio_packets_.close();
  }
  double pts(AVFrame *f, Input &input, int index) {
    if (f->best_effort_timestamp == AV_NOPTS_VALUE)
      return state_.start;
    return f->best_effort_timestamp *
               av_q2d(input.format->streams[index]->time_base) -
           origin_;
  }
  bool push_picture(Frame f, double timestamp) {
    if (timestamp + 0.001 < state_.start)
      return true;
    ++decoded_frames_;
    Video v;
    v.frame = std::move(f);
    v.pts = timestamp;
    return pictures_.push(std::move(v), stop_);
  }
#ifdef __SWITCH__
  bool push_hw_picture(std::shared_ptr<HwFrameRef> ref, double timestamp) {
    if (timestamp + 0.001 < state_.start)
      return true;
    ++decoded_frames_;
    Video v;
    v.hw_frame = std::move(ref);
    v.pts = timestamp;
    return pictures_.push(std::move(v), stop_);
  }
#endif
  void video_loop() {
    std::vector<Packet> replay_packets;
#ifdef __SWITCH__
    const bool hw_codec = video_->codec_id == AV_CODEC_ID_H264 ||
                          video_->codec_id == AV_CODEC_ID_VP9 ||
                          video_->codec_id == AV_CODEC_ID_AV1;
    const bool is_10bit = video_->pix_fmt == AV_PIX_FMT_YUV420P10LE ||
                          video_->pix_fmt == AV_PIX_FMT_YUV420P10BE ||
                          video_->pix_fmt == AV_PIX_FMT_P010LE ||
                          video_->pix_fmt == AV_PIX_FMT_P010BE;
    // Always attempt Switch 2 hardware decoding by default for 8-bit H.264/VP9/AV1,
    // silently falling back to 4-thread software decode if 10-bit or HW fails/stalls.
    if (hw_codec && !is_10bit &&
        (video_->height >= 360 || video_->codec_id == AV_CODEC_ID_AV1)) {
      if (hardware_video(replay_packets)) {
        video_done_ = true;
        pictures_.close();
        return;
      }
      if (stop_) {
        video_done_ = true;
        pictures_.close();
        return;
      }
    } else if (is_10bit) {
      logf("player3: 10-bit stream (pix_fmt=%d), using software decoder",
           static_cast<int>(video_->pix_fmt));
    }
#endif
    decoder_mode_ = 1;
    logf("player3: software video decoder (threads=%d replay=%zu)",
         video_->thread_count, replay_packets.size());
    Frame frame = frame_new();
    if (!frame) {
      fail("No video frame memory");
      video_done_ = true;
      pictures_.close();
      return;
    }
    Packet p;
    auto receive = [&]() {
      while (!stop_) {
        int rc = avcodec_receive_frame(video_, frame.get());
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF)
          return true;
        if (rc < 0)
          return fail("Video decode: " + av_error(rc));
        Frame copy(av_frame_clone(frame.get()),
                   [](AVFrame *f) { av_frame_free(&f); });
        double t = pts(frame.get(), media_, media_.video);
        av_frame_unref(frame.get());
        if (!copy)
          return fail("No video frame memory");
        if (!push_picture(std::move(copy), t))
          return false;
      }
      return false;
    };
    auto feed = [&](const Packet &pkt) {
      int rc = avcodec_send_packet(video_, pkt.get());
      if (rc < 0) {
        fail("Video packet: " + av_error(rc));
        return false;
      }
      return receive();
    };
    bool sw_ok = true;
    for (const auto &rp : replay_packets) {
      if (stop_ || !feed(rp)) {
        sw_ok = false;
        break;
      }
    }
    replay_packets.clear();
    while (sw_ok && video_packets_.pop(p, stop_)) {
      if (!feed(p)) {
        sw_ok = false;
        break;
      }
    }
    if (sw_ok && !stop_) {
      avcodec_send_packet(video_, nullptr);
      receive();
    }
    video_done_ = true;
    pictures_.close();
  }
#ifdef __SWITCH__
  bool hardware_video(std::vector<Packet> &replay_packets) {
    ViddecCodec hw_codec = ViddecCodec_H264;
    ViddecTilingMode tiling = ViddecTilingMode_PitchLinear;
    bool use_h264_bsf = false;
    if (video_->codec_id == AV_CODEC_ID_H264) {
      hw_codec = ViddecCodec_H264;
      tiling = ViddecTilingMode_PitchLinear;
      use_h264_bsf = true;
    } else if (video_->codec_id == AV_CODEC_ID_VP9) {
      hw_codec = ViddecCodec_Vp9;
      tiling = ViddecTilingMode_PitchLinear;
    } else if (video_->codec_id == AV_CODEC_ID_AV1) {
      hw_codec = ViddecCodec_Av1;
      tiling = ViddecTilingMode_BlockLinear;
    } else {
      return false;
    }

    AVBSFContext *filter = nullptr;
    if (use_h264_bsf) {
      const AVBitStreamFilter *spec = av_bsf_get_by_name("h264_mp4toannexb");
      if (!spec || av_bsf_alloc(spec, &filter) < 0)
        return false;
      avcodec_parameters_copy(filter->par_in,
                              media_.format->streams[media_.video]->codecpar);
      filter->time_base_in = media_.format->streams[media_.video]->time_base;
      if (av_bsf_init(filter) < 0) {
        av_bsf_free(&filter);
        return false;
      }
    }

    auto owner = std::make_shared<HwDecoderOwner>();
    VideoDecoderConfig cfg{};
    cfg.codec = hw_codec;
    cfg.width = static_cast<u32>(video_->width);
    cfg.height = static_cast<u32>(video_->height);
    cfg.tiling = tiling;
    double fps = av_q2d(av_guess_frame_rate(
        media_.format, media_.format->streams[media_.video], nullptr));
    u64 pixels = std::max<u64>(1, static_cast<u64>(cfg.width) * cfg.height);
    u32 max_fps = static_cast<u32>(
        std::clamp<u64>(VIDEO_DECODER_PIXEL_RATE / pixels, 1,
                        VIDEO_DECODER_MAX_FRAME_RATE));
    cfg.frame_rate = static_cast<u32>(
        std::clamp(std::ceil(fps > 0 ? fps : 30.0), 1.0,
                   static_cast<double>(max_fps)));
    // Always request 6 output images (even at 1440p/4K) and cap zero-copy held
    // surfaces to image_count - 2 so >=2 surfaces always remain free in HW.
    cfg.image_count = 6;
    if (filter) {
      cfg.codec_config = filter->par_out->extradata;
      cfg.codec_config_size = filter->par_out->extradata_size;
    }
    cfg.max_sample_size = std::max<u64>(16 * 1024 * 1024, pixels * 3 / 2);
    logf("player3: VideoDecoder create begin codec=%d tiling=%d %ux%u %ufps imgs=%u",
         static_cast<int>(cfg.codec), static_cast<int>(cfg.tiling), cfg.width,
         cfg.height, cfg.frame_rate, cfg.image_count);
    Result rc = videoDecoderCreate(&owner->decoder, &cfg);
    if (R_FAILED(rc) && cfg.image_count > 4) {
      logf("player3: VideoDecoder create imgs=%u failed rc=0x%08x, retrying with imgs=4",
           cfg.image_count, rc);
      cfg.image_count = 4;
      rc = videoDecoderCreate(&owner->decoder, &cfg);
    }
    logf("player3: VideoDecoder create end rc=0x%08x imgs=%u", rc, cfg.image_count);
    if (R_FAILED(rc)) {
      av_bsf_free(&filter);
      log_line("player3: hardware unavailable, using software");
      return false;
    }
    owner->open = true;
    decoder_mode_ = 2;
    const int max_zero_copy_held =
        std::max(1, static_cast<int>(cfg.image_count) - 2);
    bool eos = false;
    size_t count = 0;
    size_t submitted = 0;
    bool have_first_submit = false;
    Wall::time_point first_submit_at{};
    std::vector<Packet> hw_probe_packets;
    bool hw_error_before_first = false;
    std::string hw_error_msg;

    auto on_hw_error = [&](const std::string &msg) -> bool {
      if (count == 0) {
        hw_error_before_first = true;
        hw_error_msg = msg;
        logf("player3: HW error before first frame (%s), will fall back to SW",
             msg.c_str());
        return false;
      }
      return fail(msg);
    };

    auto drain = [&]() -> bool {
      while (!stop_) {
        VideoFrame raw{};
        Result r = 0;
        {
          std::lock_guard<std::mutex> lock(owner->mutex);
          r = videoDecoderGetFrame(&owner->decoder, &raw, 0);
        }
        if (R_FAILED(r)) {
          if (r == KERNELRESULT(TimedOut))
            break;
          return on_hw_error("Hardware get frame: " + std::to_string(r));
        }
        double t = raw.timestamp_ns / 1e9 - origin_;
        eos = raw.end_of_stream;
        ++count;
        if (count == 1 && !hw_probe_packets.empty()) {
          hw_probe_packets.clear();
          hw_probe_packets.shrink_to_fit();
        }
        if (raw.tiling == ViddecTilingMode_PitchLinear && raw.planes[0] &&
            raw.planes[1] && owner->held_frames.load() < max_zero_copy_held) {
          owner->held_frames.fetch_add(1);
          auto ref = std::make_shared<HwFrameRef>();
          ref->owner = owner;
          ref->raw = raw;
          ref->color_range = video_->color_range;
          ref->colorspace = video_->colorspace;
          ref->sar = video_->sample_aspect_ratio;
          if (!push_hw_picture(std::move(ref), t))
            return false;
        } else {
          Frame f = frame_new();
          if (!f) {
            std::lock_guard<std::mutex> lock(owner->mutex);
            videoDecoderReleaseFrame(&owner->decoder, &raw);
            return on_hw_error("No hardware frame memory");
          }
          f->format = AV_PIX_FMT_NV12;
          f->color_range = video_->color_range;
          f->colorspace = video_->colorspace;
          f->width = raw.width;
          f->height = raw.height;
          f->sample_aspect_ratio = video_->sample_aspect_ratio;
          if (av_frame_get_buffer(f.get(), 64) < 0) {
            std::lock_guard<std::mutex> lock(owner->mutex);
            videoDecoderReleaseFrame(&owner->decoder, &raw);
            return on_hw_error("Hardware frame memory");
          }
          {
            std::lock_guard<std::mutex> lock(owner->mutex);
            r = videoDecoderCopyFrame(&owner->decoder, &raw, f->data[0],
                                      f->linesize[0], f->data[1],
                                      f->linesize[1]);
            videoDecoderReleaseFrame(&owner->decoder, &raw);
          }
          if (R_FAILED(r))
            return on_hw_error("Hardware frame copy: " + std::to_string(r));
          if (!push_picture(std::move(f), t))
            return false;
        }
      }
      return !stop_;
    };

    auto submit = [&](AVPacket *p, bool last) -> bool {
      int64_t timestamp = p->pts == AV_NOPTS_VALUE ? p->dts : p->pts;
      if (timestamp == AV_NOPTS_VALUE)
        timestamp = 0;
      int64_t ns = av_rescale_q(
          timestamp, media_.format->streams[media_.video]->time_base,
          AVRational{1, 1000000000});
      if (!have_first_submit) {
        have_first_submit = true;
        first_submit_at = Wall::now();
      }
      const auto submit_wait_start = Wall::now();
      while (!stop_) {
        if (!drain())
          return false;
        Result r = 0;
        {
          std::lock_guard<std::mutex> lock(owner->mutex);
          r = videoDecoderSubmit(&owner->decoder, p->data, p->size, ns, last, 0);
        }
        if (R_SUCCEEDED(r)) {
          ++submitted;
          if (!drain())
            return false;
          if (count == 0 &&
              (submitted >= 32 ||
               std::chrono::duration_cast<std::chrono::milliseconds>(
                   Wall::now() - first_submit_at)
                       .count() > 2500)) {
            return on_hw_error(
                "Hardware decoder produced no frames after startup probe");
          }
          return true;
        }
        if (r != KERNELRESULT(TimedOut) && r != VIDDEC_RESULT_SUBMIT_BUSY)
          return on_hw_error("Hardware submit: " + std::to_string(r));
        const auto waited_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                Wall::now() - submit_wait_start)
                .count();
        if (count == 0 && waited_ms > 1500) {
          return on_hw_error("Hardware submit timed out before first frame");
        }
        if (count > 0 && waited_ms > 4000 && owner->held_frames.load() == 0 &&
            pictures_.size() == 0) {
          return fail("Hardware decoder stalled mid-stream");
        }
        SDL_Delay(1);
      }
      return false;
    };

    Packet p, held;
    bool ok = true;
    auto push_packet_for_submit = [&](Packet pkt) -> bool {
      if (held && !submit(held.get(), false))
        return false;
      held = std::move(pkt);
      return true;
    };
    auto filtered = [&]() -> bool {
      while (!stop_) {
        auto out = packet_new();
        if (!out)
          return on_hw_error("No filtered packet memory");
        int r = av_bsf_receive_packet(filter, out.get());
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
          return true;
        if (r < 0)
          return on_hw_error("AVC bitstream filter");
        if (!push_packet_for_submit(std::move(out)))
          return false;
      }
      return false;
    };

    while (video_packets_.pop(p, stop_)) {
      if (count == 0 && hw_probe_packets.size() < 64) {
        hw_probe_packets.push_back(p);
      }
      if (filter) {
        if (av_bsf_send_packet(filter, p.get()) < 0 || !filtered()) {
          ok = false;
          break;
        }
      } else {
        if (!push_packet_for_submit(std::move(p))) {
          ok = false;
          break;
        }
      }
    }
    if (ok && !stop_) {
      if (filter) {
        av_bsf_send_packet(filter, nullptr);
        ok = filtered();
      }
      if (ok && held)
        ok = submit(held.get(), true);
      auto deadline = Wall::now() + std::chrono::seconds(2);
      while (ok && !stop_ && !eos && Wall::now() < deadline) {
        ok = drain();
        SDL_Delay(1);
      }
    }
    av_bsf_free(&filter);
    logf("player3: hardware video exit frames=%zu ok=%d", count, ok ? 1 : 0);
    if (!stop_ && count == 0) {
      logf("player3: hardware produced 0 frames (%s), falling back to software",
           hw_error_msg.empty() ? "no output" : hw_error_msg.c_str());
      replay_packets = std::move(hw_probe_packets);
      return false;
    }
    return true;
  }
#endif
  void audio_loop() {
    AudioFilterPipeline pipeline;
    double cursor = 0;
    double expected_in_pts = 0;
    bool cursor_set = false;
    Frame decoded = frame_new();
    if (!decoded) {
      fail("No audio frame memory");
      audio_done_ = true;
      sounds_.close();
      return;
    }

    auto emit_pcm = [&](std::vector<int16_t> samples, int nb_samples,
                        double filter_rate) -> bool {
      if (stop_)
        return false;
      const double start = cursor;
      cursor += nb_samples / 48000.0 * filter_rate;
      const int skip =
          start < state_.start
              ? std::min(nb_samples,
                         static_cast<int>(std::ceil(
                             (state_.start - start) / filter_rate * 48000.0)))
              : 0;
      if (skip < nb_samples) {
        auto pcm = std::make_shared<PCM>();
        pcm->pts = start + skip / 48000.0 * filter_rate;
        pcm->rate = filter_rate;
        if (skip > 0) {
          pcm->samples.assign(samples.begin() + static_cast<std::ptrdiff_t>(skip) * 2,
                              samples.end());
        } else {
          pcm->samples = std::move(samples);
        }
        if (!sounds_.push(std::move(pcm), stop_))
          return false;
      }
      return true;
    };

    Packet p;
    auto receive = [&]() {
      while (!stop_) {
        int rc = avcodec_receive_frame(audio_, decoded.get());
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF)
          return true;
        if (rc < 0)
          return fail("Audio decode: " + av_error(rc));
        const double desired_rate = rate_.load();
        std::string filter_err;
        if (pipeline.needs_rebuild(decoded.get(), desired_rate)) {
          if (pipeline.active()) {
            if (!pipeline.flush(emit_pcm, filter_err)) {
              av_frame_unref(decoded.get());
              return stop_ ? false : fail(filter_err);
            }
          }
          if (!pipeline.configure(decoded.get(), desired_rate, filter_err)) {
            av_frame_unref(decoded.get());
            return fail(filter_err);
          }
          if (!cursor_set || decoded->best_effort_timestamp != AV_NOPTS_VALUE) {
            cursor = pts(decoded.get(), *audio_input_, audio_input_->audio);
            expected_in_pts = cursor;
            cursor_set = true;
          }
        } else if (decoded->best_effort_timestamp != AV_NOPTS_VALUE) {
          const double frame_pts =
              pts(decoded.get(), *audio_input_, audio_input_->audio);
          const double drift = frame_pts - expected_in_pts;
          if (std::abs(drift) > 0.25) {
            logf("player3: audio PTS discontinuity drift=%.3fs, resyncing",
                 drift);
            cursor += drift;
            expected_in_pts = frame_pts;
          }
        }
        if (decoded->sample_rate > 0) {
          expected_in_pts +=
              static_cast<double>(decoded->nb_samples) / decoded->sample_rate;
        }
        const bool pushed =
            pipeline.push_frame(decoded.get(), emit_pcm, filter_err);
        av_frame_unref(decoded.get());
        if (!pushed)
          return stop_ ? false : fail(filter_err);
      }
      return false;
    };
    while (audio_packets_.pop(p, stop_)) {
      int rc = avcodec_send_packet(audio_, p.get());
      if (rc < 0) {
        fail("Audio packet: " + av_error(rc));
        break;
      }
      if (!receive())
        break;
    }
    if (!stop_) {
      avcodec_send_packet(audio_, nullptr);
      receive();
      if (pipeline.active() && cursor_set) {
        std::string flush_err;
        pipeline.flush(emit_pcm, flush_err);
      }
    }
    pipeline.reset();
    audio_done_ = true;
    sounds_.close();
  }
  double media_clock() {
    if (!started_)
      return state_.start;
    if (paused_ || rebuffering_)
      return position_;
    if (has_audio_) {
      const uint64_t played = sink_.played();
      while (clock_segments_.size() > 1 &&
             played >= clock_segments_[1].sample_start) {
        clock_segments_.pop_front();
      }
      double audio_clock = clock_base_;
      if (!clock_segments_.empty()) {
        const auto &seg = clock_segments_.front();
        const uint64_t delta =
            played >= seg.sample_start ? played - seg.sample_start : 0;
        active_clock_rate_ = seg.rate;
        audio_clock = seg.pts_base + delta / 48000.0 * seg.rate;
      }
      if (audio_done_ && sounds_.size() == 0 && !pending_audio_ &&
          sink_.queued() == 0) {
        if (!audio_tail_) {
          audio_tail_ = true;
          tail_clock_ = audio_clock;
          tail_wall_ = Wall::now();
        }
        return tail_clock_ +
               std::chrono::duration<double>(Wall::now() - tail_wall_).count() *
                   active_clock_rate_;
      }
      return audio_clock;
    }
    return clock_base_ +
           std::chrono::duration<double>(Wall::now() - wall_base_).count() *
               active_clock_rate_;
  }
  void apply_live_speed(double new_speed) {
    if (std::abs(new_speed - state_.speed) < 0.001)
      return;
    const double now_pos = media_clock();
    state_.speed = new_speed;
    rate_.store(new_speed);
    if (!has_audio_) {
      clock_base_ = now_pos;
      wall_base_ = Wall::now();
      active_clock_rate_ = new_speed;
    } else if (audio_tail_) {
      tail_clock_ = now_pos;
      tail_wall_ = Wall::now();
      active_clock_rate_ = new_speed;
    }
    logf("player3: live speed -> %.2fx", new_speed);
  }
  void restart(double time, int quality = -1) {
    double target = std::max(0.0, time);
    if (duration_ > 0)
      target = std::min(target, std::max(0.0, duration_ - 0.1));
    if (quality < 0 && source_.buffered_ratio && duration_ > 0) {
      double limit = source_.buffered_ratio() * duration_;
      if (limit < duration_ - 0.1 && target > std::max(0.0, limit - 1)) {
        show_notice(newpipe::ui("Posizione non ancora nel buffer"), 3);
        hud_until_ = Wall::now() + std::chrono::seconds(3);
        return;
      }
    }
    if (quality < 0) {
      pending_seek_ = target;
      scrubbing_ = false;
      dragging_seek_ = false;
      menu_ = false;
      return;
    }
    state_.restart_at = target;
    state_.requested_height = quality;
    restarting_ = true;
    quit_ = true;
  }
  void caption(int index) {
    state_.caption_index = index;
    auto state = captions_;
    int generation = ++state->generation;
    {
      std::lock_guard<std::mutex> l(state->mutex);
      state->cues.clear();
      state->status = index < 0 ? "" : newpipe::ui("Caricamento sottotitoli...");
    }
    if (index < 0 || index >= static_cast<int>(source_.captions.size()))
      return;
    {
      std::lock_guard<std::mutex> lock(caption_job_mutex_);
      caption_pending_ = index;
      caption_pending_generation_ = generation;
    }
    if (!caption_thread_.joinable())
      caption_thread_ = std::thread([this] {
        HttpCancelScope cancel_scope(&stop_);
        for (;;) {
          int index, generation;
          {
            std::unique_lock<std::mutex> lock(caption_job_mutex_);
            caption_job_cv_.wait(lock, [this] {
              return caption_stop_ || caption_pending_ != -2;
            });
            if (caption_stop_)
              return;
            index = caption_pending_;
            generation = caption_pending_generation_;
            caption_pending_ = -2;
          }
          auto state = captions_;

          std::vector<CaptionCue> cues;
          std::string error;
          try {
            log_line("captions: fetch begin");
            HttpsHttpClient client;
            auto body = client.get(caption_url_with_format(source_.captions[index].url,"json3"));
            if (body)
              cues = parse_captions(*body);
            if(cues.empty()&&state->generation==generation) {
              auto fallback=client.get(caption_url_with_format(source_.captions[index].url,"vtt"));
              if(fallback)cues=parse_captions(*fallback);
            }
            if (cues.empty()) error = newpipe::ui("Caricamento sottotitoli non riuscito");
            logf("captions: fetch end cues=%zu", cues.size());
          } catch (const std::exception &) {
            error = newpipe::ui("Errore nel caricamento dei sottotitoli");
            log_line("captions: parse/request exception");
          }
          std::lock_guard<std::mutex> lock(state->mutex);
          if (state->generation == generation) {
            state->cues = std::move(cues);
            state->status = error;
          }
        }
      });
    caption_job_cv_.notify_one();
  }
  int auto_target_height() const {
#ifdef __SWITCH__
    return appletGetOperationMode() == AppletOperationMode_Console ? 2160 : 1080;
#else
    return 2160;
#endif
  }
  static std::vector<int> build_available_qualities(
      const std::vector<int> &raw_heights, const std::string &current_quality) {
    auto is_standard = [](int h) {
      return h == 360 || h == 720 || h == 1080 || h == 1440 || h == 2160;
    };
    std::vector<int> discrete;
    for (int h : raw_heights) {
      if (is_standard(h) &&
          std::find(discrete.begin(), discrete.end(), h) == discrete.end()) {
        discrete.push_back(h);
      }
    }
    if (discrete.empty()) {
      return {0, 360, 720, 1080, 1440, 2160};
    }
    // Ensure the currently playing height (if standard) is always selectable.
    int active_h = 0;
    if (current_quality.find("2160") != std::string::npos ||
        current_quality.find("4K") != std::string::npos)
      active_h = 2160;
    else if (current_quality.find("1440") != std::string::npos)
      active_h = 1440;
    else if (current_quality.find("1080") != std::string::npos)
      active_h = 1080;
    else if (current_quality.find("720") != std::string::npos)
      active_h = 720;
    else if (current_quality.find("360") != std::string::npos)
      active_h = 360;
    if (is_standard(active_h) &&
        std::find(discrete.begin(), discrete.end(), active_h) == discrete.end()) {
      discrete.push_back(active_h);
    }
    std::sort(discrete.begin(), discrete.end());
    std::vector<int> out;
    out.reserve(discrete.size() + 1);
    out.push_back(0);
    out.insert(out.end(), discrete.begin(), discrete.end());
    return out;
  }
  int current_quality_index() const {
    int active_h = 0;
    if (source_.quality.find("2160") != std::string::npos ||
        source_.quality.find("4K") != std::string::npos)
      active_h = 2160;
    else if (source_.quality.find("1440") != std::string::npos)
      active_h = 1440;
    else if (source_.quality.find("1080") != std::string::npos)
      active_h = 1080;
    else if (source_.quality.find("720") != std::string::npos)
      active_h = 720;
    else if (source_.quality.find("360") != std::string::npos)
      active_h = 360;
    if (active_h > 0) {
      for (size_t i = 1; i < qualities_.size(); ++i) {
        if (qualities_[i] == active_h)
          return static_cast<int>(i);
      }
    }
    return 0;
  }
  std::string quality_option_label(int index) const {
    if (index <= 0 || qualities_.empty()) {
      int effective = auto_target_height();
      if (qualities_.size() > 1) {
        effective = std::min(effective, qualities_.back());
      }
      return effective >= 2160 ? "Auto (4K)"
                               : ("Auto (" + std::to_string(effective) + "p)");
    }
    const int clamped =
        std::clamp(index, 0, static_cast<int>(qualities_.size()) - 1);
    const int h = qualities_[static_cast<size_t>(clamped)];
    return h >= 2160 ? "4K 2160p" : std::to_string(h) + "p";
  }
  bool menu_needs_restart() const {
    return quality_choice_ != initial_quality_choice_;
  }
  void begin_options() {
    quality_choice_ = current_quality_index();
    initial_quality_choice_ = quality_choice_;
    speed_choice_ = 2;
    for (int i = 0; i < 7; ++i)
      if (std::abs(speeds_[i] - state_.speed) < .01)
        speed_choice_ = i;
    caption_choice_ = state_.caption_index;
    menu_row_ = std::clamp(menu_row_, 0, kMenuRows - 1);
  }
  void step_menu_value(int direction) {
    if (direction == 0)
      return;
    const int step = direction > 0 ? 1 : -1;
    if (menu_row_ == 0) {
      const int n = static_cast<int>(qualities_.size());
      if (n > 0) {
        quality_choice_ = (quality_choice_ + step + n) % n;
      }
    } else if (menu_row_ == 1) {
      const int next = std::clamp(speed_choice_ + step, 0, 6);
      if (next != speed_choice_) {
        speed_choice_ = next;
        apply_live_speed(speeds_[speed_choice_]);
      }
    } else if (menu_row_ == 2) {
      const int total = static_cast<int>(source_.captions.size()) + 1;
      const int cur = caption_choice_ + 1;
      const int next = (cur + step + total) % total;
      caption_choice_ = next - 1;
      caption(caption_choice_);
    } else if (menu_row_ == 3) {
      sponsorblock_enabled_ = !sponsorblock_enabled_;
    }
  }
  void apply_menu_and_close() {
    const bool quality_changed = quality_choice_ != initial_quality_choice_;
    menu_ = false;
    if (quality_changed && !qualities_.empty()) {
      const int clamped =
          std::clamp(quality_choice_, 0, static_cast<int>(qualities_.size()) - 1);
      restart(position_, qualities_[static_cast<size_t>(clamped)]);
    }
  }
  void cancel_menu() {
    quality_choice_ = initial_quality_choice_;
    menu_ = false;
  }
  bool controls_visible() const {
    return menu_ || scrubbing_ || (!controls_hidden_ && (paused_ || Wall::now()<hud_until_));
  }
  bool pump() {
    check_operation_mode();
    const bool visible_before_input=controls_visible();
    bool toggle = false, back = false, options = false, timeline = false, exit_now = false;
    int horizontal = 0, vertical = 0, seek_jump=0;
    bool activity=false;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      if(e.type==SDL_FINGERDOWN || e.type==SDL_MOUSEBUTTONDOWN || e.type==SDL_KEYDOWN || e.type==SDL_CONTROLLERBUTTONDOWN)activity=true;
      if (e.type == SDL_QUIT) {
        quit_ = true;
        state_.user_quit = true;
      }
      const bool controls_were_visible=controls_visible();
      bool press =
          e.type == SDL_FINGERDOWN ||
          (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT);
      bool move = e.type == SDL_FINGERMOTION || e.type == SDL_MOUSEMOTION;
      bool release =
          e.type == SDL_FINGERUP ||
          (e.type == SDL_MOUSEBUTTONUP && e.button.button == SDL_BUTTON_LEFT);
      if(press) {activity=true;hud_until_=Wall::now()+std::chrono::seconds(5);}
      if (press || move || release) {
        int ww = 1, hh = 1;
        SDL_GetWindowSize(window_, &ww, &hh);
        bool finger = e.type == SDL_FINGERDOWN || e.type == SDL_FINGERMOTION ||
                      e.type == SDL_FINGERUP;
        float x = finger ? e.tfinger.x
                  : e.type == SDL_MOUSEMOTION
                      ? e.motion.x / static_cast<float>(ww)
                      : e.button.x / static_cast<float>(ww);
        float y = finger ? e.tfinger.y
                  : e.type == SDL_MOUSEMOTION
                      ? e.motion.y / static_cast<float>(hh)
                      : e.button.y / static_cast<float>(hh);
        const float px=x*1280,py=y*720;
        if(press && !controls_were_visible)continue;
        if (menu_) {
          if (press) {
            if (px >= 240 && px <= 1040 && py >= 122 && py <= 548) {
              // Check vertical rows (0..3): y = 194 + i*60, h = 54.
              bool handled = false;
              for (int i = 0; i < kMenuRows; ++i) {
                const float ry = 194.0f + i * 60.0f;
                if (px >= 260 && px <= 1020 && py >= ry && py <= ry + 54.0f) {
                  menu_row_ = i;
                  if (px >= 636 && px <= 696) {
                    step_menu_value(-1);
                  } else if (px >= 948 && px <= 1008) {
                    step_menu_value(1);
                  } else if (px >= 696 && px <= 948 && i == 3) {
                    step_menu_value(1);
                  }
                  handled = true;
                  break;
                }
              }
              // Check Applica / Chiudi buttons (y = 444..490).
              if (!handled && py >= 444 && py <= 490) {
                if (px >= 694 && px <= 850) {
                  apply_menu_and_close();
                } else if (px >= 864 && px <= 1020) {
                  cancel_menu();
                }
              }
            } else {
              cancel_menu();
            }
          }
          continue;
        }
        if(press && y>.82f && y<.94f) {
          if(px<230)toggle=true;
          else if(px>=896) {
            menu_row_=px<1031?0:px<1141?1:2;
            begin_options();
            menu_=true;
            scrubbing_=false;
            dragging_seek_=false;
          } else if (duration_ > 0) {timeline=true;}
        }
        if (duration_ > 0 && press && y >= 1.0f - 52.0f / 720.0f) {
          dragging_seek_ = true;
          scrubbing_ = true;
        }
        if (duration_ > 0 && dragging_seek_) {
          seek_preview_ =
              std::clamp((x - 28.0 / 1280.0) / (1 - 56.0 / 1280.0), 0.0, 1.0) *
              std::max(0.0, duration_ - .1);
          if (release) {
            dragging_seek_ = false;
            restart(seek_preview_);
            if (restarting_)
              scrubbing_ = false;
          }
        }
      }
#ifndef __SWITCH__
      if(e.type==SDL_CONTROLLERAXISMOTION && (e.caxis.axis==SDL_CONTROLLER_AXIS_LEFTX || e.caxis.axis==SDL_CONTROLLER_AXIS_RIGHTX) && std::abs(e.caxis.value)>10000) {horizontal=e.caxis.value>0?1:-1;activity=true;}
      if(e.type==SDL_CONTROLLERAXISMOTION && (e.caxis.axis==SDL_CONTROLLER_AXIS_LEFTY || e.caxis.axis==SDL_CONTROLLER_AXIS_RIGHTY) && std::abs(e.caxis.value)>10000) {vertical=e.caxis.value>0?1:-1;activity=true;}
      if (e.type == SDL_KEYDOWN) {
        auto k = e.key.keysym.sym;
        seek_jump += k==SDLK_e?30:k==SDLK_q?-30:k==SDLK_l?10:k==SDLK_j?-10:0;
        back = back || (k == SDLK_ESCAPE);
        toggle = toggle || (k == SDLK_SPACE);
        options = options || (k == SDLK_x);
        timeline = timeline || (k == SDLK_y);
        if (k == SDLK_RIGHT) horizontal = 1;
        else if (k == SDLK_LEFT) horizontal = -1;
        if (k == SDLK_DOWN) vertical = 1;
        else if (k == SDLK_UP) vertical = -1;
      }
#endif
    }
#ifdef __SWITCH__
    if (!appletMainLoop()) {
      quit_ = true;
      state_.user_quit = true;
    }
    padUpdate(&pad_);
    u64 down = padGetButtonsDown(&pad_);
    if (!(padGetButtons(&pad_) & HidNpadButton_A))
      a_released_ = true;
    toggle |= (a_released_ && (down & HidNpadButton_A));
    back |= ((down & HidNpadButton_B) != 0);
    options |= ((down & HidNpadButton_X) != 0);
    timeline |= ((down & HidNpadButton_Y) != 0);
    exit_now |= ((down & HidNpadButton_Plus) != 0);
    if (down & HidNpadButton_Right) horizontal = 1;
    else if (down & HidNpadButton_Left) horizontal = -1;
    if (down & HidNpadButton_Down) vertical = 1;
    else if (down & HidNpadButton_Up) vertical = -1;
    activity=activity || down!=0;
    auto leftStick=padGetStickPos(&pad_,0),rightStick=padGetStickPos(&pad_,1);
    int axis=std::abs(leftStick.x)>=10000 ? leftStick.x : std::abs(rightStick.x)>=10000 ? rightStick.x : 0;
    if(axis && Wall::now()>=stick_repeat_) {
      horizontal=axis>0?1:-1;activity=true;
      stick_repeat_=Wall::now()+std::chrono::milliseconds(140);
    }
    if(!axis)stick_repeat_=Wall::time_point{};
    int yaxis=std::abs(leftStick.y)>=10000 ? leftStick.y : std::abs(rightStick.y)>=10000 ? rightStick.y : 0;
    if(yaxis && Wall::now()>=stick_v_repeat_) {
      // Switch analog stick +Y is Up, -Y is Down.
      vertical=yaxis>0?-1:1;activity=true;
      stick_v_repeat_=Wall::now()+std::chrono::milliseconds(140);
    }
    if(!yaxis)stick_v_repeat_=Wall::time_point{};
    seek_jump+=(down&HidNpadButton_R?10:0)-(down&HidNpadButton_L?10:0)
            +(down&HidNpadButton_ZR?30:0)-(down&HidNpadButton_ZL?30:0);

#endif
    if (exit_now) {
      quit_ = true;
      state_.user_quit = true;
      return false;
    }

    if (menu_) {
      if (back || options) {
        cancel_menu();
        hud_until_ = Wall::now() + std::chrono::seconds(3);
      } else {
        if (vertical) {
          menu_row_ = (menu_row_ + vertical + kMenuRows) % kMenuRows;
        }
        int step_dir = horizontal ? horizontal : (seek_jump > 0 ? 1 : seek_jump < 0 ? -1 : 0);
        if (step_dir) {
          step_menu_value(step_dir);
        }
        if (toggle) {
          apply_menu_and_close();
        }
        hud_until_ = Wall::now() + std::chrono::seconds(5);
      }
      return !quit_ && !stop_;
    }

    if(seek_jump && duration_ > 0) {
      if(!scrubbing_){scrubbing_=true;seek_preview_=position_;}
      seek_preview_=std::clamp(seek_preview_+seek_jump,0.0,std::max(0.0,duration_-.1));
    }

    if(activity && !back){controls_hidden_=false;hud_until_=Wall::now()+std::chrono::seconds(4);}
    if (back) {
      if(visible_before_input) {
        scrubbing_=false;dragging_seek_=false;
        controls_hidden_=true;hud_until_=Wall::time_point{};
      } else {
        quit_=true;
        state_.user_quit=true;
      }
    }
    if (timeline && duration_ > 0) {
      scrubbing_ = !scrubbing_;
      seek_preview_ = position_;
    }
    if (options) {
      begin_options();
      menu_ = true;
      scrubbing_ = false;
      dragging_seek_ = false;
      hud_until_ = Wall::now() + std::chrono::seconds(5);
      return !quit_ && !stop_;
    }
    if (scrubbing_) {
      if (horizontal)
        seek_preview_ = std::clamp(seek_preview_ + horizontal * 10, 0.0,
                                   std::max(0.0, duration_ - .1));
      if (toggle) {
        restart(seek_preview_);
        if (restarting_)
          scrubbing_ = false;
      }
      toggle = false;
    } else {
      if (horizontal && duration_>0) {scrubbing_=true;seek_preview_=std::clamp(position_+horizontal*10,0.0,std::max(0.0,duration_-.1));}
      if (vertical) {
        volume_ = std::clamp(volume_ - vertical * 0.05f, 0.0f, 1.0f);
        sink_.volume(volume_);
        volume_until_ = Wall::now() + std::chrono::milliseconds(2500);
      }
    }
    if (toggle && started_) {
      paused_ = !paused_;
      if (paused_) {
        rebuffering_ = false;
        if (has_audio_)
          sink_.pause(true);
        controls_hidden_ = false;
        pause_start_ = Wall::now();
      } else {
        auto paused_time = Wall::now() - pause_start_;
        controls_hidden_ = true;
        hud_until_ = Wall::time_point{};
        wall_base_ += paused_time;
        if (audio_tail_)
          tail_wall_ += paused_time;
        last_frame_at_ = Wall::now();
        if (has_audio_ && !rebuffering_)
          sink_.pause(false);
      }
    }
    if ((toggle && paused_) || horizontal || vertical)
      hud_until_ = Wall::now() + std::chrono::seconds(4);
    return !quit_ && !stop_;
  }
  int texture_mode_ = -1;
  bool ensure_texture(int w, int h, Uint32 pixel_format, bool planar,
                      SDL_YUV_CONVERSION_MODE mode) {
    if (!texture_ || texture_format_ != pixel_format || texture_w_ != w ||
        texture_h_ != h || texture_planar_ != planar || texture_mode_ != mode) {
      if (texture_)
        SDL_DestroyTexture(texture_);
      texture_ = SDL_CreateTexture(renderer_, pixel_format,
                                   SDL_TEXTUREACCESS_STREAMING, w, h);
      texture_format_ = pixel_format;
      texture_mode_ = mode;
      texture_w_ = w;
      texture_h_ = h;
      texture_planar_ = planar;
      if (!texture_)
        return fail(SDL_GetError());
    }
    return true;
  }
  bool upload(const Video &v) {
    const auto upload_start = Wall::now();
#ifdef __SWITCH__
    if (v.hw_frame) {
      const auto &hf = *v.hw_frame;
      const int fw = static_cast<int>(hf.raw.width);
      const int fh = static_cast<int>(hf.raw.height);
      SDL_YUV_CONVERSION_MODE mode =
          hf.color_range == AVCOL_RANGE_JPEG
              ? SDL_YUV_CONVERSION_JPEG
              : hf.colorspace == AVCOL_SPC_BT709
                    ? SDL_YUV_CONVERSION_BT709
                    : hf.colorspace == AVCOL_SPC_SMPTE170M ||
                              hf.colorspace == AVCOL_SPC_BT470BG
                          ? SDL_YUV_CONVERSION_BT601
                          : fh >= 720 ? SDL_YUV_CONVERSION_BT709
                                      : SDL_YUV_CONVERSION_BT601;
      SDL_SetYUVConversionMode(mode);
      if (!ensure_texture(fw, fh, SDL_PIXELFORMAT_NV12, false, mode))
        return false;
      if (SDL_UpdateNVTexture(texture_, nullptr, hf.raw.planes[0],
                              static_cast<int>(hf.raw.pitches[0]),
                              hf.raw.planes[1],
                              static_cast<int>(hf.raw.pitches[1])) < 0)
        return fail(SDL_GetError());
      upload_us_ += std::chrono::duration_cast<std::chrono::microseconds>(
                        Wall::now() - upload_start)
                        .count();
      displayed_w_ = fw;
      displayed_h_ = fh;
      displayed_sar_ = hf.sar;
      has_displayed_ = true;
      return true;
    }
#endif
    const Frame &f = v.frame;
    if (!f)
      return true;
    SDL_YUV_CONVERSION_MODE mode =
        f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P
            ? SDL_YUV_CONVERSION_JPEG
            : f->colorspace == AVCOL_SPC_BT709
                  ? SDL_YUV_CONVERSION_BT709
                  : f->colorspace == AVCOL_SPC_SMPTE170M ||
                            f->colorspace == AVCOL_SPC_BT470BG
                        ? SDL_YUV_CONVERSION_BT601
                        : f->height >= 720 ? SDL_YUV_CONVERSION_BT709
                                           : SDL_YUV_CONVERSION_BT601;
    SDL_SetYUVConversionMode(mode);

    bool nv12 = f->format == AV_PIX_FMT_NV12;
    bool planar =
        f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P;
    Uint32 pixel_format = nv12     ? SDL_PIXELFORMAT_NV12
                          : planar ? SDL_PIXELFORMAT_IYUV
                                   : SDL_PIXELFORMAT_RGBA32;
    if (!ensure_texture(f->width, f->height, pixel_format, planar, mode))
      return false;
    if (nv12) {
      if (SDL_UpdateNVTexture(texture_, nullptr, f->data[0], f->linesize[0],
                              f->data[1], f->linesize[1]) < 0)
        return fail(SDL_GetError());
    } else if (planar) {
      if (frames_ == 0)
        logf("video: size=%dx%d range=%d matrix=%d sdl_mode=%d linear=1",
             f->width, f->height, f->color_range, f->colorspace, mode);
      if (SDL_UpdateYUVTexture(texture_, nullptr, f->data[0], f->linesize[0],
                               f->data[1], f->linesize[1], f->data[2],
                               f->linesize[2]) < 0)
        return fail(SDL_GetError());
    } else {
      scaler_ = sws_getCachedContext(scaler_, f->width, f->height,
                                     static_cast<AVPixelFormat>(f->format),
                                     f->width, f->height, AV_PIX_FMT_RGBA,
                                     SWS_BILINEAR, nullptr, nullptr, nullptr);
      if (!scaler_)
        return fail("Video conversion");
      const int cs =
          f->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : SWS_CS_ITU601;
      sws_setColorspaceDetails(scaler_, sws_getCoefficients(cs),
                               f->color_range == AVCOL_RANGE_JPEG,
                               sws_getCoefficients(cs), 1, 0, 1 << 16,
                               1 << 16);
      std::vector<uint8_t> rgba(static_cast<size_t>(f->width) * f->height * 4);
      uint8_t *dst[] = {rgba.data(), nullptr, nullptr, nullptr};
      int stride[] = {f->width * 4, 0, 0, 0};
      sws_scale(scaler_, f->data, f->linesize, 0, f->height, dst, stride);
      if (SDL_UpdateTexture(texture_, nullptr, rgba.data(), stride[0]) < 0)
        return fail(SDL_GetError());
    }
    upload_us_ += std::chrono::duration_cast<std::chrono::microseconds>(
                      Wall::now() - upload_start)
                      .count();
    displayed_w_ = f->width;
    displayed_h_ = f->height;
    displayed_sar_ = f->sample_aspect_ratio;
    has_displayed_ = true;
    return true;
  }
  std::string quality_badge() const {
    if (source_.quality.find("2160") != std::string::npos ||
        source_.quality.find("4K") != std::string::npos)
      return "4K";
    if (source_.quality.find("1440") != std::string::npos)
      return "1440p";
    if (source_.quality.find("1080") != std::string::npos)
      return "1080p";
    if (source_.quality.find("720") != std::string::npos)
      return "720p";
    if (source_.quality.find("480") != std::string::npos)
      return "480p";
    if (source_.quality.find("360") != std::string::npos)
      return "360p";
    return source_.quality.empty() ? "Auto" : source_.quality;
  }
  void draw_volume_overlay(int w, int h) {
    if (Wall::now() >= volume_until_)
      return;
    const float scale = h / 720.0f;
    auto unit = [&](int n) { return static_cast<int>(n * scale); };
    const int pw = unit(276), ph = unit(46);
    const int px = w - pw - unit(28), py = unit(26);
    SDL_Rect pill{px, py, pw, ph};
    SDL_SetRenderDrawColor(renderer_, 14, 19, 30, 232);
    SDL_RenderFillRect(renderer_, &pill);
    SDL_SetRenderDrawColor(renderer_, 62, 76, 102, 220);
    SDL_RenderDrawRect(renderer_, &pill);
    // Compact speaker glyph on the left.
    const int ix = px + unit(14), iy = py + unit(16);
    SDL_Rect body{ix, iy + unit(3), unit(5), unit(8)};
    SDL_Rect cone{ix + unit(5), iy, unit(5), unit(14)};
    SDL_SetRenderDrawColor(renderer_, 245, 247, 252, 255);
    SDL_RenderFillRect(renderer_, &body);
    SDL_RenderFillRect(renderer_, &cone);
    if (volume_ > 0.01f) {
      SDL_Rect wave1{ix + unit(12), iy + unit(3), unit(2), unit(8)};
      SDL_SetRenderDrawColor(renderer_, 255, 82, 107, 255);
      SDL_RenderFillRect(renderer_, &wave1);
    }
    if (volume_ > 0.5f) {
      SDL_Rect wave2{ix + unit(16), iy + unit(1), unit(2), unit(12)};
      SDL_SetRenderDrawColor(renderer_, 255, 82, 107, 230);
      SDL_RenderFillRect(renderer_, &wave2);
    }
    // Progress bar in the middle.
    const int bx = px + unit(42), bw = unit(162), bh = std::max(4, unit(6));
    const int by = py + (ph - bh) / 2;
    SDL_Rect track{bx, by, bw, bh};
    SDL_SetRenderDrawColor(renderer_, 46, 54, 72, 255);
    SDL_RenderFillRect(renderer_, &track);
    SDL_Rect fill{bx, by, static_cast<int>(bw * std::clamp(volume_, 0.0f, 1.0f)), bh};
    SDL_SetRenderDrawColor(renderer_, 255, 82, 107, 255);
    SDL_RenderFillRect(renderer_, &fill);
    // Percentage text on the right.
    const std::string pct =
        std::to_string(static_cast<int>(std::lround(volume_ * 100))) + "%";
    text_->draw(pct, bx + bw + unit(12), py + unit(11), unit(18),
                {245, 247, 252, 255}, unit(54));
  }
  void overlay(int w, int h) {
    float scale = h / 720.0f;
    auto unit = [&](int n) { return static_cast<int>(n * scale); };
    auto label = [&](const std::string &s, int x, int y, int size,
                     SDL_Color color = SDL_Color{240, 242, 248, 255}) {
      text_->draw(s, unit(x), unit(y), unit(size), color, w - unit(x + 24));
    };
    std::string cue, status;
    {
      std::lock_guard<std::mutex> l(captions_->mutex);
      cue = caption_at(captions_->cues, position_);
      status = captions_->status;
    }
    if (!cue.empty() && !menu_) {
      std::vector<std::string> lines;
      std::istringstream words(cue);
      std::string word, line;
      while (words >> word) {
        std::string next = line.empty() ? word : line + " " + word;
        if (text_->width(next, unit(30)) > w - unit(140) && !line.empty()) {
          lines.push_back(line);
          line = word;
        } else
          line = next;
      }
      if (!line.empty())
        lines.push_back(line);
      if (lines.size() > 3)
        lines.erase(lines.begin(), lines.end() - 3);
      int y =
          h - unit((controls_visible() ? 145 : 35) + static_cast<int>(lines.size()) * 38);
      for (const auto &s : lines) {
        int sw = text_->width(s, unit(30));
        SDL_Rect background{(w - sw) / 2 - unit(12), y, sw + unit(24),
                            unit(42)};
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 210);
        SDL_RenderFillRect(renderer_, &background);
        text_->draw(s, (w - sw) / 2, y, unit(30), {255, 255, 255, 255});
        y += unit(40);
      }
    }
    auto truncate_utf8 = [&](const std::string &s, int px,
                             int max_w) -> std::string {
      if (max_w <= 0 || text_->width(s, px) <= max_w)
        return s;
      const std::string ell = "...";
      if (text_->width(ell, px) >= max_w)
        return {};
      size_t len = s.size();
      while (len > 0) {
        --len;
        while (len > 0 && (static_cast<unsigned char>(s[len]) & 0xC0) == 0x80)
          --len;
        std::string cand = s.substr(0, len) + ell;
        if (text_->width(cand, px) <= max_w)
          return cand;
      }
      return ell;
    };
    auto draw_fitted = [&](const std::string &s, int box_x, int box_y,
                           int box_w, int box_h, int max_px, int min_px,
                           SDL_Color col, bool center_x) -> int {
      int px = std::max(8, max_px);
      const int floor_px = std::max(8, std::min(min_px, px));
      while (px > floor_px && text_->width(s, px) > box_w)
        --px;
      std::string out = truncate_utf8(s, px, box_w);
      const int tw = text_->width(out, px);
      const int dx = center_x ? box_x + std::max(0, (box_w - tw) / 2) : box_x;
      const int dy = box_y + std::max(0, (box_h - (px + unit(6))) / 2);
      text_->draw(out, dx, dy, px, col, box_w);
      return tw;
    };
    if (menu_) {
      auto draw_arrow = [&](int cx, int cy, int half_h, bool right,
                            SDL_Color col) {
        SDL_SetRenderDrawColor(renderer_, col.r, col.g, col.b, col.a);
        for (int dy = -half_h; dy <= half_h; ++dy) {
          int span = std::max(1, half_h - std::abs(dy) + 1);
          SDL_Rect r{right ? cx - half_h / 2 : cx + half_h / 2 - span, cy + dy,
                     span, 1};
          SDL_RenderFillRect(renderer_, &r);
        }
      };

      // Subtle backdrop dim behind modal drawer.
      SDL_Rect backdrop{0, 0, w, h - unit(128)};
      SDL_SetRenderDrawColor(renderer_, 4, 7, 13, 120);
      SDL_RenderFillRect(renderer_, &backdrop);

      // Centered vertical modal drawer (logical 240..1040 x 122..548, 4 rows).
      SDL_Rect panel{unit(240), unit(122), unit(800), unit(426)};
      SDL_SetRenderDrawColor(renderer_, 14, 19, 30, 246);
      SDL_RenderFillRect(renderer_, &panel);
      SDL_SetRenderDrawColor(renderer_, 66, 80, 108, 225);
      SDL_RenderDrawRect(renderer_, &panel);

      // Header bar (title fits cleanly beside optional restart badge in all 7 locales).
      const bool needs_restart = menu_needs_restart();
      int badge_w_reserved = 0;
      if (needs_restart) {
        const std::string badge = newpipe::ui("Riavvia flusso");
        int bpx = unit(15);
        const int bmin = unit(11);
        const int max_badge_inner = unit(240);
        while (bpx > bmin && text_->width(badge, bpx) > max_badge_inner)
          --bpx;
        const std::string badge_out = truncate_utf8(badge, bpx, max_badge_inner);
        const int bw = std::min(unit(264), text_->width(badge_out, bpx) + unit(24));
        badge_w_reserved = bw + unit(16);
        SDL_Rect badge_rect{unit(1020) - bw, unit(137), bw, unit(32)};
        SDL_SetRenderDrawColor(renderer_, 120, 48, 24, 235);
        SDL_RenderFillRect(renderer_, &badge_rect);
        SDL_SetRenderDrawColor(renderer_, 255, 168, 88, 220);
        SDL_RenderDrawRect(renderer_, &badge_rect);
        draw_fitted(badge_out, badge_rect.x + unit(8), badge_rect.y,
                    badge_rect.w - unit(16), badge_rect.h, bpx, bmin,
                    {255, 220, 160, 255}, true);
      }
      draw_fitted(newpipe::ui("Impostazioni video"), unit(268), unit(134),
                  unit(752) - badge_w_reserved, unit(38), unit(24), unit(17),
                  {245, 247, 252, 255}, false);
      SDL_Rect divider{unit(260), unit(182), unit(760), std::max(1, unit(1))};
      SDL_SetRenderDrawColor(renderer_, 56, 68, 94, 190);
      SDL_RenderFillRect(renderer_, &divider);

      // Build current row labels & values (4 rows: Quality, Speed, Subtitles, SponsorBlock).
      std::string caption_val = newpipe::ui("Disattivati");
      if (caption_choice_ >= 0 &&
          caption_choice_ < static_cast<int>(source_.captions.size())) {
        caption_val = source_.captions[caption_choice_].label + " (" +
                      std::to_string(caption_choice_ + 1) + "/" +
                      std::to_string(source_.captions.size()) + ")";
      }
      const std::string row_labels[kMenuRows] = {
          newpipe::ui("Qualità"),
          newpipe::ui("Velocità"),
          newpipe::ui("Sottotitoli"),
          "SponsorBlock",
      };
      const std::string row_values[kMenuRows] = {
          quality_option_label(quality_choice_),
          speed_text(speeds_[speed_choice_]),
          caption_val,
          sponsorblock_enabled_ ? newpipe::ui("Attivo")
                                : newpipe::ui("Disattivo"),
      };
      const bool row_dirty[kMenuRows] = {
          quality_choice_ != initial_quality_choice_,
          false,
          false,
          false,
      };

      for (int i = 0; i < kMenuRows; ++i) {
        const int ry = unit(194 + i * 60);
        const int rh = unit(54);
        const bool focused = (i == menu_row_);
        SDL_Rect row_rect{unit(260), ry, unit(760), rh};
        if (focused) {
          SDL_SetRenderDrawColor(renderer_, 34, 44, 66, 245);
          SDL_RenderFillRect(renderer_, &row_rect);
          SDL_SetRenderDrawColor(renderer_, 255, 82, 107, 210);
          SDL_RenderDrawRect(renderer_, &row_rect);
          SDL_Rect accent{row_rect.x, row_rect.y, std::max(3, unit(4)), rh};
          SDL_SetRenderDrawColor(renderer_, 255, 82, 107, 255);
          SDL_RenderFillRect(renderer_, &accent);
        } else {
          SDL_SetRenderDrawColor(renderer_, 20, 26, 40, 220);
          SDL_RenderFillRect(renderer_, &row_rect);
          SDL_SetRenderDrawColor(renderer_, 44, 54, 76, 150);
          SDL_RenderDrawRect(renderer_, &row_rect);
        }

        // Left row label + optional pending-restart dot (fits safely before x=640).
        const int label_max_w = row_dirty[i] ? unit(324) : unit(344);
        const int lw = draw_fitted(
            row_labels[i], unit(280), ry, label_max_w, rh, unit(20), unit(15),
            focused ? SDL_Color{255, 255, 255, 255}
                    : SDL_Color{184, 196, 220, 255},
            false);
        if (row_dirty[i]) {
          const int dot_sz = std::max(6, unit(8));
          const int dot_x = std::min(unit(620), unit(290) + lw);
          SDL_Rect dot{dot_x, ry + (rh - dot_sz) / 2, dot_sz, dot_sz};
          SDL_SetRenderDrawColor(renderer_, 255, 178, 86, 255);
          SDL_RenderFillRect(renderer_, &dot);
        }

        // Right selector: [ ◀ ]   value   [ ▶ ]
        SDL_Rect left_btn{unit(640), ry + unit(7), unit(52), unit(40)};
        SDL_Rect right_btn{unit(952), ry + unit(7), unit(52), unit(40)};
        SDL_SetRenderDrawColor(renderer_, focused ? 48 : 30, focused ? 58 : 38,
                               focused ? 84 : 56, 240);
        SDL_RenderFillRect(renderer_, &left_btn);
        SDL_RenderFillRect(renderer_, &right_btn);
        const SDL_Color arrow_col = focused ? SDL_Color{255, 120, 140, 255}
                                            : SDL_Color{160, 174, 198, 230};
        draw_arrow(left_btn.x + left_btn.w / 2, left_btn.y + left_btn.h / 2,
                   std::max(5, unit(7)), false, arrow_col);
        draw_arrow(right_btn.x + right_btn.w / 2, right_btn.y + right_btn.h / 2,
                   std::max(5, unit(7)), true, arrow_col);

        const SDL_Color val_col =
            row_dirty[i] ? SDL_Color{255, 212, 140, 255}
                         : SDL_Color{245, 247, 252, 255};
        draw_fitted(row_values[i], unit(698), ry, unit(248), rh, unit(19),
                    unit(13), val_col, true);
      }

      // Action buttons: Applica / Chiudi (auto-fitted & centered in all 7 locales).
      SDL_Rect apply_btn{unit(694), unit(444), unit(156), unit(46)};
      SDL_Rect close_btn{unit(864), unit(444), unit(156), unit(46)};
      if (needs_restart) {
        SDL_SetRenderDrawColor(renderer_, 220, 56, 82, 248);
      } else {
        SDL_SetRenderDrawColor(renderer_, 42, 54, 78, 240);
      }
      SDL_RenderFillRect(renderer_, &apply_btn);
      SDL_SetRenderDrawColor(renderer_, needs_restart ? 255 : 74,
                             needs_restart ? 140 : 90,
                             needs_restart ? 158 : 120, 220);
      SDL_RenderDrawRect(renderer_, &apply_btn);
      draw_fitted(newpipe::ui("Applica"), apply_btn.x + unit(10), apply_btn.y,
                  apply_btn.w - unit(20), apply_btn.h, unit(19), unit(13),
                  {255, 255, 255, 255}, true);

      SDL_SetRenderDrawColor(renderer_, 32, 40, 58, 240);
      SDL_RenderFillRect(renderer_, &close_btn);
      SDL_SetRenderDrawColor(renderer_, 64, 76, 102, 200);
      SDL_RenderDrawRect(renderer_, &close_btn);
      draw_fitted(newpipe::ui("Chiudi"), close_btn.x + unit(10), close_btn.y,
                  close_btn.w - unit(20), close_btn.h, unit(19), unit(13),
                  {215, 224, 240, 255}, true);

      // Footer hint bar (auto-scales smoothly for long French/German strings).
      draw_fitted(
          newpipe::ui("Su/Giù: seleziona  •  Sinistra/Destra: cambia  •  A: applica  •  B/X: chiudi"),
          unit(264), unit(500), unit(752), unit(36), unit(16), unit(11),
          {154, 168, 194, 255}, false);
    }
    const bool notice_active = !notice_.empty() && Wall::now() < notice_until_;
    if (!notice_active && !notice_.empty())
      notice_.clear();
    draw_volume_overlay(w, h);
    if (controls_visible()) {
      SDL_Rect panel{0, h - unit(128), w, unit(128)};
      SDL_SetRenderDrawColor(renderer_, 10, 14, 22, 232);
      SDL_RenderFillRect(renderer_, &panel);
      SDL_Rect top_edge{0, h - unit(128), w, std::max(1, unit(1))};
      SDL_SetRenderDrawColor(renderer_, 255, 255, 255, 28);
      SDL_RenderFillRect(renderer_, &top_edge);
      label(source_.title, 28, 598, 24, {245, 247, 252, 255});
      struct ControlPill {
        SDL_Rect rect;
        bool active;
      };
      const std::vector<ControlPill> pills = {
          {{unit(20), unit(628), unit(200), unit(40)}, paused_},
          {{unit(896), unit(628), unit(130), unit(40)}, menu_ && menu_row_ == 0},
          {{unit(1036), unit(628), unit(100), unit(40)},
           (menu_ && menu_row_ == 1) || std::abs(state_.speed - 1.0) > 0.01},
          {{unit(1146), unit(628), unit(106), unit(40)},
           (menu_ && menu_row_ == 2) || state_.caption_index >= 0},
      };
      for (const auto &pill : pills) {
        if (pill.active) {
          SDL_SetRenderDrawColor(renderer_, 220, 56, 82, 245);
        } else {
          SDL_SetRenderDrawColor(renderer_, 30, 38, 54, 240);
        }
        SDL_RenderFillRect(renderer_, &pill.rect);
        SDL_SetRenderDrawColor(renderer_, pill.active ? 255 : 58,
                               pill.active ? 140 : 72,
                               pill.active ? 158 : 96, 200);
        SDL_RenderDrawRect(renderer_, &pill.rect);
      }
      draw_fitted(std::string("A  ") +
                      (paused_ ? newpipe::ui("Riprendi") : newpipe::ui("Pausa")),
                  unit(28), unit(628), unit(184), unit(40), unit(18), unit(13),
                  {245, 247, 252, 255}, true);
      const std::string time_display =
          duration_ > 0
              ? time_text(scrubbing_ ? seek_preview_ : position_) + " / " +
                    time_text(duration_)
              : time_text(position_) + "  •  LIVE";
      draw_fitted(time_display, unit(240), unit(628), unit(632), unit(40),
                  unit(19), unit(14), {220, 228, 242, 255}, false);
      draw_fitted(quality_badge(), unit(904), unit(628), unit(114),
                  unit(40), unit(17), unit(12), {245, 247, 252, 255}, true);
      draw_fitted(speed_text(state_.speed), unit(1042), unit(628), unit(88),
                  unit(40), unit(17), unit(12), {245, 247, 252, 255}, true);
      draw_fitted("CC", unit(1152), unit(628), unit(94), unit(40), unit(17),
                  unit(12), {245, 247, 252, 255}, true);
      const int bar_h = std::max(4, unit(scrubbing_ ? 6 : 5));
      const int bar_y = h - unit(22);
      SDL_Rect track{unit(28), bar_y, w - unit(56), bar_h};
      SDL_SetRenderDrawColor(renderer_, 46, 54, 70, 255);
      SDL_RenderFillRect(renderer_, &track);
      if (duration_ > 0) {
        if (source_.buffered_ratio) {
          const double buffered =
              std::clamp(source_.buffered_ratio(), 0.0, 1.0);
          if (buffered > 0.0) {
            SDL_Rect buf_rect = track;
            buf_rect.w = static_cast<int>(track.w * buffered);
            SDL_SetRenderDrawColor(renderer_, 126, 138, 158, 255);
            SDL_RenderFillRect(renderer_, &buf_rect);
          }
        }
        if (sponsorblock_enabled_) {
          SDL_SetRenderDrawColor(renderer_, 255, 210, 64, 225);
          for (const auto &seg : source_.sponsor_segments) {
            if (seg.end > seg.start) {
              int sx =
                  track.x +
                  static_cast<int>(
                      track.w * std::clamp(seg.start / duration_, 0.0, 1.0));
              int ex =
                  track.x +
                  static_cast<int>(
                      track.w * std::clamp(seg.end / duration_, 0.0, 1.0));
              SDL_Rect sb_rect{sx, bar_y, std::max(unit(2), ex - sx), track.h};
              SDL_RenderFillRect(renderer_, &sb_rect);
            }
          }
        }
        SDL_Rect progress = track;
        progress.w = static_cast<int>(
            track.w * std::clamp(position_ / duration_, 0.0, 1.0));
        SDL_SetRenderDrawColor(renderer_, 255, 82, 107, 255);
        SDL_RenderFillRect(renderer_, &progress);
      } else {
        SDL_Rect live_bar = track;
        SDL_SetRenderDrawColor(renderer_, 229, 57, 53, 255);
        SDL_RenderFillRect(renderer_, &live_bar);
      }
      int info_y = 564;
      if (scrubbing_ && duration_ > 0) {
        const int thumb =
            track.x +
            static_cast<int>(track.w *
                             std::clamp(seek_preview_ / duration_, 0.0, 1.0));
        SDL_Rect marker_ring{thumb - unit(6), bar_y - unit(7), unit(12),
                             bar_h + unit(14)};
        SDL_SetRenderDrawColor(renderer_, 255, 82, 107, 255);
        SDL_RenderFillRect(renderer_, &marker_ring);
        SDL_Rect marker{thumb - unit(4), bar_y - unit(5), unit(8),
                        bar_h + unit(10)};
        SDL_SetRenderDrawColor(renderer_, 255, 255, 255, 255);
        SDL_RenderFillRect(renderer_, &marker);
        // Floating timestamp preview pill above the seek thumb.
        const std::string preview_ts = time_text(seek_preview_);
        const int tw = text_->width(preview_ts, unit(18));
        const int pw = tw + unit(24);
        const int ph = unit(30);
        const int pill_x =
            std::clamp(thumb - pw / 2, track.x, track.x + track.w - pw);
        const int pill_y = bar_y - ph - unit(12);
        SDL_Rect preview_pill{pill_x, pill_y, pw, ph};
        SDL_SetRenderDrawColor(renderer_, 16, 22, 34, 245);
        SDL_RenderFillRect(renderer_, &preview_pill);
        SDL_Rect preview_accent{pill_x, pill_y + ph - std::max(2, unit(2)), pw,
                                std::max(2, unit(2))};
        SDL_SetRenderDrawColor(renderer_, 255, 82, 107, 255);
        SDL_RenderFillRect(renderer_, &preview_accent);
        text_->draw(preview_ts, pill_x + unit(12), pill_y + unit(4), unit(18),
                    {255, 255, 255, 255}, pw - unit(16));
        label(newpipe::ui(
                  "Scegli il punto: sinistra/destra 10s, poi A. Oppure "
                  "trascina la barra."),
              28, info_y, 17, {210, 218, 234, 255});
        info_y -= 28;
      }
      if (notice_active) {
        label(notice_, 28, info_y, 18, {255, 208, 142, 255});
        info_y -= 28;
      }
      if (!status.empty())
        label(status, 28, info_y, 18);
    } else if (notice_active) {
      const int max_pill_w = w - unit(48);
      int npx = unit(19);
      const int nmin = unit(13);
      while (npx > nmin && text_->width(notice_, npx) + unit(28) > max_pill_w)
        --npx;
      const std::string notice_out =
          truncate_utf8(notice_, npx, max_pill_w - unit(28));
      const int pw = std::min(max_pill_w, text_->width(notice_out, npx) + unit(28));
      SDL_Rect pill{unit(24), unit(24), pw, unit(38)};
      SDL_SetRenderDrawColor(renderer_, 14, 19, 30, 225);
      SDL_RenderFillRect(renderer_, &pill);
      SDL_SetRenderDrawColor(renderer_, 62, 76, 102, 200);
      SDL_RenderDrawRect(renderer_, &pill);
      draw_fitted(notice_out, pill.x + unit(12), pill.y, pill.w - unit(24),
                  pill.h, npx, nmin, {255, 208, 142, 255}, false);
    }
  }
  void render() {
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(renderer_, &w, &h);
    SDL_SetRenderDrawColor(renderer_, 4, 7, 12, 255);
    SDL_RenderClear(renderer_);
    if (has_displayed_ && texture_ && displayed_w_ > 0 && displayed_h_ > 0) {
      double sar = displayed_sar_.num > 0 ? av_q2d(displayed_sar_) : 1;
      double ratio = displayed_w_ * sar / displayed_h_;
      int rw = w, rh = static_cast<int>(w / ratio);
      if (rh > h) {
        rh = h;
        rw = static_cast<int>(h * ratio);
      }
      SDL_Rect dst{(w - rw) / 2, (h - rh) / 2, rw, rh};
      SDL_RenderCopy(renderer_, texture_, nullptr, &dst);
    }
    if (!has_displayed_) {
      loading_screen(newpipe::ui("Buffer iniziale...   B - Indietro")); return;
    }
    if(seeking_) {
      SDL_Rect busy{w/2-24,h/2-3,48,6};SDL_SetRenderDrawColor(renderer_,255,80,100,220);SDL_RenderFillRect(renderer_,&busy);
    }
    if(started_ && !paused_ && (rebuffering_ || (!video_done_ && Wall::now()-last_frame_at_>std::chrono::seconds(2))))
      text_->draw(newpipe::ui("Buffering in corso..."),32,50,24,{255,255,255,255},w-64);
    overlay(w, h);
    SDL_RenderPresent(renderer_);
  }

public:
  static NativePlaybackState default_local_state() {
    NativePlaybackState s;
    const auto cfg = SettingsStore::instance().settings();
    s.speed = cfg.default_playback_speed;
    s.software_only = false;
    return s;
  }
  Player(SDL_Window *window, const NativeMediaInput &input)
      : window_(window), source_(input),
        local_(input.state ? NativePlaybackState{} : default_local_state()),
        state_(input.state ? *input.state : local_), rate_(state_.speed),
        active_clock_rate_(state_.speed),
        sponsorblock_enabled_(
            SettingsStore::instance().settings().sponsorblock_enabled),
        skipped_segments_(input.sponsor_segments.size(), false),
        qualities_(build_available_qualities(input.available_heights,
                                             input.quality)) {
    state_.software_only = false;
#ifdef __SWITCH__
    last_op_mode_ = appletGetOperationMode();
#endif
  }
  ~Player() {
    stop_ = true;
    {
      std::lock_guard<std::mutex> lock(caption_job_mutex_);
      caption_stop_ = true;
    }
    caption_job_cv_.notify_one();
    ++captions_->generation;
    if (caption_thread_.joinable())
      caption_thread_.join();
    set_cancelled(true);
    wake();
    if (demux_.joinable())
      demux_.join();
    if (extra_demux_.joinable())
      extra_demux_.join();
    if (video_thread_.joinable())
      video_thread_.join();
    if (audio_thread_.joinable())
      audio_thread_.join();
    // Release any zero-copy HW frame references before tearing down SDL.
    pictures_.reset();
    ++captions_->generation;
    text_.reset();
    if (texture_)
      SDL_DestroyTexture(texture_);
    if (loading_thumbnail_)
      SDL_DestroyTexture(loading_thumbnail_);
    if (renderer_)
      SDL_DestroyRenderer(renderer_);
    if (scaler_)
      sws_freeContext(scaler_);
    avcodec_free_context(&video_);
    avcodec_free_context(&audio_);
  }
  bool run(std::string &error) {
    try {
      bool ok = run_inner();
      error = get_error();
      if (!ok && state_.start > 0 && frames_ == 0 && !state_.resume_fallback &&
          !quit_) {
        log_line(
            "resume: first read failed after seek, retrying safely from beginning");
        state_.resume_fallback = true;
        state_.restart_at = 0;
        error.clear();
        return true;
      }
      if (started_ && !source_.resume_key.empty() && !restarting_)
        if (!save_resume(source_.resume_key, position_, duration_))
          log_line("resume: save failed");
      logf("player3: exit ok=%d frames=%llu dropped=%llu pos=%.3f eof=%d", ok,
           (unsigned long long)frames_, (unsigned long long)dropped_, position_,
           state_.ended_naturally ? 1 : 0);
      return ok;
    } catch (const std::exception &e) {
      error = e.what();
      return false;
    }
  }
  void start_workers() {
    demux_ = std::thread([this] {
      try {
        demux(&media_, true, !source_.audio && has_audio_);
      } catch (const std::exception &e) {
        fail(e.what());
      }
    });
    if (source_.audio)
      extra_demux_ = std::thread([this] {
        try {
          demux(&external_, false, has_audio_);
        } catch (const std::exception &e) {
          fail(e.what());
        }
      });
    video_thread_ = std::thread([this] {
      try {
        video_loop();
      } catch (const std::exception &e) {
        fail(e.what());
        video_done_ = true;
      }
    });
    if (has_audio_)
      audio_thread_ = std::thread([this] {
        try {
          audio_loop();
        } catch (const std::exception &e) {
          fail(e.what());
          audio_done_ = true;
        }
      });
  }
  bool seek_in_place(double target) {
    const auto began = Wall::now();
    const double old_position = position_;
    seeking_ = true;
    stop_ = true;
    set_cancelled(true);
    wake();
    if (has_audio_)
      sink_.pause(true);
    std::atomic_bool done{false}, cancel{false};
    int result = 0;
    std::thread worker([&] {
      if (demux_.joinable())
        demux_.join();
      if (extra_demux_.joinable())
        extra_demux_.join();
      if (video_thread_.joinable())
        video_thread_.join();
      if (audio_thread_.joinable())
        audio_thread_.join();
      if (!cancel.load()) {
        stop_ = false;
        set_cancelled(false);
        if (cancel.load()) {
          stop_ = true;
          set_cancelled(true);
        }
        auto seek = [&](double at) {
          for (auto *input : {&media_, &external_})
            if (input->format && input->format->pb) {
              input->format->pb->error = 0;
              input->format->pb->eof_reached = 0;
            }
          int rc = avformat_seek_file(media_.format, -1, INT64_MIN,
                                      (at + origin_) * AV_TIME_BASE, INT64_MAX,
                                      AVSEEK_FLAG_BACKWARD);
          if (rc >= 0 && source_.audio)
            rc = avformat_seek_file(external_.format, -1, INT64_MIN,
                                    (at + origin_) * AV_TIME_BASE, INT64_MAX,
                                    AVSEEK_FLAG_BACKWARD);
          return rc;
        };
        result = seek(target);
        if (result < 0 && !cancel.load()) {
          target = old_position;
          result = seek(target);
        }
      }
      done = true;
    });
    while (!done.load()) {
      check_operation_mode();
      auto back = [&] {
        if (controls_visible()) {
          menu_ = false;
          scrubbing_ = false;
          controls_hidden_ = true;
          hud_until_ = Wall::time_point{};
        } else
          cancel = true;
      };
      SDL_Event e;
      while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT)
          cancel = true;
        if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE)
          back();
      }
#ifdef __SWITCH__
      padUpdate(&pad_);
      const u64 down = padGetButtonsDown(&pad_);
      if (down & HidNpadButton_B)
        back();
      if (down & HidNpadButton_Plus)
        cancel = true;
      if (!appletMainLoop())
        cancel = true;
#endif
      if (cancel) {
        stop_ = true;
        set_cancelled(true);
      }
      render();
      SDL_Delay(8);
    }
    worker.join();
    seeking_ = false;
    if (cancel) {
      quit_ = true;
      state_.user_quit = true;
      clear_error();
      return false;
    }
    if (result < 0)
      return fail("Seek: " + av_error(result));
    stop_ = false;
    set_cancelled(false);
    clear_error();
    video_packets_.reset();
    audio_packets_.reset();
    pictures_.reset();
    sounds_.reset();
    avcodec_flush_buffers(video_);
    if (audio_)
      avcodec_flush_buffers(audio_);
    video_done_ = false;
    audio_done_ = !has_audio_;
    pending_audio_.reset();
    audio_offset_ = 0;
    audio_flushed_ = false;
    first_audio_ = false;
    audio_tail_ = false;
    rebuffering_ = false;
    started_ = false;
    last_frame_at_ = Wall::now();
    loop_started_ = Wall::now();
    state_.start = target;
    position_ = target;
    state_.last_position = target;
    clock_base_ = target;
    clock_segments_.clear();
    active_clock_rate_ = rate_.load();
    seek_frame_pending_ = true;
    if (has_audio_) {
      std::string sink_err;
      if (!sink_.reset(sink_err))
        return fail(sink_err);
      sink_.volume(volume_);
      sink_.pause(true);
    }
    ++state_.seek_count;
    state_.last_seek = target;
    logf("timing: seek_in_place_ms=%lld target=%.3f count=%u",
         (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
             Wall::now() - began)
             .count(),
         target, state_.seek_count);
    start_workers();
    return true;
  }
  SDL_Texture *loading_thumbnail_ = nullptr;
  Wall::time_point last_frame_at_ = Wall::now(), stick_repeat_{},
                   stick_v_repeat_{};
  void loading_screen(const std::string &status) {
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(renderer_, &w, &h);
    const float scale = h / 720.0f;
    auto unit = [&](int n) { return static_cast<int>(n * scale); };
    SDL_SetRenderDrawColor(renderer_, 6, 9, 16, 255);
    SDL_RenderClear(renderer_);
    if (loading_thumbnail_) {
      SDL_Rect image{0, 0, w, h};
      SDL_RenderCopy(renderer_, loading_thumbnail_, nullptr, &image);
    }
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    // Subtle dark vignette over background thumbnail.
    SDL_SetRenderDrawColor(renderer_, 6, 9, 16, 138);
    SDL_Rect shade{0, 0, w, h};
    SDL_RenderFillRect(renderer_, &shade);
    SDL_SetRenderDrawColor(renderer_, 4, 7, 13, 140);
    SDL_Rect top_vignette{0, 0, w, unit(96)};
    SDL_RenderFillRect(renderer_, &top_vignette);
    SDL_SetRenderDrawColor(renderer_, 4, 7, 13, 195);
    SDL_Rect bot_vignette{0, h - unit(136), w, unit(136)};
    SDL_RenderFillRect(renderer_, &bot_vignette);
    // Centered spinner disc + 12 rotating dots.
    const int disc = unit(72);
    SDL_Rect disc_rect{w / 2 - disc / 2, h / 2 - disc / 2, disc, disc};
    SDL_SetRenderDrawColor(renderer_, 12, 16, 26, 185);
    SDL_RenderFillRect(renderer_, &disc_rect);
    SDL_SetRenderDrawColor(renderer_, 58, 70, 96, 160);
    SDL_RenderDrawRect(renderer_, &disc_rect);
    const int step = static_cast<int>((SDL_GetTicks() / 65) % 12);
    const int dot_sz = std::max(4, unit(6));
    for (int i = 0; i < 12; ++i) {
      const double angle = (i * 2.0 * 3.14159265) / 12.0;
      const int age = (i - step + 12) % 12;
      const int r_dist = unit(22);
      SDL_Rect dot{w / 2 + static_cast<int>(std::cos(angle) * r_dist) -
                       dot_sz / 2,
                   h / 2 + static_cast<int>(std::sin(angle) * r_dist) -
                       dot_sz / 2,
                   dot_sz, dot_sz};
      if (age == 0) {
        SDL_SetRenderDrawColor(renderer_, 255, 82, 107, 255);
      } else if (age <= 2) {
        SDL_SetRenderDrawColor(renderer_, 255, 130, 148, 220 - age * 25);
      } else {
        const Uint8 alpha = static_cast<Uint8>(std::max(45, 190 - age * 14));
        SDL_SetRenderDrawColor(renderer_, 235, 240, 248, alpha);
      }
      SDL_RenderFillRect(renderer_, &dot);
    }
    text_->draw(source_.title, unit(32), h - unit(92), unit(24),
                {245, 247, 252, 255}, w - unit(64));
    if (!status.empty()) {
      text_->draw(status, unit(32), h - unit(54), unit(18),
                  {154, 168, 194, 255}, w - unit(64));
    }
    SDL_RenderPresent(renderer_);
  }
  bool run_inner() {
    logf("player3: start rate=%.2f resume=%.3f", state_.speed, state_.start);
    state_.restart_at = -1;
    state_.ended_naturally = false;
    if (state_.resume_fallback) {
      show_notice(newpipe::ui("Ripresa non disponibile: video riavviato"), 5);
      hud_until_ = Wall::now() + std::chrono::seconds(5);
    } else if (state_.fallback_active) {
      state_.fallback_active = false;
      show_notice(newpipe::ui("Stream di riserva attivo"), 4);
      hud_until_ = Wall::now() + std::chrono::seconds(4);
    }
    state_.requested_height = -1;
#ifdef __SWITCH__
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad_);
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
#endif
    Uint32 flags = SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC;
#ifndef __SWITCH__
    if (SDL_GetCurrentVideoDriver() &&
        std::string(SDL_GetCurrentVideoDriver()) == "dummy")
      flags = SDL_RENDERER_SOFTWARE;
#endif
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    renderer_ = SDL_CreateRenderer(window_, -1, flags);
    if (!renderer_)
      return fail(SDL_GetError());
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    text_ = std::make_unique<NativeText>(renderer_);
#ifdef __SWITCH__
    text_->load("romfs:/font/ui.ttf");
#else
    text_->load("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf");
#endif
    loading_thumbnail_ = text_->thumbnail(source_.thumbnail_jpeg);
    render();
    std::atomic_int opening_phase{0};
    std::atomic_bool opened{false};
    bool open_ok = false;
    bool opener_resume_fallback = false;
    const auto opening_started = Wall::now();
    std::thread opener([&] {
      try {
        open_ok = [&]() -> bool {
          std::string open_err;
          media_.source = source_;
          media_.stop = &stop_;
          std::future<bool> audio_future;
          std::string audio_open_err;
          if (source_.audio) {
            external_.source = *source_.audio;
            external_.stop = &stop_;
            audio_future = std::async(std::launch::async, [&]() {
              return external_.open(audio_open_err);
            });
          }
          const bool media_ok = media_.open(open_err);
          bool audio_ok = true;
          if (audio_future.valid()) {
            if (media_ok)
              opening_phase = 1;
            audio_ok = audio_future.get();
          }
          if (!media_ok) {
            set_error(open_err);
            return false;
          }
          if (media_.video < 0)
            return fail("No video stream");
          if (source_.audio) {
            if (!audio_ok) {
              set_error(audio_open_err);
              return false;
            }
            audio_input_ = &external_;
          } else
            audio_input_ = &media_;
          has_audio_ = audio_input_->audio >= 0;
          origin_ =
              media_.format->start_time == AV_NOPTS_VALUE
                  ? 0
                  : media_.format->start_time / static_cast<double>(AV_TIME_BASE);
          duration_ =
              media_.format->duration > 0
                  ? media_.format->duration / static_cast<double>(AV_TIME_BASE)
                  : 0;
          if (state_.start > 0.05) {
            opening_phase = 2;
            if (source_.prepare_seek &&
                !source_.prepare_seek(state_.start, duration_)) {
              if (stop_)
                return false;
              state_.start = 0;
              opener_resume_fallback = true;
            }
          }
          if (state_.start > 0.05) {
            int rc = avformat_seek_file(media_.format, -1, INT64_MIN,
                                        (state_.start + origin_) * AV_TIME_BASE,
                                        INT64_MAX, AVSEEK_FLAG_BACKWARD);
            if (rc >= 0 && source_.audio)
              rc = avformat_seek_file(external_.format, -1, INT64_MIN,
                                      (state_.start + origin_) * AV_TIME_BASE,
                                      INT64_MAX, AVSEEK_FLAG_BACKWARD);
            if (rc < 0) {
              logf("player3: resume unavailable, reopening from beginning: %s",
                   av_error(rc).c_str());
              avformat_close_input(&media_.format);
              if (media_.io) {
                av_freep(&media_.io->buffer);
                avio_context_free(&media_.io);
              }
              if (source_.seek)
                source_.seek(source_.cookie, 0, SEEK_SET);
              if (!media_.open(open_err)) {
                set_error(open_err);
                return false;
              }
              if (source_.audio) {
                avformat_close_input(&external_.format);
                if (external_.io) {
                  av_freep(&external_.io->buffer);
                  avio_context_free(&external_.io);
                }
                if (source_.audio->seek)
                  source_.audio->seek(source_.audio->cookie, 0, SEEK_SET);
                if (!external_.open(open_err)) {
                  set_error(open_err);
                  return false;
                }
              }
              state_.start = 0;
              opener_resume_fallback = true;
            }
          }
          return true;
        }();
      } catch (const std::exception &e) {
        set_error(e.what());
      }
      opened.store(true);
    });
    while (!opened.load()) {
      check_operation_mode();
      bool cancel = false;
      SDL_Event e;
      while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT ||
            (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE))
          cancel = true;
      }
#ifdef __SWITCH__
      padUpdate(&pad_);
      const u64 down = padGetButtonsDown(&pad_);
      cancel = cancel || ((down & (HidNpadButton_B | HidNpadButton_Plus)) != 0) ||
               !appletMainLoop();
#endif
      if (cancel) {
        quit_ = true;
        state_.user_quit = true;
        stop_ = true;
        set_cancelled(true);
      }
      loading_screen(
          quit_              ? newpipe::ui("Annullamento...")
          : opening_phase == 1 ? newpipe::ui("Preparazione audio...")
          : opening_phase == 2 ? newpipe::ui("Ricerca del punto salvato...")
                               : newpipe::ui("Preparazione video..."));
      SDL_Delay(16);
    }
    opener.join();
    logf("timing: open_ms=%lld",
         (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
             Wall::now() - opening_started)
             .count());
    if (quit_) {
      clear_error();
      return true;
    }
    if (!open_ok)
      return false;
    if (opener_resume_fallback) {
      show_notice(newpipe::ui("Ripresa non disponibile: video riavviato"), 5);
      hud_until_ = Wall::now() + std::chrono::seconds(5);
    }
    if (!codec(media_, media_.video, &video_))
      return false;
    if (has_audio_) {
      std::string sink_err;
      if (!codec(*audio_input_, audio_input_->audio, &audio_))
        return false;
      if (!sink_.open(sink_err))
        return fail(sink_err);
      sink_.pause(true);
    } else
      audio_done_ = true;
    start_workers();
    loop_started_ = Wall::now();
    last_frame_at_ = loop_started_;
    if (state_.caption_index >= static_cast<int>(source_.captions.size()))
      state_.caption_index = -1;
    caption(state_.caption_index);
    double last_report = -10, last_saved = -30;
    while (pump()) {
      if (pending_seek_ >= 0) {
        double at = pending_seek_;
        pending_seek_ = -1;
        if (!seek_in_place(at))
          return quit_;
        continue;
      }
      if (!sponsor_polled_ && source_.poll_sponsor_segments) {
        std::vector<SponsorSegment> async_segments;
        if (source_.poll_sponsor_segments(async_segments)) {
          sponsor_polled_ = true;
          if (!async_segments.empty() && source_.sponsor_segments.empty()) {
            source_.sponsor_segments = std::move(async_segments);
            skipped_segments_.assign(source_.sponsor_segments.size(), false);
          }
        }
      }
      if (has_audio_) {
        std::string sink_error;
        if (!sink_.update(sink_error))
          return fail(sink_error);
        for (int n = 0; n < 16; ++n) {
          if (!pending_audio_) {
            if (!sounds_.take(pending_audio_))
              break;
            audio_offset_ = 0;
          }
          if (!first_audio_) {
            clock_base_ = pending_audio_->pts;
            active_clock_rate_ = pending_audio_->rate;
            clock_segments_.clear();
            clock_segments_.push_back(
                {sink_.submitted(), pending_audio_->pts, pending_audio_->rate});
            first_audio_ = true;
          } else if (audio_offset_ == 0 && !clock_segments_.empty()) {
            const auto &tail = clock_segments_.back();
            const uint64_t sub = sink_.submitted();
            const uint64_t tail_delta =
                sub >= tail.sample_start ? sub - tail.sample_start : 0;
            const double expected_tail =
                tail.pts_base +
                static_cast<double>(tail_delta) / 48000.0 * tail.rate;
            const bool rate_changed =
                std::abs(pending_audio_->rate - tail.rate) > 0.001;
            if (rate_changed ||
                std::abs(pending_audio_->pts - expected_tail) > 0.25) {
              // Seamless sample-accurate clock transition with zero sink drain/underrun.
              clock_segments_.push_back(
                  {sub, pending_audio_->pts, pending_audio_->rate});
            }
          }
          size_t left = pending_audio_->samples.size() / 2 - audio_offset_;
          size_t sent = sink_.enqueue(
              pending_audio_->samples.data() + audio_offset_ * 2, left);
          if (!sent)
            break;
          audio_offset_ += sent;
          if (audio_offset_ == pending_audio_->samples.size() / 2)
            pending_audio_.reset();
        }
        if (audio_done_ && sounds_.size() == 0 && !pending_audio_ &&
            !audio_flushed_) {
          sink_.flush();
          audio_flushed_ = true;
        }
      }
      if (!started_ && pictures_.size() > 0 &&
          (!has_audio_ || sink_.queued() >= 2048 || audio_done_)) {
        started_ = true;
        rebuffering_ = false;
        wall_base_ = Wall::now();
        last_frame_at_ = wall_base_;
        if (paused_)
          pause_start_ = wall_base_;
        if (has_audio_)
          sink_.pause(paused_);
        else {
          Video first;
          if (pictures_.front(first))
            clock_base_ = first.pts;
        }
        log_line("player3: playback clock started");
      }
      if (!has_displayed_ && !paused_ && !seeking_ &&
          Wall::now() - loop_started_ > std::chrono::seconds(12)) {
        logf("player3: initial buffering timeout decoder=%s decoded=%llu vpkts=%zu pics=%zu audio_q=%llu",
             decoder_mode_ == 2 ? "HW" : "SW",
             (unsigned long long)decoded_frames_.load(),
             video_packets_.size(), pictures_.size(),
             (unsigned long long)sink_.queued());
        return fail("Initial video buffering timed out");
      }
      if (started_) {
        if (!paused_ && !seeking_) {
          if (!rebuffering_ && !video_done_ && pictures_.size() == 0 &&
              Wall::now() - last_frame_at_ > std::chrono::milliseconds(1500)) {
            rebuffering_ = true;
            rebuffer_start_ = Wall::now();
            if (has_audio_)
              sink_.pause(true);
            logf("player3: rebuffering begin decoder=%s decoded=%llu vpkts=%zu pics=%zu audio_q=%llu buf=%.2f",
                 decoder_mode_ == 2 ? "HW" : "SW",
                 (unsigned long long)decoded_frames_.load(),
                 video_packets_.size(), pictures_.size(),
                 (unsigned long long)sink_.queued(),
                 source_.buffered_ratio ? source_.buffered_ratio() : -1.0);
          } else if (rebuffering_) {
            if (pictures_.size() >= 2 || video_done_) {
              const auto elapsed = Wall::now() - rebuffer_start_;
              rebuffering_ = false;
              wall_base_ += elapsed;
              if (audio_tail_)
                tail_wall_ += elapsed;
              last_frame_at_ = Wall::now();
              if (has_audio_)
                sink_.pause(false);
              logf("player3: rebuffering end ms=%lld pics=%zu",
                   (long long)std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(),
                   pictures_.size());
            } else if (Wall::now() - rebuffer_start_ > std::chrono::seconds(10)) {
              logf("player3: rebuffering stall timeout decoder=%s decoded=%llu vpkts=%zu pics=%zu buf=%.2f",
                   decoder_mode_ == 2 ? "HW" : "SW",
                   (unsigned long long)decoded_frames_.load(),
                   video_packets_.size(), pictures_.size(),
                   source_.buffered_ratio ? source_.buffered_ratio() : -1.0);
              return fail("Video stream stalled while buffering");
            }
          }
        }
        position_ = media_clock();
        state_.last_position = position_;
        if (!paused_ && !scrubbing_ && !seeking_ && pending_seek_ < 0 &&
            sponsorblock_enabled_ && !source_.sponsor_segments.empty() &&
            duration_ > 0) {
          for (size_t i = 0; i < source_.sponsor_segments.size(); ++i) {
            if (skipped_segments_[i])
              continue;
            const auto &seg = source_.sponsor_segments[i];
            if (seg.end > seg.start + 0.5 && position_ >= seg.start &&
                position_ < seg.end - 0.5) {
              const double target =
                  std::min(seg.end, std::max(0.0, duration_ - 0.5));
              bool can_seek = true;
              if (source_.buffered_ratio) {
                const double limit = source_.buffered_ratio() * duration_;
                if (limit < duration_ - 0.1 &&
                    target > std::max(0.0, limit - 1.0)) {
                  can_seek = false;
                }
              }
              if (can_seek && target > position_ + 0.25) {
                skipped_segments_[i] = true;
                logf("player3: SponsorBlock auto-skip [%s] %.2f -> %.2f",
                     seg.category.c_str(), position_, target);
                pending_seek_ = target;
                show_notice(newpipe::ui("Sponsor saltato"), 3);
              }
              break;
            }
          }
        }
        if ((!paused_ && !rebuffering_) || seek_frame_pending_) {
          Video next, chosen;
          bool have = false;
          while (pictures_.front(next) &&
                 (next.pts <= position_ + 0.012 ||
                  (paused_ && seek_frame_pending_))) {
            pictures_.take(next);
            if (have)
              ++dropped_;
            chosen = std::move(next);
            have = true;
            if (paused_ && seek_frame_pending_)
              break;
          }
          if (have) {
            if (!upload(chosen))
              return false;
            seek_frame_pending_ = false;
            displayed_pts_ = chosen.pts;
            last_frame_at_ = Wall::now();
            if (++frames_ == 1) {
              log_line("player3: FIRST VIDEO FRAME PRESENTED");
              logf("timing: first_frame_ms=%lld",
                   (long long)std::chrono::duration_cast<
                       std::chrono::milliseconds>(Wall::now() - opening_started)
                       .count());
            }
          }
        }
        if (position_ - last_report >= 5) {
          logf("player3: clock=%.3f video=%.3f delta_ms=%.1f audio_queued=%llu "
               "frames=%llu dropped=%llu",
               position_, displayed_pts_, (displayed_pts_ - position_) * 1000,
               (unsigned long long)sink_.queued(), (unsigned long long)frames_,
               (unsigned long long)dropped_);
          logf("perf: decoder=%s decoded=%llu vpackets=%zu pictures=%zu "
               "upload_avg_ms=%.2f video_read_ms=%llu slow_reads=%llu",
               decoder_mode_ == 2 ? "HW" : "SW",
               (unsigned long long)decoded_frames_.load(),
               video_packets_.size(), pictures_.size(),
               frames_ ? upload_us_ / 1000.0 / frames_ : 0.,
               (unsigned long long)video_read_ms_.load(),
               (unsigned long long)video_read_slow_.load());
          last_report = position_;
          if (!source_.resume_key.empty() &&
              std::abs(position_ - last_saved) >= 30) {
            save_resume(source_.resume_key, position_, duration_);
            last_saved = position_;
          }
        }
      }
      render();
      if (video_done_ && audio_done_ && pictures_.size() == 0 &&
          sounds_.size() == 0 && !pending_audio_ &&
          (!has_audio_ || sink_.queued() == 0)) {
        if (!stop_ && !quit_ && !restarting_) {
          state_.ended_naturally = true;
        }
        break;
      }
      SDL_Delay(1);
    }
    return !stop_ || quit_ || restarting_;
  }
};
} // namespace
} // namespace newpipe
namespace newpipe {
bool run_native_media(SDL_Window *window, const NativeMediaInput &input,
                      std::string &error) {
  Player player(window, input);
  return player.run(error);
}

bool process_audio_speed_test_pcm(const float *interleaved_input,
                                  size_t total_frames,
                                  int in_sample_rate,
                                  int in_channels,
                                  int frame_samples,
                                  double speed,
                                  std::vector<int16_t> &out_stereo_48k_s16,
                                  std::string &error,
                                  bool planar_input) {
  out_stereo_48k_s16.clear();
  error.clear();
  if (!interleaved_input || total_frames == 0 || in_sample_rate <= 0 ||
      (in_channels != 1 && in_channels != 2) || frame_samples <= 0) {
    error = "Invalid audio speed test arguments";
    return false;
  }

  AudioFilterPipeline pipeline;
  Frame frame = frame_new();
  if (!frame) {
    error = "No audio frame memory";
    return false;
  }
  const AVSampleFormat fmt = planar_input ? AV_SAMPLE_FMT_FLTP : AV_SAMPLE_FMT_FLT;

  auto emit = [&](std::vector<int16_t> chunk, int /*nb_samples*/,
                  double /*rate*/) -> bool {
    out_stereo_48k_s16.insert(out_stereo_48k_s16.end(), chunk.begin(),
                              chunk.end());
    return true;
  };

  size_t offset = 0;
  while (offset < total_frames) {
    const int n = static_cast<int>(
        std::min<size_t>(static_cast<size_t>(frame_samples), total_frames - offset));
    frame->format = fmt;
    frame->sample_rate = in_sample_rate;
    av_channel_layout_default(&frame->ch_layout, in_channels);
    frame->nb_samples = n;
    int rc = av_frame_get_buffer(frame.get(), 0);
    if (rc < 0) {
      error = "Audio test frame alloc: " + av_error(rc);
      return false;
    }
    if (planar_input) {
      for (int c = 0; c < in_channels; ++c) {
        auto *dst = reinterpret_cast<float *>(frame->data[c]);
        for (int i = 0; i < n; ++i) {
          dst[i] = interleaved_input[(offset + static_cast<size_t>(i)) *
                                         static_cast<size_t>(in_channels) +
                                     static_cast<size_t>(c)];
        }
      }
    } else {
      auto *dst = reinterpret_cast<float *>(frame->data[0]);
      std::copy(interleaved_input + offset * static_cast<size_t>(in_channels),
                interleaved_input +
                    (offset + static_cast<size_t>(n)) *
                        static_cast<size_t>(in_channels),
                dst);
    }

    if (pipeline.needs_rebuild(frame.get(), speed)) {
      if (!pipeline.configure(frame.get(), speed, error)) {
        av_frame_unref(frame.get());
        return false;
      }
    }
    const bool ok = pipeline.push_frame(frame.get(), emit, error);
    av_frame_unref(frame.get());
    if (!ok)
      return false;
    offset += static_cast<size_t>(n);
  }

  return pipeline.flush(emit, error);
}
} // namespace newpipe
