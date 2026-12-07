#include "newpipe/native_player.hpp"
#include "newpipe/settings_store.hpp"

#include <SDL2/SDL.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono;

static void check_volume_down_and_notice_expiry(const char* file) {
    assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
    auto* w = SDL_CreateWindow("vol", 0, 0, 640, 360, 0);
    assert(w);

    newpipe::NativePlaybackState state;
    newpipe::NativeMediaInput input;
    input.url = file;
    input.state = &state;
    input.quality = "720p";

    std::atomic_bool finished{false};
    std::thread events([&] {
        std::this_thread::sleep_for(milliseconds(250));
        // Press Down twice (Volume Down must NOT open Options menu!).
        for (int i = 0; i < 2; ++i) {
            SDL_Event e{};
            e.type = SDL_KEYDOWN;
            e.key.keysym.sym = SDLK_DOWN;
            SDL_PushEvent(&e);
            std::this_thread::sleep_for(milliseconds(120));
        }
        // If Options menu had wrongly opened, Right + Space would change quality/speed and trigger restart_at.
        // Instead, Volume Down stays in playback; Space pauses cleanly without restart.
        SDL_Event space{};
        space.type = SDL_KEYDOWN;
        space.key.keysym.sym = SDLK_SPACE;
        SDL_PushEvent(&space);
        std::this_thread::sleep_for(milliseconds(150));
        // Resume via Space (hides controls), then wait past 3s notice expiry or exit via Escape.
        SDL_PushEvent(&space);
        std::this_thread::sleep_for(milliseconds(150));
        SDL_Event esc{};
        esc.type = SDL_KEYDOWN;
        esc.key.keysym.sym = SDLK_ESCAPE;
        SDL_PushEvent(&esc);
        for (int i = 0; i < 15 && !finished; ++i) {
            std::this_thread::sleep_for(milliseconds(100));
        }
        if (!finished) {
            SDL_Event q{};
            q.type = SDL_QUIT;
            SDL_PushEvent(&q);
        }
    });

    std::string error;
    bool ok = newpipe::run_native_media(w, input, error);
    finished = true;
    events.join();
    assert(ok && error.empty());
    assert(state.restart_at < 0 && state.requested_height < 0);
    assert(state.seek_count == 0);
    assert(state.user_quit && !state.ended_naturally);
    SDL_DestroyWindow(w);
    SDL_Quit();
}

static void check_touch_controls(const char* file) {
    assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
    auto* w = SDL_CreateWindow("touch", 0, 0, 640, 360, 0);
    assert(w);

    newpipe::NativePlaybackState state;
    newpipe::NativeMediaInput input;
    input.url = file;
    input.state = &state;
    input.quality = "720p";

    std::atomic_bool finished{false};
    std::thread events([&] {
        auto tap = [](float nx, float ny) {
            SDL_Event click{};
            click.type = SDL_MOUSEBUTTONDOWN;
            click.button.button = SDL_BUTTON_LEFT;
            click.button.x = static_cast<int>(640 * nx);
            click.button.y = static_cast<int>(360 * ny);
            SDL_PushEvent(&click);
            std::this_thread::sleep_for(milliseconds(120));
        };
        std::this_thread::sleep_for(milliseconds(250));
        // Touch Quality pill on bottom bar (px=[896..1026], y=0.82..0.94) -> opens 4-row drawer row 0 (720p = idx 2).
        tap(960.0f / 1280.0f, 0.88f);
        // Ascending quality order {Auto(0), 360(1), 720(2), 1080(3), 1440(4), 2160(5)}:
        // Tap RIGHT arrow on row 0 (px=978/1280, py=221/720) 3 times: 720p(2) -> 1080p(3) -> 1440p(4) -> 2160p(5).
        tap(978.0f / 1280.0f, 221.0f / 720.0f);
        tap(978.0f / 1280.0f, 221.0f / 720.0f);
        tap(978.0f / 1280.0f, 221.0f / 720.0f);
        // Tap Applica button (px=[694..850], py=[444..490]).
        tap(772.0f / 1280.0f, 467.0f / 720.0f);
        for (int i = 0; i < 20 && !finished; ++i) {
            std::this_thread::sleep_for(milliseconds(100));
        }
        if (!finished) {
            SDL_Event q{};
            q.type = SDL_QUIT;
            SDL_PushEvent(&q);
        }
    });

    std::string error;
    bool ok = newpipe::run_native_media(w, input, error);
    finished = true;
    events.join();
    assert(ok && error.empty());
    // Touch opened vertical settings drawer, stepped to 2160p, and tapped Applica!
    assert(state.requested_height == 2160 && state.restart_at >= 0);
    SDL_DestroyWindow(w);
    SDL_Quit();
}

