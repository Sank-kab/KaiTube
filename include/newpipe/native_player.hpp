#pragma once
#include "newpipe/captions.hpp"
#include "newpipe/models.hpp"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
struct SDL_Window;
namespace newpipe {
struct NativePlaybackState {
  double start = 0, speed = 1, restart_at = -1;
  unsigned seek_count = 0;
  double last_seek = -1;
  double last_position = 0;
  int requested_height = -1;
  int caption_index = -1;
  bool software_only = false, resume_fallback = false;
  bool ended_naturally = false;
  bool user_quit = false;
  bool fallback_active = false;
};
struct NativeMediaInput {
  int64_t (*read)(void *, char *, uint64_t) = nullptr;
  int64_t (*seek)(void *, int64_t, int) = nullptr;
  void *cookie = nullptr;
  std::string resume_key, thumbnail_jpeg;
  std::string url, user_agent, referer, title, quality;
  std::shared_ptr<std::atomic_bool> cancelled =
      std::make_shared<std::atomic_bool>(false);
  std::shared_ptr<NativeMediaInput> audio;
  std::function<double()> buffered_ratio;
  std::function<bool(double, double)> prepare_seek;
  std::vector<CaptionTrack> captions;
  std::vector<SponsorSegment> sponsor_segments;
  std::vector<int> available_heights;
  std::function<bool(std::vector<SponsorSegment> &)> poll_sponsor_segments;
  NativePlaybackState *state = nullptr;
};
bool run_native_media(SDL_Window *window, const NativeMediaInput &input,
                      std::string &error);
bool process_audio_speed_test_pcm(const float *interleaved_input,
                                  size_t total_frames,
                                  int in_sample_rate,
                                  int in_channels,
                                  int frame_samples,
                                  double speed,
                                  std::vector<int16_t> &out_stereo_48k_s16,
                                  std::string &error,
                                  bool planar_input = true);
} // namespace newpipe
