// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/switch_player.hpp"
#include "newpipe/http_client.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/log.hpp"
#include "newpipe/native_player.hpp"
#include "newpipe/native_text.hpp"
#include "newpipe/settings_store.hpp"
#include "newpipe/ui_text.hpp"
#include "newpipe/ump.hpp"
#include "newpipe/youtube_catalog_service.hpp"
#include "newpipe/youtube_resolver.hpp"

extern "C" {
#include <libavformat/avio.h>
#include <libavutil/error.h>
}

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include <switch.h>

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <curl/curl.h>

namespace newpipe {
namespace {

constexpr const char* kUserAgent =
    "Mozilla/5.0 (Nintendo Switch; Switch-NewPipe)";
constexpr const char* kDownloadUserAgent =
    "com.google.android.youtube/20.42.38 (Linux; U; Android 14) gzip";
constexpr const char* kUmpDownloadUserAgent =
    "com.google.android.apps.youtube.vr.oculus/1.65.10 "
    "(Linux; U; Android 12L; eureka-user Build/SQ3A.220605.009.A1) gzip";
constexpr size_t kInitialStreamBufferBytes = 96 * 1024;
constexpr size_t kInitialUhdStreamBufferBytes = 192 * 1024;
constexpr size_t kMinInitialStreamBufferBytes = 64 * 1024;

std::string translate_loading_text(const std::string& value) {
    if (value == "RESOLVING YOUTUBE STREAM") {
        return newpipe::tr("player/loading/resolving_youtube_stream");
    }
    if (value == "CONTACTING PLAYER API") {
        return newpipe::tr("player/loading/contacting_player_api");
    }
    if (value == "SELECTING PLAYABLE FORMAT") {
        return newpipe::tr("player/loading/selecting_playable_format");
    }
    if (value == "REQUESTING HLS STREAM") {
        return newpipe::tr("player/loading/requesting_hls_stream");
    }
    if (value == "REQUESTING AVC STREAM") {
        return newpipe::tr("player/loading/requesting_avc_stream");
    }
    if (value == "REQUESTING PROGRESSIVE STREAM") {
        return newpipe::tr("player/loading/requesting_progressive_stream");
    }
    if (value == "REQUESTING UMP STREAM") {
        return newpipe::tr("player/loading/requesting_ump_stream");
    }
    return value;
}

struct StreamSession {
    class SwitchPlayer* player = nullptr;
    size_t position = 0;
    bool is_audio = false;
    std::shared_ptr<std::atomic_bool> cancelled;
};

struct CurlByteBuffer {
    std::vector<uint8_t> bytes;
};

struct ThreadHttpCleanupGuard {
    ~ThreadHttpCleanupGuard() {
        newpipe::cleanup_thread_http_client();
    }
};

std::string trim(std::string value) {
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), [](unsigned char ch) {
        return !std::isspace(ch);
    }));
    value.erase(std::find_if(value.rbegin(), value.rend(), [](unsigned char ch) {
        return !std::isspace(ch);
    }).base(), value.end());
    return value;
}

std::vector<std::string> split_header_fields(const std::string& header_fields) {
    std::vector<std::string> fields;
    size_t start = 0;
    while (start < header_fields.size()) {
        size_t end = header_fields.find(',', start);
        if (end == std::string::npos) {
            end = header_fields.size();
        }

        std::string field = trim(header_fields.substr(start, end - start));
        if (!field.empty()) {
            fields.push_back(std::move(field));
        }

        start = end + 1;
    }

    return fields;
}

std::string format_megabytes(double bytes) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.1f MB", bytes / (1024.0 * 1024.0));
    return buffer;
}

double clamp_double(double value, double min_value, double max_value) {
    return std::max(min_value, std::min(max_value, value));
}

bool contains_case_insensitive(std::string haystack, std::string needle) {
    std::transform(haystack.begin(), haystack.end(), haystack.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return haystack.find(needle) != std::string::npos;
}

bool is_manifest_url(const std::string& url) {
    return contains_case_insensitive(url, ".m3u8")
        || contains_case_insensitive(url, ".mpd")
        || contains_case_insensitive(url, "/manifest/")
        || contains_case_insensitive(url, "manifest.googlevideo.com");
}

std::optional<uint64_t> find_query_u64(const std::string& url, const std::string& key) {
    const std::string pattern = key + "=";
    size_t search_from = 0;
    while (true) {
        const size_t pos = url.find(pattern, search_from);
        if (pos == std::string::npos) {
            return std::nullopt;
        }

        if (pos == 0 || url[pos - 1] == '?' || url[pos - 1] == '&') {
            const size_t value_start = pos + pattern.size();
            const size_t value_end = url.find_first_of("&#", value_start);
            const std::string value = url.substr(
                value_start,
                value_end == std::string::npos ? std::string::npos : value_end - value_start);
            try {
                return static_cast<uint64_t>(std::stoull(value));
            } catch (...) {
                return std::nullopt;
            }
        }

        search_from = pos + 1;
    }
}

size_t write_at_fd(int fd, const char* data, size_t total_size, size_t offset) {
    if (::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0) {
        return 0;
    }

    size_t written_total = 0;
    while (written_total < total_size) {
        const ssize_t written =
            ::write(fd, data + written_total, total_size - written_total);
        if (written <= 0) {
            break;
        }
        written_total += static_cast<size_t>(written);
    }
    return written_total;
}

size_t read_at_fd(int fd, char* data, size_t total_size, size_t offset) {
    if (::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0) {
        return 0;
    }

    size_t read_total = 0;
    while (read_total < total_size) {
        const ssize_t read = ::read(fd, data + read_total, total_size - read_total);
        if (read <= 0) {
            break;
        }
        read_total += static_cast<size_t>(read);
    }
    return read_total;
}

size_t append_curl_bytes(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* buffer = static_cast<CurlByteBuffer*>(userdata);
    if (!buffer) {
        return 0;
    }
    const size_t total_size = size * nmemb;
    const auto* first = static_cast<const uint8_t*>(ptr);
    buffer->bytes.insert(buffer->bytes.end(), first, first + total_size);
    return total_size;
}

bool write_text_file(const std::string& path, const std::string& body) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) {
        return false;
    }

    const size_t written = std::fwrite(body.data(), 1, body.size(), file);
    std::fclose(file);
    return written == body.size();
}

void interruptible_sleep_ms(int total_ms, const std::atomic<bool>& abort_flag) {
    constexpr int kStepMs = 50;
    for (int elapsed = 0; elapsed < total_ms && !abort_flag.load(); elapsed += kStepMs) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(kStepMs, total_ms - elapsed)));
    }
}

PlaybackQualityMode quality_mode_for_height(int height) {
    if (height >= 2160) {
        return PlaybackQualityMode::UHD_2160;
    }
    if (height >= 1440) {
        return PlaybackQualityMode::HD_1440;
    }
    if (height >= 1080) {
        return PlaybackQualityMode::HD_1080;
    }
    if (height >= 720) {
        return PlaybackQualityMode::HD_720;
    }
    return PlaybackQualityMode::LOW_320;
}

class SwitchPlayer {
public:
    explicit SwitchPlayer(const PlaybackRequest& request)
        : request_(request),
          active_sponsor_segments_(request.sponsor_segments),
          sponsor_segments_loaded_(!request.sponsor_segments.empty()) {
    }

    ~SwitchPlayer() {
        cleanup();
    }