static void check_vertical_settings_drawer_keyboard(const char* file) {
    // Part A: 4-row drawer (no Decoder row): Live speed applies with zero restart;
    // B cancels staged quality change while keeping live 1.25x speed.
    {
        assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
        auto* w = SDL_CreateWindow("drawer-cancel", 0, 0, 640, 360, 0);
        assert(w);

        newpipe::NativePlaybackState state;
        newpipe::NativeMediaInput input;
        input.url = file;
        input.state = &state;
        input.quality = "720p";

        std::atomic_bool finished{false};
        std::thread events([&] {
            auto press = [](SDL_Keycode k) {
                SDL_Event e{};
                e.type = SDL_KEYDOWN;
                e.key.keysym.sym = k;
                SDL_PushEvent(&e);
                std::this_thread::sleep_for(milliseconds(100));
            };
            std::this_thread::sleep_for(milliseconds(250));
            // X opens 4-row drawer on row 0 (Quality=720p, idx 2).
            press(SDLK_x);
            // LEFT decreases quality to 360p (idx 1, pending restart).
            press(SDLK_LEFT);
            // DOWN moves to row 1 (Speed), RIGHT sets 1.25x LIVE (no restart!).
            press(SDLK_DOWN);
            press(SDLK_RIGHT);
            // DOWN x2 moves to row 3 (SponsorBlock — last row in 4-row drawer), RIGHT toggles live.
            press(SDLK_DOWN);
            press(SDLK_DOWN);
            press(SDLK_RIGHT);
            // ESCAPE (B) closes drawer and discards staged Quality change, keeping live 1.25x.
            press(SDLK_ESCAPE);
            SDL_Event q{};
            q.type = SDL_QUIT;
            SDL_PushEvent(&q);
        });

        std::string error;
        bool ok = newpipe::run_native_media(w, input, error);
        finished = true;
        events.join();
        assert(ok && error.empty());
        assert(state.speed > 1.24 && state.speed < 1.26);
        assert(state.restart_at < 0 && state.requested_height < 0);
        assert(!state.software_only);
        SDL_DestroyWindow(w);
        SDL_Quit();
    }

    // Part B: Ascending quality order — LEFT from 360p (idx 1) steps down to Auto (idx 0 -> height 0),
    // A (Space) applies & restarts.
    {
        assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
        auto* w = SDL_CreateWindow("drawer-auto", 0, 0, 640, 360, 0);
        assert(w);

        newpipe::NativePlaybackState state;
        newpipe::NativeMediaInput input;
        input.url = file;
        input.state = &state;
        input.quality = "360p";

        std::atomic_bool finished{false};
        std::thread events([&] {
            auto press = [](SDL_Keycode k) {
                SDL_Event e{};
                e.type = SDL_KEYDOWN;
                e.key.keysym.sym = k;
                SDL_PushEvent(&e);
                std::this_thread::sleep_for(milliseconds(100));
            };
            std::this_thread::sleep_for(milliseconds(250));
            press(SDLK_x);      // Open drawer row 0 (360p = idx 1)
            press(SDLK_LEFT);   // Step down to Auto (idx 0 -> height 0)
            press(SDLK_SPACE);  // Apply & close
            for (int i = 0; i < 15 && !finished; ++i) {
                std::this_thread::sleep_for(milliseconds(100));
            }
            if (!finished) {
                SDL_Event q{};
                q.type = SDL_QUIT;
                SDL_PushEvent(&q);
            }
        });

        std::string error;
        bool ok = newpipe::run_native_media(w, input, error);
        finished = true;
        events.join();
        assert(ok && error.empty());
        assert(state.requested_height == 0 && state.restart_at >= 0);
        SDL_DestroyWindow(w);
        SDL_Quit();
    }

    // Part C: Ascending quality order — RIGHT from 360p (idx 1) x2 increases to 1080p (idx 3),
    // and 4-row wrap DOWN x4 returns to row 0!
    {
        assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
        auto* w = SDL_CreateWindow("drawer-asc", 0, 0, 640, 360, 0);
        assert(w);

        newpipe::NativePlaybackState state;
        newpipe::NativeMediaInput input;
        input.url = file;
        input.state = &state;
        input.quality = "360p";

        std::atomic_bool finished{false};
        std::thread events([&] {
            auto press = [](SDL_Keycode k) {
                SDL_Event e{};
                e.type = SDL_KEYDOWN;
                e.key.keysym.sym = k;
                SDL_PushEvent(&e);
                std::this_thread::sleep_for(milliseconds(100));
            };
            std::this_thread::sleep_for(milliseconds(250));
            press(SDLK_x);      // Row 0 (360p = idx 1)
            // Wrap across all 4 rows (0 -> 1 -> 2 -> 3 -> 0) verifying Decoder row is gone!
            press(SDLK_DOWN);
            press(SDLK_DOWN);
            press(SDLK_DOWN);
            press(SDLK_DOWN);
            // Back on row 0: RIGHT x2 increases 360p(1) -> 720p(2) -> 1080p(3)!
            press(SDLK_RIGHT);
            press(SDLK_RIGHT);
            press(SDLK_SPACE);  // Apply & close
            for (int i = 0; i < 15 && !finished; ++i) {
                std::this_thread::sleep_for(milliseconds(100));
            }
            if (!finished) {
                SDL_Event q{};
                q.type = SDL_QUIT;
                SDL_PushEvent(&q);
            }
        });

        std::string error;
        bool ok = newpipe::run_native_media(w, input, error);
        finished = true;
        events.join();
        assert(ok && error.empty());
        assert(state.requested_height == 1080 && state.restart_at >= 0);
        SDL_DestroyWindow(w);
        SDL_Quit();
    }
}

