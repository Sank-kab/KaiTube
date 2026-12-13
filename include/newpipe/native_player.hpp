// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "newpipe/captions.hpp"
#include "newpipe/models.hpp"
#include "newpipe/youtube_resolver.hpp"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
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
  std::string requested_audio_track_id;
  int caption_index = -1;
  bool software_only = false, resume_fallback = false;
  bool ended_naturally = false;
  bool user_quit = false;
  bool fallback_active = false;
  bool loop_enabled = false;
  bool autoplay_cancelled = false;
  bool live_chat_enabled = false;
};
struct NativeMediaInput {
  int64_t (*read)(void *, char *, uint64_t) = nullptr;
  int64_t (*seek)(void *, int64_t, int) = nullptr;
  void *cookie = nullptr;
  std::string resume_key, thumbnail_jpeg;
  std::string url, user_agent, referer, title, quality;
  bool is_live = false;
  std::shared_ptr<std::atomic_bool> cancelled =
      std::make_shared<std::atomic_bool>(false);
  std::shared_ptr<NativeMediaInput> audio;
  std::function<double()> buffered_ratio;
  std::function<bool(double, double)> prepare_seek;
  std::vector<CaptionTrack> captions;
  std::vector<SponsorSegment> sponsor_segments;
  std::vector<int> available_heights;
  std::vector<ChapterMarker> chapters;
  std::vector<AudioTrackOption> available_audio_tracks;
  std::string selected_audio_track_id;
  std::optional<StoryboardSpec> storyboard;
  std::string next_video_title;
  std::string next_video_thumbnail_url;
  std::string next_video_thumbnail_jpeg;
  std::function<bool(std::vector<SponsorSegment> &)> poll_sponsor_segments;
  std::function<std::string()> fetch_live_chat_init;
  std::function<std::optional<LiveChatBatch>(const std::string &)>
      fetch_live_chat_batch;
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