    bool run(std::string& error, bool* ended_naturally = nullptr) {
        auto report_eof = [&](bool value) {
            if (ended_naturally) {
                *ended_naturally = value;
            }
            if (request_.ended_naturally) {
                *request_.ended_naturally = value;
            }
        };
        if (request_.autoplay_cancelled) {
            *request_.autoplay_cancelled = false;
        }
        report_eof(false);

        logf("player: run begin title=%s request_url=%s", request_.title.c_str(), request_.url.c_str());
        appletSetMediaPlaybackState(true);
        set_loading_status(
            newpipe::tr("player/loading/preparing_playback"),
            request_.title);

        if (!init_sdl(error)) {
            logf("player: init_sdl failed error=%s", error.c_str());
            return false;
        }

        const auto app_settings = SettingsStore::instance().settings();
        NativePlaybackState playback;
        playback.start = request_.start_seconds;
        playback.speed = app_settings.default_playback_speed;
        playback.software_only = false;
        bool prepare = true;
        bool prepare_fallback = false;
        while (true) {
            if (prepare) {
                start_prepare(prepare_fallback);
                if (!wait_for_prepare(error)) {
                    return prepare_cancelled_.load();
                }
                prepare_fallback = false;
            }

            auto cancelled = std::make_shared<std::atomic_bool>(false);
            StreamSession session;
            session.player = this;
            session.cancelled = cancelled;
            StreamSession audio_session;
            audio_session.player = this;
            audio_session.is_audio = true;
            audio_session.cancelled = cancelled;

            NativeMediaInput source;
            source.cancelled = cancelled;
            source.state = &playback;
            source.resume_key = active_is_live_ ? std::string() : request_.url;
            source.thumbnail_jpeg = request_.thumbnail_jpeg;
            source.title = request_.title;
            source.quality = active_quality_label_;
            source.is_live = active_is_live_;
            source.captions = active_captions_;
            source.available_heights = active_available_heights_;
            source.chapters = active_chapters_;
            source.available_audio_tracks = active_audio_tracks_;
            source.selected_audio_track_id = active_selected_audio_track_id_;
            source.storyboard = active_storyboard_;
            source.next_video_title = active_is_live_ ? std::string() : request_.next_video_title;
            source.next_video_thumbnail_url = active_is_live_ ? std::string() : request_.next_video_thumbnail_url;
            source.next_video_thumbnail_jpeg = active_is_live_ ? std::string() : request_.next_video_thumbnail_jpeg;
            if (const auto vid = YouTubeResolver::extract_video_id(request_.url)) {
                const std::string live_vid = *vid;
                source.fetch_live_chat_init = [live_vid]() {
                    YouTubeCatalogService catalog;
                    return catalog.fetch_live_chat_continuation(live_vid);
                };
                source.fetch_live_chat_batch = [](const std::string& continuation) {
                    YouTubeCatalogService catalog;
                    return catalog.fetch_live_chat(continuation);
                };
            }
            {
                std::lock_guard<std::mutex> lock(sponsor_mutex_);
                source.sponsor_segments = active_sponsor_segments_;
            }
            source.poll_sponsor_segments = [this](std::vector<SponsorSegment>& out) -> bool {
                if (!sponsor_fetch_done_.load()) {
                    return false;
                }
                std::lock_guard<std::mutex> lock(sponsor_mutex_);
                out = active_sponsor_segments_;
                return true;
            };
            if (use_stream_bridge_) {
                source.read = &SwitchPlayer::native_stream_read;
                source.seek = &SwitchPlayer::native_stream_seek;
                source.cookie = &session;
                source.buffered_ratio = [this]() { return buffered_ratio().value_or(0.0); };
                source.prepare_seek = [this, cancelled](double target, double duration) {
                    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                    while (!cancelled->load()) {
                        auto ratio = buffered_ratio();
                        if (ratio && (*ratio >= 0.999 || (duration > 0 && *ratio * duration >= target + 15))) {
                            return true;
                        }
                        {
                            std::lock_guard<std::mutex> lock(stream_mutex_);
                            if (stream_download_done_) {
                                return false;
                            }
                        }
                        if (std::chrono::steady_clock::now() > deadline) {
                            return false;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    }
                    return false;
                };
            } else {
                source.url = active_local_media_path_.empty() ? active_url_ : active_local_media_path_;
            }

            const std::string effective_ua = !active_user_agent_.empty()
                ? active_user_agent_
                : std::string(kDownloadUserAgent);
            if (!active_external_audio_url_.empty()) {
                source.audio = std::make_shared<NativeMediaInput>();
                source.audio->cancelled = cancelled;
                source.audio->buffered_ratio = [this]() { return audio_download_done_.load() ? 1.0 : 0.0; };
                if (audio_cache_fd_ >= 0) {
                    source.audio->read = &SwitchPlayer::native_stream_read;
                    source.audio->seek = &SwitchPlayer::native_stream_seek;
                    source.audio->cookie = &audio_session;
                } else {
                    source.audio->url = active_external_audio_url_;
                }
                source.audio->user_agent = effective_ua;
                source.audio->referer = active_referer_;
            }
            source.user_agent = effective_ua;
            source.referer = active_referer_;

            playback.ended_naturally = false;
            playback.user_quit = false;
            error.clear();
            const bool ok = run_native_media(window_, source, error);
            const bool stream_failed =
                !playback.user_quit && (video_stream_failed_midstream() || audio_stream_failed_midstream());
            logf("player: native returned ok=%d restart=%.3f eof=%d quit=%d stream_failed=%d",
                 ok ? 1 : 0,
                 playback.restart_at,
                 playback.ended_naturally ? 1 : 0,
                 playback.user_quit ? 1 : 0,
                 stream_failed ? 1 : 0);

            // Handle in-player restart (quality/audio track change or resume retry).
            if (ok && playback.restart_at >= 0) {
                playback.start = playback.restart_at;
                const bool quality_change = playback.requested_height >= 0;
                const bool audio_change = !playback.requested_audio_track_id.empty();
                prepare = quality_change || audio_change;
                if (prepare) {
                    if (quality_change) {
                        if (playback.requested_height == 0) {
                            quality_override_ = PlaybackQualityMode::BEST;
                        } else {
                            quality_override_ = quality_mode_for_height(playback.requested_height);
                        }
                    }
                    if (audio_change) {
                        audio_track_override_ = playback.requested_audio_track_id;
                    }
                    stop_stream_bridge();
                    stop_audio_prefetch();
                    set_loading_status(newpipe::ui("CAMBIO QUALITA"), newpipe::ui("PREPARAZIONE VIDEO"));
                }
                continue;
            }

            // On playback failure or mid-stream download failure, switch to fallback stream if available.
            if ((!ok || stream_failed) && !playback.user_quit && !fallback_attempted_ && !fallback_url_.empty()) {
                logf("player: primary stream failed (ok=%d stream_failed=%d err=%s), switching to fallback quality=%s",
                     ok ? 1 : 0,
                     stream_failed ? 1 : 0,
                     error.c_str(),
                     fallback_quality_label_.c_str());
                playback.start = playback.last_position > 1.0 ? playback.last_position : request_.start_seconds;
                playback.restart_at = -1;
                playback.requested_height = -1;
                playback.resume_fallback = false;
                playback.fallback_active = true;
                prepare = true;
                prepare_fallback = true;
                set_loading_status(
                    newpipe::tr("player/loading/stream_720_failed"),
                    newpipe::tr("player/loading/fallback_safe_stream"));
                continue;
            }

            if (!ok || stream_failed) {
                if (error.empty()) {
                    std::string stream_err;
                    {
                        std::lock_guard<std::mutex> lock(stream_mutex_);
                        stream_err = stream_download_error_;
                    }
                    std::string audio_err;
                    {
                        std::lock_guard<std::mutex> lock(audio_mutex_);
                        audio_err = audio_download_error_;
                    }
                    error = !stream_err.empty()
                        ? stream_err
                        : (!audio_err.empty() ? audio_err : "stream download failed");
                }
                return false;
            }

            if (request_.autoplay_cancelled) {
                *request_.autoplay_cancelled = playback.autoplay_cancelled;
            }
            report_eof(playback.ended_naturally && !playback.user_quit && !playback.autoplay_cancelled);
            return true;
        }
    }

private:
    static int64_t native_stream_read(void* cookie, char* buffer, uint64_t bytes) {
        auto* stream = static_cast<StreamSession*>(cookie);
        auto* p = stream->player;
        std::mutex& mutex = stream->is_audio ? p->audio_mutex_ : p->stream_mutex_;
        auto& cv = stream->is_audio ? p->audio_cv_ : p->stream_cv_;
        auto count = [&]() {
            return stream->is_audio ? p->audio_downloaded_bytes_.load() : p->streamed_bytes_atomic_.load();
        };
        auto done = [&]() {
            return stream->is_audio ? p->audio_download_done_.load() : p->stream_download_done_atomic_.load();
        };
        size_t available = 0;
        int read_fd = -1;
        {
            std::unique_lock<std::mutex> lock(mutex);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
            while (stream->position >= count() && !done()) {
                if (stream->cancelled && stream->cancelled->load()) {
                    return -2;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    log_line("player: cache read timeout");
                    return -1;
                }
                cv.wait_for(lock, std::chrono::milliseconds(50));
            }
            if (stream->cancelled && stream->cancelled->load()) {
                return -2;
            }
            const size_t total = count();
            available = total > stream->position ? total - stream->position : 0;
            if (!available) {
                return (stream->is_audio ? p->audio_download_success_.load() : p->stream_download_success_) ? 0 : -1;
            }
            read_fd = stream->is_audio
                ? (p->audio_read_fd_ >= 0 ? p->audio_read_fd_ : p->audio_cache_fd_)
                : (p->stream_read_fd_ >= 0 ? p->stream_read_fd_ : p->stream_cache_fd_);
            if (read_fd < 0) {
                return -1;
            }
            // If using a dedicated read-only FD, release mutex before SD read
            // so CURL writes and 60Hz HUD polling never block on SD reads.
            if (stream->is_audio ? (p->audio_read_fd_ >= 0) : (p->stream_read_fd_ >= 0)) {
                lock.unlock();
                size_t got = read_at_fd(read_fd, buffer, std::min<size_t>(available, bytes), stream->position);
                stream->position += got;
                return got ? static_cast<int64_t>(got) : -1;
            }
            size_t got = read_at_fd(read_fd, buffer, std::min<size_t>(available, bytes), stream->position);
            stream->position += got;
            return got ? static_cast<int64_t>(got) : -1;
        }
    }

    static int64_t native_stream_seek(void* cookie, int64_t offset, int whence) {
        auto* stream = static_cast<StreamSession*>(cookie);
        auto* p = stream->player;
        size_t available = stream->is_audio ? p->audio_downloaded_bytes_.load() : p->streamed_bytes_atomic_.load();
        bool done = stream->is_audio ? p->audio_download_done_.load() : p->stream_download_done_atomic_.load();
        if (whence & AVSEEK_SIZE) {
            return done ? static_cast<int64_t>(available) : AVERROR(ENOSYS);
        }
        whence &= ~AVSEEK_FORCE;
        int64_t target = whence == SEEK_SET
            ? offset
            : whence == SEEK_CUR
                ? static_cast<int64_t>(stream->position) + offset
                : whence == SEEK_END && done
                    ? static_cast<int64_t>(available) + offset
                    : -1;
        if (target < 0 || static_cast<uint64_t>(target) > available) {
            return AVERROR(ENOSYS);
        }
        stream->position = static_cast<size_t>(target);
        return target;
    }

    static int on_curl_progress(
        void* clientp,
        curl_off_t dltotal,
        curl_off_t dlnow,
        curl_off_t /*ultotal*/,
        curl_off_t /*ulnow*/) {
        auto* player = static_cast<SwitchPlayer*>(clientp);
        if (player->stream_abort_.load()) {
            return 1;
        }
        player->update_download_progress(dltotal, dlnow);
        return 0;
    }

    static int on_video_chunk_progress(
        void* clientp,
        curl_off_t /*dltotal*/,
        curl_off_t /*dlnow*/,
        curl_off_t /*ultotal*/,
        curl_off_t /*ulnow*/) {
        auto* player = static_cast<SwitchPlayer*>(clientp);
        return player->stream_abort_.load() ? 1 : 0;
    }

    static size_t on_stream_write(void* ptr, size_t size, size_t nmemb, void* userdata) {
        auto* player = static_cast<SwitchPlayer*>(userdata);
        if (player->stream_abort_.load()) {
            return 0;
        }
        const size_t total_size = size * nmemb;
        size_t written = 0;
        if (player->stream_read_fd_ < 0) {
            // Shared FD fallback (Horizon OS sdmc: exclusive O_RDWR lock):
            // serialize lseek+write with native_stream_read()'s lseek+read.
            std::lock_guard<std::mutex> lock(player->stream_mutex_);
            if (player->stream_cache_fd_ < 0) {
                return 0;
            }
            const size_t write_offset = player->streamed_bytes_;
            written = write_at_fd(
                player->stream_cache_fd_, static_cast<const char*>(ptr), total_size, write_offset);
            player->streamed_bytes_ = write_offset + written;
            player->streamed_bytes_atomic_.store(player->streamed_bytes_);
        } else {
            const int fd = player->stream_cache_fd_;
            if (fd < 0) {
                return 0;
            }
            const size_t write_offset = player->streamed_bytes_atomic_.load();
            written = write_at_fd(
                fd, static_cast<const char*>(ptr), total_size, write_offset);
            const size_t next_bytes = write_offset + written;
            std::lock_guard<std::mutex> lock(player->stream_mutex_);
            player->streamed_bytes_ = next_bytes;
            player->streamed_bytes_atomic_.store(next_bytes);
        }
        player->stream_cv_.notify_all();
        return written;
    }

    static size_t on_audio_stream_write(void* ptr, size_t size, size_t nmemb, void* userdata) {
        auto* player = static_cast<SwitchPlayer*>(userdata);
        if (player->audio_download_abort_.load()) {
            return 0;
        }
        const size_t total_size = size * nmemb;
        size_t write_offset = 0;
        size_t written = 0;
        if (player->audio_read_fd_ < 0) {
            // Shared FD fallback (Horizon OS sdmc: exclusive O_RDWR lock):
            // serialize lseek+write with native_stream_read()'s lseek+read.
            std::lock_guard<std::mutex> lock(player->audio_mutex_);
            if (player->audio_cache_fd_ < 0) {
                return 0;
            }
            write_offset = player->audio_downloaded_bytes_.load();
            written = write_at_fd(
                player->audio_cache_fd_, static_cast<const char*>(ptr), total_size, write_offset);
            player->audio_downloaded_bytes_.store(write_offset + written);
        } else {
            const int fd = player->audio_cache_fd_;
            if (fd < 0) {
                return 0;
            }
            write_offset = player->audio_downloaded_bytes_.load();
            written = write_at_fd(
                fd, static_cast<const char*>(ptr), total_size, write_offset);
            std::lock_guard<std::mutex> lock(player->audio_mutex_);
            player->audio_downloaded_bytes_.store(write_offset + written);
        }
        if (write_offset == 0 && written > 0) {
            logf("player: audio first bytes received=%zu", written);
        }
        player->audio_cv_.notify_all();
        return written;
    }

    static int on_audio_curl_progress(
        void* clientp,
        curl_off_t /*dltotal*/,
        curl_off_t /*dlnow*/,
        curl_off_t /*ultotal*/,
        curl_off_t /*ulnow*/) {
        auto* player = static_cast<SwitchPlayer*>(clientp);
        return player->audio_download_abort_.load() ? 1 : 0;
    }

    void set_loading_status(const std::string& title, const std::string& detail) {
        std::lock_guard<std::mutex> lock(status_mutex_);
        if (title == loading_title_ && detail == loading_detail_) {
            return;
        }
        loading_title_ = title;
        loading_detail_ = detail;
        logf("player: status title=%s detail=%s", loading_title_.c_str(), loading_detail_.c_str());
    }

    std::pair<std::string, std::string> get_loading_status() const {
        std::lock_guard<std::mutex> lock(status_mutex_);
        return {loading_title_, loading_detail_};
    }

    bool activate_fallback_stream(std::string& error) {
        if (fallback_attempted_ || fallback_url_.empty()) {
            return false;
        }

        fallback_attempted_ = true;
        logf("player: activating fallback stream quality=%s url=%s",
             fallback_quality_label_.c_str(),
             fallback_url_.c_str());
        set_loading_status(
            newpipe::tr("player/loading/stream_720_failed"),
            newpipe::tr("player/loading/fallback_safe_stream"));

        stop_stream_bridge();
        stop_audio_prefetch();
        if (!active_local_media_path_.empty()) {
            std::remove(active_local_media_path_.c_str());
            active_local_media_path_.clear();
        }

        active_url_ = fallback_url_;
        active_referer_ = fallback_referer_;
        active_http_header_fields_ = fallback_http_header_fields_;
        active_quality_label_ = fallback_quality_label_;
        active_user_agent_ = fallback_user_agent_;
        active_hls_bitrate_ = 0;
        active_external_audio_url_ = fallback_external_audio_url_;
        active_use_ump_ = false;
        active_is_live_ = active_is_live_ && is_manifest_url(fallback_url_);

        if (!start_stream_bridge_if_needed(error)) {
            return false;
        }
        start_audio_prefetch_if_needed();
        return true;
    }

    bool prepare_stream(std::string& error) {
        stop_stream_bridge();
        stop_audio_prefetch();
        use_stream_bridge_ = false;
        active_local_media_path_.clear();
        audio_download_done_.store(false);
        audio_download_success_.store(false);
        audio_download_abort_.store(false);
        audio_downloaded_bytes_.store(0);
        audio_download_error_.clear();
        stream_total_bytes_ = 0;
        audio_total_bytes_ = 0;
        active_url_ = request_.url;
        active_referer_ = request_.referer;
        active_http_header_fields_ = request_.http_header_fields;
        active_quality_label_.clear();
        active_user_agent_.clear();
        active_captions_.clear();
        active_audio_language_.clear();
        active_hls_bitrate_ = 0;
        active_external_audio_url_.clear();
        fallback_url_.clear();
        fallback_referer_.clear();
        fallback_http_header_fields_.clear();
        fallback_quality_label_.clear();
        fallback_user_agent_.clear();
        fallback_external_audio_url_.clear();
        fallback_attempted_ = false;
        active_use_ump_ = false;
        active_is_live_ = false;

        if (!YouTubeResolver::is_youtube_url(request_.url)) {
            set_loading_status(
                newpipe::tr("player/loading/opening_direct_media"),
                newpipe::tr("player/loading/non_youtube_url"));
            return true;
        }

        // Fetch SponsorBlock segments asynchronously so slow/offline SponsorBlock
        // NEVER delays video resolution or time-to-first-frame.
        if (!sponsor_segments_loaded_ && !sponsor_thread_.joinable()
            && SettingsStore::instance().settings().sponsorblock_enabled) {
            if (const auto video_id = YouTubeResolver::extract_video_id(request_.url)) {
                const std::string id = *video_id;
                sponsor_fetch_done_.store(false);
                sponsor_abort_.store(false);
                sponsor_thread_ = std::thread([this, id]() {
                    ThreadHttpCleanupGuard http_cleanup;
                    HttpCancelScope cancel_scope(&sponsor_abort_);
                    std::vector<SponsorSegment> fetched;
                    try {
                        YouTubeCatalogService catalog;
                        fetched = catalog.fetch_sponsor_segments(id);
                    } catch (...) {
                    }
                    {
                        std::lock_guard<std::mutex> lock(sponsor_mutex_);
                        if (!fetched.empty()) {
                            active_sponsor_segments_ = std::move(fetched);
                        }
                        sponsor_segments_loaded_ = true;
                    }
                    sponsor_fetch_done_.store(true);
                });
            }
        }

        // Use YouTubeResolver's own thread-safe cache (invalidated immediately
        // when Settings playback_quality changes) as the single source of truth.
        YouTubeResolver resolver;
        resolver.set_quality_override(quality_override_);
        resolver.set_audio_track_override(audio_track_override_);
        auto resolved = resolver.resolve(
            request_.url,
            error,
            [this](const std::string& title, const std::string& detail) {
                set_loading_status(translate_loading_text(title), translate_loading_text(detail));
            });
        if (!resolved.has_value()) {
            return false;
        }

        if (prepare_cancelled_) {
            return false;
        }

        active_captions_ = resolved->captions;
        if (!resolved->chapters.empty()) {
            active_chapters_ = resolved->chapters;
        }
        if (!resolved->available_audio_tracks.empty()) {
            active_audio_tracks_ = resolved->available_audio_tracks;
        }
        active_selected_audio_track_id_ = resolved->selected_audio_track_id;
        if (resolved->storyboard.has_value()) {
            active_storyboard_ = resolved->storyboard;
        }
        for (int h : resolved->available_heights) {
            if ((h == 360 || h == 720 || h == 1080 || h == 1440 || h == 2160)
                && std::find(active_available_heights_.begin(), active_available_heights_.end(), h)
                    == active_available_heights_.end()) {
                active_available_heights_.push_back(h);
            }
        }
        std::sort(active_available_heights_.begin(), active_available_heights_.end());
        active_url_ = resolved->stream_url;
        active_referer_ = resolved->referer;
        active_http_header_fields_ = resolved->http_header_fields;
        active_quality_label_ = resolved->quality_label;
        active_user_agent_ = resolved->user_agent;
        active_audio_language_ = resolved->audio_language;
        active_hls_bitrate_ = resolved->hls_bitrate;
        active_external_audio_url_ = resolved->external_audio_url;
        fallback_url_ = resolved->fallback_stream_url;
        fallback_referer_ = resolved->fallback_referer;
        fallback_http_header_fields_ = resolved->fallback_http_header_fields;
        fallback_quality_label_ = resolved->fallback_quality_label;
        fallback_user_agent_ = resolved->fallback_user_agent;
        fallback_external_audio_url_ = resolved->fallback_external_audio_url;
        active_use_ump_ = resolved->use_ump;
        active_is_live_ = resolved->is_live;
        if (!active_is_live_ && !resolved->playlist_body.empty()
            && resolved->playlist_body.find("#EXTINF:") != std::string::npos
            && resolved->playlist_body.find("#EXT-X-ENDLIST") == std::string::npos
            && resolved->playlist_body.find("#EXT-X-PLAYLIST-TYPE:VOD") == std::string::npos) {
            active_is_live_ = true;
            log_line("player: fallback-detected live HLS media playlist (no EXT-X-ENDLIST)");
        }

        if (!resolved->playlist_body.empty()) {
#ifdef __SWITCH__
            active_local_media_path_ = "sdmc:/switch/kaitube_native_selected.m3u8";
#else
            active_local_media_path_ = "/tmp/switch_newpipe_selected.m3u8";
#endif
            std::remove(active_local_media_path_.c_str());
            if (!write_text_file(active_local_media_path_, resolved->playlist_body)) {
                error = "local HLS playlist write failed";
                return false;
            }
            active_url_ = active_local_media_path_;
            logf("player: wrote local playlist path=%s bytes=%zu",
                 active_local_media_path_.c_str(),
                 resolved->playlist_body.size());
        }

        std::string detail = active_quality_label_.empty()
            ? newpipe::tr("player/loading/direct_stream_ready")
            : active_quality_label_;
        if (active_is_live_) {
            detail += " " + newpipe::tr("player/status/live");
        }
        set_loading_status(newpipe::tr("player/loading/opening_media_stream"), detail);
        logf("player: resolved YouTube stream quality=%s hls_bitrate=%d is_live=%d",
             active_quality_label_.c_str(),
             active_hls_bitrate_,
             active_is_live_ ? 1 : 0);

        if (!start_stream_bridge_if_needed(error)) {
            if (!prepare_cancelled_ && !fallback_url_.empty() && activate_fallback_stream(error)) {
                return true;
            }
            return false;
        }
        start_audio_prefetch_if_needed();
        return true;
    }

    bool start_stream_bridge_if_needed(std::string& error) {
        if (active_is_live_) {
            set_loading_status(
                newpipe::tr("player/loading/opening_live_stream"),
                newpipe::tr("player/loading/direct_playback"));
            return true;
        }

        if (is_manifest_url(active_url_)) {
            set_loading_status(
                newpipe::tr("player/loading/opening_media_stream"),
                newpipe::tr("player/loading/direct_dash_playback"));
            return true;
        }

        if (active_url_.rfind("http://", 0) != 0 && active_url_.rfind("https://", 0) != 0) {
            return true;
        }

        return start_stream_bridge(error);
    }

    void stop_stream_bridge() {
        stream_abort_.store(true);
        stream_cv_.notify_all();

        if (stream_download_thread_.joinable()) {
            stream_download_thread_.join();
        }

        {
            std::lock_guard<std::mutex> lock(stream_mutex_);
            if (stream_read_fd_ >= 0) {
                ::close(stream_read_fd_);
                stream_read_fd_ = -1;
            }
            if (stream_cache_fd_ >= 0) {
                ::close(stream_cache_fd_);
                stream_cache_fd_ = -1;
            }
            streamed_bytes_ = 0;
            stream_download_done_ = false;
            stream_download_success_ = false;
            stream_download_error_.clear();
        }
        streamed_bytes_atomic_.store(0);
        stream_download_done_atomic_.store(false);
        stream_download_success_atomic_.store(false);
        stream_total_bytes_ = 0;

        if (!stream_cache_path_.empty()) {
            std::remove(stream_cache_path_.c_str());
        }

        stream_abort_.store(false);
        use_stream_bridge_ = false;
    }

    void update_download_progress(curl_off_t dltotal, curl_off_t dlnow) {
        const auto now = std::chrono::steady_clock::now();
        if (dlnow > 0 && now - last_progress_update_ < std::chrono::milliseconds(200)
            && (dltotal <= 0 || dlnow < dltotal)) {
            return;
        }

        last_progress_update_ = now;
        std::string detail;
        if (dltotal > 0) {
            detail = format_megabytes(static_cast<double>(dlnow))
                + " / " + format_megabytes(static_cast<double>(dltotal));
        } else {
            detail = format_megabytes(static_cast<double>(dlnow))
                + " " + newpipe::tr("player/loading/received");
        }
        set_loading_status(newpipe::tr("player/loading/downloading_video_data"), detail);
    }

    static std::string build_ranged_url(const std::string& base_url, const std::string& range, int rn) {
        std::string url = base_url;
        url += (url.find('?') == std::string::npos) ? "?" : "&";
        url += "range=" + range + "&rn=" + std::to_string(rn);
        return url;
    }

    static bool perform_ump_request(
        CURL* curl,
        const std::string& base_url,
        uint64_t range_start,
        uint64_t range_end,
        int request_number,
        std::vector<uint8_t>& media_data,
        long& status_code) {
        if (!curl) {
            return false;
        }

        constexpr std::array<uint8_t, 2> kUmpRequestBody = {120, 0};
        std::string request_url = build_ump_request_url(
            base_url, range_start, range_end, request_number);
        for (int redirect_count = 0; redirect_count < 5; ++redirect_count) {
            CurlByteBuffer response;
            curl_easy_setopt(curl, CURLOPT_URL, request_url.c_str());
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, kUmpRequestBody.data());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(kUmpRequestBody.size()));
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &append_curl_bytes);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);

            const CURLcode result = curl_easy_perform(curl);
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_code);
            if (result != CURLE_OK || status_code < 200 || status_code >= 300) {
                logf("player: UMP request failed curl=%d status=%ld",
                     static_cast<int>(result), status_code);
                return false;
            }

            const auto parsed = parse_ump_response(response.bytes.data(), response.bytes.size());
            if (!parsed.complete) {
                logf("player: incomplete UMP envelope bytes=%zu", response.bytes.size());
                return false;
            }
            for (int protection_status : parsed.stream_protection_statuses) {
                logf("player: UMP stream protection status=%d", protection_status);
                if (protection_status >= 3) {
                    return false;
                }
            }
            if (!parsed.redirect_url.empty()) {
                request_url = merge_ump_redirect_parameters(parsed.redirect_url, request_url);
                continue;
            }
            if (parsed.media_data.empty()) {
                log_line("player: UMP response contained no media data");
                return false;
            }
            media_data = parsed.media_data;
            return true;
        }

        log_line("player: too many UMP redirects");
        return false;
    }

    bool perform_chunked_ranged_download(long& status_code) {
        constexpr uint64_t kFirstChunkBytes = 512 * 1024;
        constexpr uint64_t kSteadyChunkBytes = 2 * 1024 * 1024;
        constexpr int kMaxRetries = 5;
        const auto total_size = find_query_u64(active_url_, "clen");
        if (!total_size.has_value() || *total_size == 0) {
            log_line("player: ranged download missing clen");
            return false;
        }

        const auto extra_headers = split_header_fields(active_http_header_fields_);
        CURL* ch = curl_easy_init();
        if (!ch) {
            log_line("player: ranged download curl init failed");
            return false;
        }
        struct curl_slist* ch_headers = nullptr;
        for (const auto& h : extra_headers) {
            ch_headers = curl_slist_append(ch_headers, h.c_str());
        }
        const char* chunk_ua = active_use_ump_
            ? kUmpDownloadUserAgent
            : (!active_user_agent_.empty() ? active_user_agent_.c_str() : kDownloadUserAgent);
        curl_easy_setopt(ch, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(ch, CURLOPT_MAXREDIRS, 10L);
        curl_easy_setopt(ch, CURLOPT_USERAGENT, chunk_ua);
        curl_easy_setopt(ch, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(ch, CURLOPT_SSL_VERIFYHOST, 2L);
        curl_easy_setopt(ch, CURLOPT_CAINFO, "romfs:/certs/cacert.pem");
        curl_easy_setopt(ch, CURLOPT_CONNECTTIMEOUT, 8L);
        curl_easy_setopt(ch, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(ch, CURLOPT_TCP_NODELAY, 1L);
        curl_easy_setopt(ch, CURLOPT_BUFFERSIZE, 65536L);
        curl_easy_setopt(ch, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(ch, CURLOPT_MAXCONNECTS, 2L);
        curl_easy_setopt(ch, CURLOPT_MAXAGE_CONN, 30L);
        curl_easy_setopt(ch, CURLOPT_HTTPHEADER, ch_headers);
        curl_easy_setopt(ch, CURLOPT_XFERINFOFUNCTION, &SwitchPlayer::on_video_chunk_progress);
        curl_easy_setopt(ch, CURLOPT_XFERINFODATA, this);
        curl_easy_setopt(ch, CURLOPT_NOPROGRESS, 0L);
        if (!active_use_ump_) {
            curl_easy_setopt(ch, CURLOPT_WRITEFUNCTION, &SwitchPlayer::on_stream_write);
            curl_easy_setopt(ch, CURLOPT_WRITEDATA, this);
        }
        if (!active_referer_.empty()) {
            curl_easy_setopt(ch, CURLOPT_REFERER, active_referer_.c_str());
        }

        bool completed = false;
        int rn = 0;
        while (!stream_abort_.load()) {
            const size_t chunk_start = streamed_bytes_atomic_.load();

            if (chunk_start >= *total_size) {
                status_code = 206;
                completed = true;
                break;
            }

            const uint64_t chunk_len = (rn == 0) ? kFirstChunkBytes : kSteadyChunkBytes;
            const uint64_t chunk_end = std::min<uint64_t>(
                *total_size - 1, static_cast<uint64_t>(chunk_start) + chunk_len - 1);
            const std::string range = std::to_string(chunk_start) + "-" + std::to_string(chunk_end);
            const std::string chunk_url = build_ranged_url(active_url_, range, rn);
            update_download_progress(static_cast<curl_off_t>(*total_size), static_cast<curl_off_t>(chunk_start));

            bool chunk_ok = false;
            for (int retry = 0; retry < kMaxRetries && !stream_abort_.load(); ++retry) {
                if (retry > 0) {
                    logf("player: ranged chunk retry %d range=%s", retry, range.c_str());
                    interruptible_sleep_ms(1000 * retry, stream_abort_);
                    if (stream_abort_.load()) {
                        break;
                    }
                }

                CURLcode result = CURLE_OK;
                curl_easy_setopt(ch, CURLOPT_FRESH_CONNECT, retry > 0 ? 1L : 0L);
                if (active_use_ump_) {
                    std::vector<uint8_t> media_data;
                    if (perform_ump_request(
                            ch,
                            active_url_,
                            chunk_start,
                            chunk_end,
                            rn,
                            media_data,
                            status_code)
                        && on_stream_write(media_data.data(), 1, media_data.size(), this)
                            == media_data.size()) {
                        chunk_ok = true;
                        break;
                    }
                    result = CURLE_HTTP_RETURNED_ERROR;
                } else {
                    curl_easy_setopt(ch, CURLOPT_URL, chunk_url.c_str());
                    result = curl_easy_perform(ch);
                    curl_easy_getinfo(ch, CURLINFO_RESPONSE_CODE, &status_code);
                    if (result == CURLE_OK && (status_code == 206 || status_code == 200)) {
                        chunk_ok = true;
                        break;
                    }
                }
                if (stream_abort_.load()) {
                    break;
                }
                logf("player: ranged chunk failed range=%s curl=%d status=%ld attempt=%d",
                     range.c_str(),
                     static_cast<int>(result),
                     status_code,
                     retry + 1);
            }

            if (!chunk_ok) {
                break;
            }

            size_t chunk_written = 0;
            {
                std::lock_guard<std::mutex> lock(stream_mutex_);
                chunk_written = streamed_bytes_ - chunk_start;
            }
            if (chunk_written == 0) {
                logf("player: ranged chunk empty range=%s", range.c_str());
                break;
            }
            ++rn;
        }

        curl_slist_free_all(ch_headers);
        curl_easy_cleanup(ch);
        return completed;
    }

    bool start_stream_bridge(std::string& error) {
        set_loading_status(
            newpipe::tr("player/loading/downloading_video_data"),
            newpipe::tr("player/loading/starting_transfer"));

#ifdef __SWITCH__
        stream_cache_path_ = "sdmc:/switch/kaitube_native_stream.cache";
#else
        stream_cache_path_ = "/tmp/switch_newpipe_stream.cache";
#endif

        std::remove(stream_cache_path_.c_str());
        stream_cache_fd_ = ::open(stream_cache_path_.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0666);
        if (stream_cache_fd_ < 0) {
            error = "stream cache file open failed";
            return false;
        }
        stream_read_fd_ = ::open(stream_cache_path_.c_str(), O_RDONLY);

        {
            std::lock_guard<std::mutex> lock(stream_mutex_);
            streamed_bytes_ = 0;
            stream_download_done_ = false;
            stream_download_success_ = false;
            stream_download_error_.clear();
        }
        streamed_bytes_atomic_.store(0);
        stream_download_done_atomic_.store(false);
        stream_download_success_atomic_.store(false);

        stream_total_bytes_ = find_query_u64(active_url_, "clen").value_or(0);
        stream_abort_.store(false);
        last_progress_update_ = std::chrono::steady_clock::time_point{};
        stream_download_thread_ = std::thread([this]() {
            ThreadHttpCleanupGuard http_cleanup;
            const bool is_googlevideo = contains_case_insensitive(active_url_, "googlevideo.com/videoplayback");
            const bool has_ratebypass = contains_case_insensitive(active_url_, "ratebypass=yes");

            long status_code = 0;
            CURLcode result = CURLE_OK;

            if (is_googlevideo && !has_ratebypass) {
                log_line(active_use_ump_
                    ? "player: using tokenless Android VR UMP ranged download"
                    : "player: using chunked ranged download");
                const bool ok = perform_chunked_ranged_download(status_code);
                result = ok ? CURLE_OK : CURLE_HTTP_RETURNED_ERROR;
            } else {
                CURL* curl = curl_easy_init();
                if (!curl) {
                    std::lock_guard<std::mutex> lock(stream_mutex_);
                    stream_download_done_ = true;
                    stream_download_success_ = false;
                    stream_download_error_ = "curl init failed";
                    stream_cv_.notify_all();
                    return;
                }

                struct curl_slist* header_list = nullptr;
                const auto extra_headers = split_header_fields(active_http_header_fields_);
                for (const auto& header : extra_headers) {
                    header_list = curl_slist_append(header_list, header.c_str());
                }

                const char* ua = is_googlevideo
                    ? (active_use_ump_
                        ? kUmpDownloadUserAgent
                        : (!active_user_agent_.empty() ? active_user_agent_.c_str() : kDownloadUserAgent))
                    : (!active_user_agent_.empty() ? active_user_agent_.c_str() : kUserAgent);

                curl_easy_setopt(curl, CURLOPT_URL, active_url_.c_str());
                curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
                curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
                curl_easy_setopt(curl, CURLOPT_USERAGENT, ua);
                curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
                curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
                curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/certs/cacert.pem");
                curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
                curl_easy_setopt(curl, CURLOPT_TIMEOUT, 0L);
                curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
                curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 65536L);
                curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(curl, CURLOPT_MAXCONNECTS, 2L);
                curl_easy_setopt(curl, CURLOPT_MAXAGE_CONN, 30L);
                curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &SwitchPlayer::on_stream_write);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, this);
                curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &SwitchPlayer::on_curl_progress);
                curl_easy_setopt(curl, CURLOPT_XFERINFODATA, this);
                curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
                if (!active_referer_.empty()) {
                    curl_easy_setopt(curl, CURLOPT_REFERER, active_referer_.c_str());
                }
                if (has_ratebypass) {
                    log_line("player: using direct download (ratebypass)");
                }
                result = curl_easy_perform(curl);
                curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_code);
                curl_slist_free_all(header_list);
                curl_easy_cleanup(curl);
            }

            const bool dl_success =
                !stream_abort_.load() && result == CURLE_OK
                && ((status_code >= 200 && status_code < 300) || status_code == 206);
            {
                std::lock_guard<std::mutex> lock(stream_mutex_);
                stream_download_done_ = true;
                stream_download_success_ = dl_success;
                if (!stream_download_success_) {
                    logf("player: stream download failed url=%s curl=%d status=%ld",
                         active_url_.c_str(),
                         static_cast<int>(result),
                         status_code);
                    stream_download_error_ = stream_abort_.load()
                        ? "stream aborted"
                        : "video stream download failed";
                } else {
                    logf("player: stream download complete bytes=%zu", streamed_bytes_);
                }
            }
            stream_download_success_atomic_.store(dl_success);
            stream_download_done_atomic_.store(true);
            stream_cv_.notify_all();
        });

        const bool is_uhd =
            active_quality_label_.find("2160") != std::string::npos
            || active_quality_label_.find("4K") != std::string::npos
            || active_quality_label_.find("1440") != std::string::npos;
        const size_t target_initial = is_uhd ? kInitialUhdStreamBufferBytes : kInitialStreamBufferBytes;
        const size_t initial_bytes = active_hls_bitrate_ > 0
            ? std::clamp<size_t>(
                  static_cast<size_t>(active_hls_bitrate_) / 8,
                  kMinInitialStreamBufferBytes,
                  target_initial)
            : target_initial;
        std::unique_lock<std::mutex> lock(stream_mutex_);
        while (streamed_bytes_ < initial_bytes && !stream_download_done_ && !prepare_cancelled_) {
            stream_cv_.wait_for(lock, std::chrono::milliseconds(50));
        }

        if (streamed_bytes_ == 0 && stream_download_done_ && !stream_download_success_) {
            error = stream_download_error_.empty() ? "video stream download failed" : stream_download_error_;
            return false;
        }

        use_stream_bridge_ = true;
        set_loading_status(
            newpipe::tr("player/loading/opening_media_stream"),
            streamed_bytes_ >= kInitialStreamBufferBytes
                ? newpipe::tr("player/loading/initial_buffer_ready")
                : newpipe::tr("player/loading/download_complete"));
        return true;
    }

    void start_audio_prefetch_if_needed() {
        const std::string source_url = active_external_audio_url_;
        const std::string source_referer = active_referer_;
        const std::string source_headers = active_http_header_fields_;
        const std::string source_ua = active_user_agent_;
        const bool source_use_ump = active_use_ump_;
        if (source_url.empty() || is_manifest_url(source_url)) {
            return;
        }

#ifdef __SWITCH__
        audio_cache_path_ = "sdmc:/switch/kaitube_native_audio.cache";
#else
        audio_cache_path_ = "/tmp/switch_newpipe_audio.cache";
#endif

        std::remove(audio_cache_path_.c_str());
        {
            std::lock_guard<std::mutex> lock(audio_mutex_);
            audio_cache_fd_ = ::open(audio_cache_path_.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0666);
            if (audio_cache_fd_ >= 0) {
                audio_read_fd_ = ::open(audio_cache_path_.c_str(), O_RDONLY);
            }
        }
        if (audio_cache_fd_ < 0) {
            audio_download_done_.store(true);
            audio_download_success_.store(false);
            audio_download_error_ = "audio cache file open failed";
            return;
        }

        audio_total_bytes_ = find_query_u64(source_url, "clen").value_or(0);
        logf("player: start audio prefetch kind=split-audio url=%s", source_url.c_str());
        audio_download_thread_ = std::thread([this, source_url, source_referer, source_headers, source_ua, source_use_ump]() {
            ThreadHttpCleanupGuard http_cleanup;
            std::string thread_audio_err;
            CURL* curl = curl_easy_init();
            if (!curl) {
                {
                    std::lock_guard<std::mutex> lock(audio_mutex_);
                    audio_download_error_ = "audio curl init failed";
                }
                audio_download_success_.store(false);
                audio_download_done_.store(true);
                audio_cv_.notify_all();
                return;
            }

            struct curl_slist* header_list = nullptr;
            const auto extra_headers = split_header_fields(source_headers);
            for (const auto& header : extra_headers) {
                header_list = curl_slist_append(header_list, header.c_str());
            }

            const bool is_googlevideo_audio = contains_case_insensitive(source_url, "googlevideo.com/videoplayback");
            const char* audio_ua = is_googlevideo_audio
                ? (source_use_ump
                    ? kUmpDownloadUserAgent
                    : (!source_ua.empty() ? source_ua.c_str() : kDownloadUserAgent))
                : (!source_ua.empty() ? source_ua.c_str() : kUserAgent);

            curl_easy_setopt(curl, CURLOPT_URL, source_url.c_str());
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
            curl_easy_setopt(curl, CURLOPT_USERAGENT, audio_ua);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
            curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/certs/cacert.pem");
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, is_googlevideo_audio ? 30L : 0L);
            curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
            curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 65536L);
            curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(curl, CURLOPT_MAXCONNECTS, 2L);
            curl_easy_setopt(curl, CURLOPT_MAXAGE_CONN, 30L);
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &SwitchPlayer::on_audio_stream_write);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, this);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &SwitchPlayer::on_audio_curl_progress);
            curl_easy_setopt(curl, CURLOPT_XFERINFODATA, this);
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            if (!source_referer.empty()) {
                curl_easy_setopt(curl, CURLOPT_REFERER, source_referer.c_str());
            }

            long status_code = 0;
            CURLcode result = CURLE_OK;
            if (is_googlevideo_audio && source_use_ump) {
                const auto total_size = find_query_u64(source_url, "clen");
                if (!total_size.has_value() || *total_size == 0) {
                    result = CURLE_HTTP_RETURNED_ERROR;
                    thread_audio_err = "audio UMP download missing clen";
                } else {
                    constexpr uint64_t kChunkBytes = 1024 * 1024;
                    constexpr int kMaxRetries = 5;
                    int rn = 0;
                    while (!audio_download_abort_.load()) {
                        const size_t chunk_start = audio_downloaded_bytes_.load();
                        if (chunk_start >= *total_size) {
                            status_code = 200;
                            break;
                        }
                        const uint64_t chunk_end = std::min<uint64_t>(
                            *total_size - 1,
                            static_cast<uint64_t>(chunk_start) + kChunkBytes - 1);
                        bool chunk_ok = false;
                        for (int retry = 0; retry < kMaxRetries && !audio_download_abort_.load(); ++retry) {
                            if (retry > 0) {
                                interruptible_sleep_ms(750 * retry, audio_download_abort_);
                                if (audio_download_abort_.load()) {
                                    break;
                                }
                            }
                            std::vector<uint8_t> media_data;
                            curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, retry > 0 ? 1L : 0L);
                            if (perform_ump_request(
                                    curl,
                                    source_url,
                                    chunk_start,
                                    chunk_end,
                                    rn,
                                    media_data,
                                    status_code)
                                && on_audio_stream_write(media_data.data(), 1, media_data.size(), this)
                                    == media_data.size()) {
                                chunk_ok = true;
                                result = CURLE_OK;
                                break;
                            }
                            result = CURLE_HTTP_RETURNED_ERROR;
                        }
                        if (!chunk_ok) {
                            thread_audio_err = "audio UMP ranged chunk failed";
                            break;
                        }
                        ++rn;
                    }
                }
            } else if (is_googlevideo_audio) {
                // Reuse the single keep-alive CURL handle across audio chunks just like video.
                const auto total_size = find_query_u64(source_url, "clen");
                if (!total_size.has_value() || *total_size == 0) {
                    result = CURLE_HTTP_RETURNED_ERROR;
                    thread_audio_err = "audio ranged download missing clen";
                } else {
                    constexpr uint64_t kChunkBytes = 512 * 1024;
                    constexpr int kMaxRetries = 5;
                    int rn = 0;
                    while (!audio_download_abort_.load()) {
                        const size_t chunk_start = audio_downloaded_bytes_.load();
                        if (chunk_start >= *total_size) {
                            status_code = 206;
                            break;
                        }

                        const uint64_t chunk_end = std::min<uint64_t>(
                            *total_size - 1, static_cast<uint64_t>(chunk_start) + kChunkBytes - 1);
                        const std::string range = std::to_string(chunk_start) + "-" + std::to_string(chunk_end);
                        const std::string chunk_url = build_ranged_url(source_url, range, rn);

                        bool chunk_ok = false;
                        for (int retry = 0; retry < kMaxRetries && !audio_download_abort_.load(); ++retry) {
                            if (retry > 0) {
                                interruptible_sleep_ms(1000 * retry, audio_download_abort_);
                                if (audio_download_abort_.load()) {
                                    break;
                                }
                            }

                            curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, retry > 0 ? 1L : 0L);
                            curl_easy_setopt(curl, CURLOPT_URL, chunk_url.c_str());
                            result = curl_easy_perform(curl);
                            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_code);

                            if (result == CURLE_OK && (status_code == 206 || status_code == 200)) {
                                chunk_ok = true;
                                break;
                            }
                            if (audio_download_abort_.load()) {
                                break;
                            }
                            logf("player: audio ranged chunk failed range=%s curl=%d status=%ld attempt=%d",
                                 range.c_str(),
                                 static_cast<int>(result),
                                 status_code,
                                 retry + 1);
                        }

                        if (!chunk_ok) {
                            thread_audio_err = "audio ranged chunk failed";
                            break;
                        }
                        if (audio_downloaded_bytes_.load() <= chunk_start) {
                            result = CURLE_WRITE_ERROR;
                            thread_audio_err = "audio ranged chunk empty";
                            break;
                        }
                        ++rn;
                    }
                }
            } else {
                result = curl_easy_perform(curl);
                curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_code);
            }

            curl_slist_free_all(header_list);
            curl_easy_cleanup(curl);

            const bool ok = !audio_download_abort_.load()
                && result == CURLE_OK
                && ((status_code >= 200 && status_code < 300) || status_code == 206);
            std::string final_audio_err;
            if (!ok) {
                final_audio_err = !thread_audio_err.empty()
                    ? thread_audio_err
                    : (audio_download_abort_.load() ? "audio download aborted" : "audio stream download failed");
            }
            {
                std::lock_guard<std::mutex> lock(audio_mutex_);
                audio_download_error_ = final_audio_err;
            }
            audio_download_success_.store(ok);
            audio_download_done_.store(true);
            audio_cv_.notify_all();
            if (ok) {
                logf("player: audio prefetch complete bytes=%zu", audio_downloaded_bytes_.load());
            } else {
                logf("player: audio prefetch failed error=%s curl=%d status=%ld",
                     final_audio_err.c_str(),
                     static_cast<int>(result),
                     status_code);
            }
        });
    }

    void stop_audio_prefetch() {
        audio_download_abort_.store(true);
        audio_cv_.notify_all();
        if (audio_download_thread_.joinable()) {
            audio_download_thread_.join();
        }
        {
            std::lock_guard<std::mutex> lock(audio_mutex_);
            if (audio_read_fd_ >= 0) {
                ::close(audio_read_fd_);
                audio_read_fd_ = -1;
            }
            if (audio_cache_fd_ >= 0) {
                ::close(audio_cache_fd_);
                audio_cache_fd_ = -1;
            }
        }
        audio_download_abort_.store(false);
        audio_download_done_.store(false);
        audio_download_success_.store(false);
        audio_downloaded_bytes_.store(0);
        audio_total_bytes_ = 0;
        audio_download_error_.clear();
        if (!audio_cache_path_.empty()) {
            std::remove(audio_cache_path_.c_str());
            audio_cache_path_.clear();
        }
    }

    bool video_stream_failed_midstream() const {
        if (!use_stream_bridge_ || stream_abort_.load()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(stream_mutex_);
        return stream_download_done_ && !stream_download_success_;
    }

    bool audio_stream_failed_midstream() const {
        if (active_external_audio_url_.empty() || audio_download_abort_.load()) {
            return false;
        }
        return audio_download_done_.load() && !audio_download_success_.load();
    }

    std::optional<double> buffered_ratio() const {
        if (!use_stream_bridge_) {
            return std::nullopt;
        }

        // Lock-free 60Hz HUD polling so rendering never stalls SD I/O.
        const size_t downloaded = streamed_bytes_atomic_.load();
        const bool done = stream_download_done_atomic_.load();
        const bool success = stream_download_success_atomic_.load();

        double ratio = 1.0;
        if (!(done && success)) {
            if (stream_total_bytes_ == 0) {
                return std::nullopt;
            }
            ratio = static_cast<double>(downloaded) / static_cast<double>(stream_total_bytes_);
        }

        if (!active_external_audio_url_.empty()) {
            if (audio_download_done_.load() && audio_download_success_.load()) {
                // fully cached, video ratio decides
            } else if (audio_total_bytes_ == 0) {
                return std::nullopt;
            } else {
                ratio = std::min(
                    ratio,
                    static_cast<double>(audio_downloaded_bytes_.load())
                        / static_cast<double>(audio_total_bytes_));
            }
        }

        return clamp_double(ratio, 0.0, 1.0);
    }

    void start_prepare(bool fallback_mode) {
        if (prepare_thread_.joinable()) {
            prepare_thread_.join();
        }
        prepare_error_.clear();
        prepare_done_.store(false);
        prepare_success_.store(false);
        prepare_cancelled_ = false;

        prepare_thread_ = std::thread([this, fallback_mode]() {
            ThreadHttpCleanupGuard http_cleanup;
            HttpCancelScope cancel_scope(&prepare_cancelled_);
            std::string error;
            bool ok = false;
            try {
                ok = fallback_mode ? activate_fallback_stream(error) : prepare_stream(error);
            } catch (const std::exception& ex) {
                error = std::string("prepare exception: ") + ex.what();
            } catch (...) {
                error = "unknown prepare exception";
            }
            logf("player: prepare worker returning ok=%d fallback=%d", ok ? 1 : 0, fallback_mode ? 1 : 0);
            if (!ok) {
                prepare_error_ = std::move(error);
            }

            prepare_success_.store(ok);
            prepare_done_.store(true);
        });
    }

    bool wait_for_prepare(std::string& error) {
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
        auto* loading_renderer = SDL_CreateRenderer(
            window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!loading_renderer) {
            error = SDL_GetError();
            return false;
        }
        auto text = std::make_unique<NativeText>(loading_renderer);
        text->load("romfs:/font/ui.ttf");
        auto* thumbnail = text->thumbnail(request_.thumbnail_jpeg);
        const Uint32 started_at = SDL_GetTicks();
        PadState loading_pad;
        padConfigureInput(1, HidNpadStyleSet_NpadStandard);
        padInitializeDefault(&loading_pad);
        AppletOperationMode last_mode = appletGetOperationMode();

        while (!prepare_done_.load()) {
            const AppletOperationMode cur_mode = appletGetOperationMode();
            if (cur_mode != last_mode) {
                last_mode = cur_mode;
                SDL_SetWindowSize(
                    window_,
                    cur_mode == AppletOperationMode_Console ? 1920 : 1280,
                    cur_mode == AppletOperationMode_Console ? 1080 : 720);
            }

            padUpdate(&loading_pad);
            const u64 down = padGetButtonsDown(&loading_pad);
            if ((down & (HidNpadButton_B | HidNpadButton_Plus)) || !appletMainLoop()) {
                prepare_cancelled_ = true;
            }
            SDL_Event event;
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_QUIT) {
                    prepare_cancelled_ = true;
                }
            }
            if (prepare_cancelled_) {
                stream_abort_ = true;
                audio_download_abort_ = true;
                stream_cv_.notify_all();
                audio_cv_.notify_all();
                set_loading_status(newpipe::ui("Annullamento..."), newpipe::ui("B - Indietro"));
            }

            int w = 0, h = 0;
            SDL_GetRendererOutputSize(loading_renderer, &w, &h);
            const float scale = h / 720.0f;
            auto unit = [&](int n) { return static_cast<int>(n * scale); };
            SDL_SetRenderDrawColor(loading_renderer, 6, 9, 16, 255);
            SDL_RenderClear(loading_renderer);
            if (thumbnail) {
                SDL_Rect box{0, 0, w, h};
                SDL_RenderCopy(loading_renderer, thumbnail, nullptr, &box);
            }
            SDL_SetRenderDrawBlendMode(loading_renderer, SDL_BLENDMODE_BLEND);
            // Subtle dark vignette over background thumbnail.
            SDL_SetRenderDrawColor(loading_renderer, 6, 9, 16, 138);
            SDL_Rect shade{0, 0, w, h};
            SDL_RenderFillRect(loading_renderer, &shade);
            SDL_SetRenderDrawColor(loading_renderer, 4, 7, 13, 140);
            SDL_Rect top_vignette{0, 0, w, unit(96)};
            SDL_RenderFillRect(loading_renderer, &top_vignette);
            SDL_SetRenderDrawColor(loading_renderer, 4, 7, 13, 195);
            SDL_Rect bot_vignette{0, h - unit(136), w, unit(136)};
            SDL_RenderFillRect(loading_renderer, &bot_vignette);
            // Centered spinner disc + 12 rotating dots.
            const int disc = unit(72);
            SDL_Rect disc_rect{w / 2 - disc / 2, h / 2 - disc / 2, disc, disc};
            SDL_SetRenderDrawColor(loading_renderer, 12, 16, 26, 185);
            SDL_RenderFillRect(loading_renderer, &disc_rect);
            SDL_SetRenderDrawColor(loading_renderer, 58, 70, 96, 160);
            SDL_RenderDrawRect(loading_renderer, &disc_rect);
            const int step = static_cast<int>((SDL_GetTicks() / 65) % 12);
            const int dot_sz = std::max(4, unit(6));
            for (int i = 0; i < 12; ++i) {
                const double angle = (i * 2.0 * 3.14159265) / 12.0;
                const int age = (i - step + 12) % 12;
                const int r_dist = unit(22);
                SDL_Rect dot{
                    w / 2 + static_cast<int>(std::cos(angle) * r_dist) - dot_sz / 2,
                    h / 2 + static_cast<int>(std::sin(angle) * r_dist) - dot_sz / 2,
                    dot_sz,
                    dot_sz};
                if (age == 0) {
                    SDL_SetRenderDrawColor(loading_renderer, 255, 82, 107, 255);
                } else if (age <= 2) {
                    SDL_SetRenderDrawColor(loading_renderer, 255, 130, 148, 220 - age * 25);
                } else {
                    const Uint8 alpha = static_cast<Uint8>(std::max(45, 190 - age * 14));
                    SDL_SetRenderDrawColor(loading_renderer, 235, 240, 248, alpha);
                }
                SDL_RenderFillRect(loading_renderer, &dot);
            }
            const auto [status_title, status_detail] = get_loading_status();
            const std::string status_line = prepare_cancelled_
                ? newpipe::ui("Annullamento...")
                : (!status_detail.empty() && status_detail != request_.title
                    ? status_title + "  |  " + status_detail
                    : status_title);
            text->draw(request_.title, unit(32), h - unit(92), unit(24), {245, 247, 252, 255}, w - unit(64));
            if (!status_line.empty()) {
                text->draw(status_line, unit(32), h - unit(54), unit(18), {154, 168, 194, 255}, w - unit(64));
            }
            SDL_RenderPresent(loading_renderer);
            SDL_PumpEvents();
            SDL_Delay(16);
        }

        if (thumbnail) {
            SDL_DestroyTexture(thumbnail);
        }
        text.reset();
        SDL_DestroyRenderer(loading_renderer);

        if (prepare_thread_.joinable()) {
            log_line("player: joining prepare worker");
            prepare_thread_.join();
            log_line("player: prepare worker joined");
        }

        logf("timing: prepare_ms=%u cancelled=%d",
             SDL_GetTicks() - started_at,
             static_cast<int>(prepare_cancelled_.load()));
        if (prepare_cancelled_) {
            error.clear();
            return false;
        }

        if (!prepare_success_.load()) {
            error = prepare_error_.empty() ? "stream preparation failed" : prepare_error_;
            return false;
        }

        return true;
    }

    bool init_sdl(std::string& error) {
        log_line("player: SDL_Init");
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
            error = std::string("SDL_Init failed: ") + SDL_GetError();
            return false;
        }

        const AppletOperationMode mode = appletGetOperationMode();
        const int width = mode == AppletOperationMode_Console ? 1920 : 1280;
        const int height = mode == AppletOperationMode_Console ? 1080 : 720;

        window_ = SDL_CreateWindow("KaiTube Native Player", 0, 0, width, height, SDL_WINDOW_SHOWN);
        if (!window_) {
            error = std::string("SDL_CreateWindow failed: ") + SDL_GetError();
            return false;
        }
        SDL_ShowWindow(window_);
        return true;
    }

    void cleanup() {
        prepare_cancelled_ = true;
        sponsor_abort_ = true;
        stream_abort_ = true;
        audio_download_abort_ = true;
        stream_cv_.notify_all();
        audio_cv_.notify_all();
        if (prepare_thread_.joinable()) {
            prepare_thread_.join();
        }
        if (sponsor_thread_.joinable()) {
            sponsor_thread_.join();
        }
        stop_stream_bridge();
        stop_audio_prefetch();

        if (window_) {
            SDL_DestroyWindow(window_);
            window_ = nullptr;
        }

        if (!active_local_media_path_.empty()) {
            std::remove(active_local_media_path_.c_str());
            active_local_media_path_.clear();
        }

        SDL_Quit();
        appletSetMediaPlaybackState(false);
    }

    PlaybackRequest request_;
    SDL_Window* window_ = nullptr;
    std::optional<PlaybackQualityMode> quality_override_;
    std::optional<std::string> audio_track_override_;
    std::vector<CaptionTrack> active_captions_;
    std::vector<int> active_available_heights_;
    std::vector<ChapterMarker> active_chapters_;
    std::vector<AudioTrackOption> active_audio_tracks_;
    std::string active_selected_audio_track_id_;
    std::optional<StoryboardSpec> active_storyboard_;
    std::vector<SponsorSegment> active_sponsor_segments_;
    mutable std::mutex sponsor_mutex_;
    std::thread sponsor_thread_;
    std::atomic_bool sponsor_abort_{false};
    std::atomic_bool sponsor_fetch_done_{false};
    bool sponsor_segments_loaded_ = false;
    std::thread prepare_thread_;
    std::atomic<bool> prepare_done_{false};
    std::atomic_bool prepare_cancelled_{false};
    std::atomic<bool> prepare_success_{false};
    std::string prepare_error_;
    std::string active_url_;
    std::string active_referer_;
    std::string active_http_header_fields_;
    std::string active_quality_label_;
    std::string active_user_agent_;
    std::string active_audio_language_;
    int active_hls_bitrate_ = 0;
    std::string active_external_audio_url_;
    std::thread audio_download_thread_;
    std::atomic<bool> audio_download_done_{false};
    std::atomic<bool> audio_download_success_{false};
    std::atomic<bool> audio_download_abort_{false};
    std::atomic<size_t> audio_downloaded_bytes_{0};
    std::string audio_download_error_;
    std::string fallback_url_;
    std::string fallback_referer_;
    std::string fallback_http_header_fields_;
    std::string fallback_quality_label_;
    std::string fallback_user_agent_;
    std::string fallback_external_audio_url_;
    bool active_use_ump_ = false;
    bool active_is_live_ = false;
    bool fallback_attempted_ = false;
    bool use_stream_bridge_ = false;
    std::thread stream_download_thread_;
    std::string stream_cache_path_;
    std::string audio_cache_path_;
    std::string active_local_media_path_;
    int stream_cache_fd_ = -1;
    int stream_read_fd_ = -1;
    int audio_cache_fd_ = -1;
    int audio_read_fd_ = -1;
    mutable std::mutex stream_mutex_;
    mutable std::mutex audio_mutex_;
    std::condition_variable stream_cv_;
    std::condition_variable audio_cv_;
    size_t streamed_bytes_ = 0;
    std::atomic<size_t> streamed_bytes_atomic_{0};
    std::atomic<bool> stream_download_done_atomic_{false};
    std::atomic<bool> stream_download_success_atomic_{false};
    uint64_t stream_total_bytes_ = 0;
    uint64_t audio_total_bytes_ = 0;
    bool stream_download_done_ = false;
    bool stream_download_success_ = false;
    std::string stream_download_error_;
    std::atomic<bool> stream_abort_{false};
    mutable std::mutex status_mutex_;
    std::string loading_title_;
    std::string loading_detail_;
    std::chrono::steady_clock::time_point last_progress_update_{};
};

}  // namespace

bool run_switch_player(
    const PlaybackRequest& request,
    std::string& error,
    bool* ended_naturally) {
    SwitchPlayer player(request);
    return player.run(error, ended_naturally);
}

}  // namespace newpipe