static void check_live_seek_guard(const char* live_file) {
    assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
    auto* w = SDL_CreateWindow("live", 0, 0, 640, 360, 0);
    assert(w);

    FILE* fp = std::fopen(live_file, "rb");
    assert(fp != nullptr);

    newpipe::NativePlaybackState state;
    newpipe::NativeMediaInput input;
    // Non-seekable read-only callback on MPEG-TS produces duration_ == 0 (live-like).
    input.read = [](void* cookie, char* data, uint64_t size) -> int64_t {
        return static_cast<int64_t>(std::fread(data, 1, size, static_cast<FILE*>(cookie)));
    };
    input.cookie = fp;
    input.state = &state;
    input.quality = "720p";

    std::atomic_bool finished{false};
    std::thread events([&] {
        std::this_thread::sleep_for(milliseconds(300));
        for (auto k : {SDLK_e, SDLK_q, SDLK_l, SDLK_j, SDLK_y, SDLK_RIGHT, SDLK_SPACE}) {
            if (finished) break;
            SDL_Event e{};
            e.type = SDL_KEYDOWN;
            e.key.keysym.sym = k;
            SDL_PushEvent(&e);
            std::this_thread::sleep_for(milliseconds(80));
        }
        SDL_Event q{};
        q.type = SDL_QUIT;
        SDL_PushEvent(&q);
    });

    std::string error;
    bool ok = newpipe::run_native_media(w, input, error);
    finished = true;
    events.join();
    std::fclose(fp);
    assert(ok && error.empty());
    assert(state.seek_count == 0);
    assert(state.restart_at < 0);
    SDL_DestroyWindow(w);
    SDL_Quit();
}

static void check_sponsorblock_and_natural_eof(const char* file) {
    assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
    auto* w = SDL_CreateWindow("sb", 0, 0, 640, 360, 0);
    assert(w);

    // Ensure SponsorBlock is enabled.
    newpipe::SettingsStore::instance().update_sponsorblock_enabled(true);

    newpipe::NativePlaybackState state;
    newpipe::NativeMediaInput input;
    input.url = file;
    input.state = &state;
    input.quality = "360p";
    // Skip from 0.2s -> 3.0s on the 4-second test video, then let it finish naturally.
    input.sponsor_segments.push_back({0.2, 3.0, "sponsor"});

    std::string error;
    bool ok = newpipe::run_native_media(w, input, error);
    assert(ok && error.empty());
    assert(state.seek_count >= 1);
    assert(state.last_seek >= 2.9 && state.last_seek <= 3.1);
    assert(state.ended_naturally && !state.user_quit);
    SDL_DestroyWindow(w);
    SDL_Quit();
}

