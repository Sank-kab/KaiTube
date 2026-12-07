// Wave 7 regression test: >1080p rebuffering recovery, bounded stall timeout,
// Switch 2 HW decoder surface/timeout invariants, and SwitchPlayer shared-FD & cache invariants.
#include "newpipe/native_player.hpp"

#include <SDL.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

std::vector<char> load_file_bytes(const char* path) {
    std::ifstream in(path, std::ios::binary);
    assert(in.good());
    return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string load_text_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    assert(in.good());
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct SimulatedStallStream {
    std::vector<char> data;
    size_t pos = 0;
    size_t stall_offset = 0;
    int stall_ms = 0;
    bool permanent_stall = false;
    bool stalled_once = false;
    std::atomic_bool saw_stall{false};
    std::shared_ptr<std::atomic_bool> cancelled;

    static int64_t read_cb(void* cookie, char* out, uint64_t bytes) {
        auto* s = static_cast<SimulatedStallStream*>(cookie);
        if (s->cancelled && s->cancelled->load()) {
            return -2;
        }
        if (s->pos >= s->data.size()) {
            return 0;
        }
        if (s->stall_offset > 0 && s->pos >= s->stall_offset && (!s->stalled_once || s->permanent_stall)) {
            s->stalled_once = true;
            s->saw_stall.store(true);
            const auto deadline = Clock::now() + std::chrono::milliseconds(s->stall_ms);
            while (Clock::now() < deadline) {
                if (s->cancelled && s->cancelled->load()) {
                    return -2;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
            if (s->permanent_stall) {
                // Match SwitchPlayer::native_stream_read's 12s cache read timeout -> -1.
                return -1;
            }
        }
        size_t avail = s->data.size() - s->pos;
        if (s->stall_offset > 0 && s->pos < s->stall_offset) {
            avail = std::min(avail, s->stall_offset - s->pos);
        }
        const size_t n = std::min<size_t>(avail, static_cast<size_t>(bytes));
        std::memcpy(out, s->data.data() + s->pos, n);
        s->pos += n;
        return static_cast<int64_t>(n);
    }

    static int64_t seek_cb(void* cookie, int64_t offset, int whence) {
        auto* s = static_cast<SimulatedStallStream*>(cookie);
        if (whence & 0x10000) {  // AVSEEK_SIZE
            return static_cast<int64_t>(s->data.size());
        }
        whence &= ~0x20000;  // ~AVSEEK_FORCE
        int64_t target = 0;
        if (whence == SEEK_SET) target = offset;
        else if (whence == SEEK_CUR) target = static_cast<int64_t>(s->pos) + offset;
        else if (whence == SEEK_END) target = static_cast<int64_t>(s->data.size()) + offset;
        else return -1;
        if (target < 0 || static_cast<size_t>(target) > s->data.size()) {
            return -1;
        }
        s->pos = static_cast<size_t>(target);
        return target;
    }
};

void verify_source_invariants() {
    const std::string np = load_text_file("src/switch/native_player.cpp");
    const std::string sp = load_text_file("src/switch/switch_player.cpp");

    // 1. Switch 2 HW decoder surface deadlock guard: image_count = 6 (retry 4),
    //    max_zero_copy_held = image_count - 2 (>= 2 free HW surfaces always), atomic held_frames tracking.
    assert(np.find("std::atomic<int> held_frames{0};") != std::string::npos);
    assert(np.find("cfg.image_count = 6;") != std::string::npos);
    assert(np.find("cfg.image_count = 4;") != std::string::npos);
    assert(np.find("std::max(1, static_cast<int>(cfg.image_count) - 2)") != std::string::npos);
    assert(np.find("owner->held_frames.fetch_add(1)") != std::string::npos);
    assert(np.find("owner->held_frames.fetch_sub(1)") != std::string::npos);

    // 2. Bounded HW submit() timeouts & 10-bit HDR SW fallback (no infinite spin).
    assert(np.find("AV_PIX_FMT_YUV420P10LE") != std::string::npos);
    assert(np.find("AV_PIX_FMT_P010LE") != std::string::npos);
    assert(np.find("waited_ms > 1500") != std::string::npos);
    assert(np.find("waited_ms > 4000") != std::string::npos);
    assert(np.find("Hardware submit timed out before first frame") != std::string::npos);
    assert(np.find("Hardware decoder stalled mid-stream") != std::string::npos);

    // 3. >1080p probe & rebuffering timeouts.
    assert(np.find("is_uhd ? (1024 * 1024)") != std::string::npos);
    assert(np.find("is_uhd ? 1500000") != std::string::npos);
    assert(np.find("is_uhd ? \"12000000\"") != std::string::npos);
    assert(np.find("Initial video buffering timed out") != std::string::npos);
    assert(np.find("Video stream stalled while buffering") != std::string::npos);

    // 4. SwitchPlayer Bug 2 fix: removed redundant 120s static resolutions cache & wired resolved user_agent.
    assert(sp.find("static std::vector<CachedResolution> resolutions;") == std::string::npos);
    assert(sp.find("active_user_agent_ = resolved->user_agent;") != std::string::npos);
    assert(sp.find("fallback_user_agent_ = resolved->fallback_user_agent;") != std::string::npos);
    assert(sp.find("kInitialUhdStreamBufferBytes") != std::string::npos);
    assert(sp.find("kSteadyChunkBytes = 2 * 1024 * 1024") != std::string::npos);

    // 5. Switch 2 shared-FD safety: when stream_read_fd_ < 0 or audio_read_fd_ < 0 (Horizon FS exclusive write lock),
    //    on_stream_write / on_audio_stream_write MUST lock stream_mutex_ / audio_mutex_ around write_at_fd().
    const size_t stream_write_pos = sp.find("static size_t on_stream_write(");
    const size_t audio_write_pos = sp.find("static size_t on_audio_stream_write(");
    const size_t audio_prog_pos = sp.find("static int on_audio_curl_progress(");
    assert(stream_write_pos != std::string::npos);
    assert(audio_write_pos != std::string::npos && audio_write_pos > stream_write_pos);
    assert(audio_prog_pos != std::string::npos && audio_prog_pos > audio_write_pos);

    const std::string stream_write_body = sp.substr(stream_write_pos, audio_write_pos - stream_write_pos);
    const std::string audio_write_body = sp.substr(audio_write_pos, audio_prog_pos - audio_write_pos);
    // Verify lock acquisition precedes write_at_fd when sharing FD (or unconditionally).
    const size_t sw_lock = stream_write_body.find("stream_mutex_");
    const size_t sw_write = stream_write_body.find("write_at_fd(");
    assert(sw_lock != std::string::npos && sw_write != std::string::npos && sw_lock < sw_write);

    const size_t aw_lock = audio_write_body.find("audio_mutex_");
    const size_t aw_write = audio_write_body.find("write_at_fd(");
    assert(aw_lock != std::string::npos && aw_write != std::string::npos && aw_lock < aw_write);

    std::cout << "  [OK] Switch 2 HW decoder, >1080p probe, cache removal, UA alignment, and shared-FD mutex invariants\n";
}

}  // namespace

int main(int argc, char** argv) {
    assert(argc >= 2);
    verify_source_invariants();

    assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
    SDL_Window* window = SDL_CreateWindow("wave7-uhd-test", 0, 0, 640, 360, SDL_WINDOW_HIDDEN);
    assert(window != nullptr);

    const std::vector<char> mp4 = load_file_bytes(argv[1]);
    assert(mp4.size() > 8192);

    // Runtime Test 1: 2160p VP9 stream experiences a 2.2s mid-stream stall -> enters rebuffering -> recovers to natural EOF.
    {
        SimulatedStallStream stream;
        stream.data = mp4;
        stream.stall_offset = mp4.size() / 2;
        stream.stall_ms = 2200;
        stream.permanent_stall = false;
        stream.cancelled = std::make_shared<std::atomic_bool>(false);

        newpipe::NativePlaybackState state;
        newpipe::NativeMediaInput source;
        source.title = "Wave 7 4K Recovery Test";
        source.quality = "2160p VP9";
        source.read = &SimulatedStallStream::read_cb;
        source.seek = &SimulatedStallStream::seek_cb;
        source.cookie = &stream;
        source.cancelled = stream.cancelled;
        source.state = &state;
        source.buffered_ratio = [&]() {
            return stream.data.empty() ? 0.0 : static_cast<double>(stream.pos) / static_cast<double>(stream.data.size());
        };

        std::string err;
        const auto t0 = Clock::now();
        const bool ok = newpipe::run_native_media(window, source, err);
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        assert(ok);
        assert(stream.saw_stall.load());
        assert(state.ended_naturally);
        assert(state.last_position > 2.5);
        std::cout << "  [OK] 2160p VP9 transient stall recovered cleanly to EOF (" << elapsed_ms
                  << " ms, pos=" << state.last_position << "s)\n";
    }

    // Runtime Test 2: 1440p AV1 stream stalls permanently mid-stream -> bounded timeout fires cleanly (NEVER hangs!).
    {
        SimulatedStallStream stream;
        stream.data = mp4;
        stream.stall_offset = mp4.size() / 2;
        stream.stall_ms = 12000;
        stream.permanent_stall = true;
        stream.cancelled = std::make_shared<std::atomic_bool>(false);

        newpipe::NativePlaybackState state;
        newpipe::NativeMediaInput source;
        source.title = "Wave 7 1440p Stall Failover Test";
        source.quality = "1440p AV1";
        source.read = &SimulatedStallStream::read_cb;
        source.seek = &SimulatedStallStream::seek_cb;
        source.cookie = &stream;
        source.cancelled = stream.cancelled;
        source.state = &state;
        source.buffered_ratio = [&]() { return 0.5; };

        std::string err;
        const auto t0 = Clock::now();
        const bool ok = newpipe::run_native_media(window, source, err);
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        assert(!ok);
        assert(stream.saw_stall.load());
        assert(!err.empty());
        assert(elapsed_ms < 20000);
        std::cout << "  [OK] 1440p AV1 permanent stall failed over cleanly in " << elapsed_ms
                  << " ms (err=\"" << err << "\")\n";
    }

    SDL_DestroyWindow(window);
    SDL_Quit();
    std::cout << "Wave 7 >1080p decoder/buffering regression test passed\n";
    return 0;
}