static void check_dynamic_available_heights(const char* file) {
    auto run_step = [&](const std::vector<int>& avail, const char* quality_label,
                        const std::vector<SDL_Keycode>& keys, int expected_height) {
        assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
        auto* w = SDL_CreateWindow("wave8-dyn-qual", 0, 0, 640, 360, 0);
        assert(w);

        newpipe::NativePlaybackState state;
        newpipe::NativeMediaInput input;
        input.url = file;
        input.state = &state;
        input.quality = quality_label;
        input.available_heights = avail;

        std::atomic_bool finished{false};
        std::thread events([&] {
            auto press = [](SDL_Keycode k) {
                SDL_Event e{};
                e.type = SDL_KEYDOWN;
                e.key.keysym.sym = k;
                SDL_PushEvent(&e);
                std::this_thread::sleep_for(milliseconds(100));
            };
            std::this_thread::sleep_for(milliseconds(250));
            press(SDLK_x);
            for (SDL_Keycode k : keys) {
                press(k);
            }
            press(SDLK_SPACE);
            for (int i = 0; i < 15 && !finished; ++i) {
                std::this_thread::sleep_for(milliseconds(100));
            }
            if (!finished) {
                SDL_Event q{};
                q.type = SDL_QUIT;
                SDL_PushEvent(&q);
            }
        });

        std::string error;
        bool ok = newpipe::run_native_media(w, input, error);
        finished = true;
        events.join();
        assert(ok && error.empty());
        assert(state.requested_height == expected_height && state.restart_at >= 0);
        SDL_DestroyWindow(w);
        SDL_Quit();
    };

    // 1080p-max video ({Auto, 360p, 720p, 1080p}):
    // RIGHT from 1080p wraps directly to Auto (0), NEVER offering 1440p or 2160p!
    run_step({360, 720, 1080}, "1080p H.264 HLS", {SDLK_RIGHT}, 0);
    // RIGHT x2 from 1080p wraps 1080p -> Auto -> 360p!
    run_step({360, 720, 1080}, "1080p H.264 HLS", {SDLK_RIGHT, SDLK_RIGHT}, 360);
    // LEFT from 1080p steps down to 720p!
    run_step({360, 720, 1080}, "1080p H.264 HLS", {SDLK_LEFT}, 720);
    // Single-quality video ({Auto, 360p}): RIGHT wraps cleanly to Auto (0) with zero OOB!
    run_step({360}, "360p", {SDLK_RIGHT}, 0);
}

static void check_switch_touch_or_assignment() {
    // Regression check: Switch controller polling in native_player.cpp must use `|=`
    // so SDL touch events on toggle/back/options/timeline are never overwritten.
    std::ifstream f("src/switch/native_player.cpp");
    assert(f.good());
    std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    assert(src.find("toggle |= (a_released_ && (down & HidNpadButton_A));") != std::string::npos);
    assert(src.find("back |= ((down & HidNpadButton_B) != 0);") != std::string::npos);
    assert(src.find("options |= ((down & HidNpadButton_X) != 0);") != std::string::npos);
    assert(src.find("timeline |= ((down & HidNpadButton_Y) != 0);") != std::string::npos);
    assert(src.find("exit_now |= ((down & HidNpadButton_Plus) != 0);") != std::string::npos);
    assert(src.find("notice_until_") != std::string::npos);
    // Wave 8: Auto label caps displayed height at video's max available height.
    assert(src.find("effective = std::min(effective, qualities_.back());") != std::string::npos);
}

int main(int argc, char** argv) {
    assert(argc == 3);
    check_switch_touch_or_assignment();
    check_volume_down_and_notice_expiry(argv[1]);
    check_touch_controls(argv[1]);
    check_vertical_settings_drawer_keyboard(argv[1]);
    check_dynamic_available_heights(argv[1]);
    check_live_seek_guard(argv[2]);
    check_sponsorblock_and_natural_eof(argv[1]);
    std::cout << "KaiTube 1.0.1 player controls (vertical settings drawer, dynamic qualities, touch, live speed, volume down, live guard, SponsorBlock, natural EOF) passed\n";
    return 0;
}
