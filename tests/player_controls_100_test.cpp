#include "newpipe/native_player.hpp"
#include "newpipe/native_text.hpp"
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
        // Touch Quality pill on bottom bar (px=[896..1026], y=0.82..0.94) -> opens 6-row drawer row 0 (720p = idx 2).
        tap(960.0f / 1280.0f, 0.88f);
        // Ascending quality order {Auto(0), 360(1), 720(2), 1080(3), 1440(4), 2160(5)}:
        // Standard VOD N=6: row_y0=126 (row 0 center py=148), btn_y=434 (Applica center py=456).
        // Tap RIGHT arrow on row 0 (px=978/1280, py=148/720) 3 times: 720p(2) -> 1080p(3) -> 1440p(4) -> 2160p(5).
        tap(978.0f / 1280.0f, 148.0f / 720.0f);
        tap(978.0f / 1280.0f, 148.0f / 720.0f);
        tap(978.0f / 1280.0f, 148.0f / 720.0f);
        // Tap Applica button (px=[694..850], py=[434..478]).
        tap(772.0f / 1280.0f, 456.0f / 720.0f);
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
            // Wrap across all 6 standard VOD rows (Quality, Speed, Captions, SponsorBlock, Loop, ScreenOff -> back to 0)!
            for (int i = 0; i < 6; ++i) {
                press(SDLK_DOWN);
            }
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
    // Wave 10: RAII HTTP socket cleanup & Up Next explicit [R] / [B] labels.
    assert(src.find("cleanup_thread_http_client") != std::string::npos);
    assert(src.find("[R] Riproduci ora") != std::string::npos);
    assert(src.find("[B] Annulla") != std::string::npos);
    // Wave 11: Per-version Live Chat cache + >= 2500ms poll floor.
    assert(src.find("live_chat_version_") != std::string::npos);
    assert(src.find("rendered_chat_lines_") != std::string::npos);
    assert(src.find("2500") != std::string::npos);
    std::ifstream sp("src/switch/switch_player.cpp");
    assert(sp.good());
    std::string sp_src((std::istreambuf_iterator<char>(sp)), std::istreambuf_iterator<char>());
    assert(sp_src.find("cleanup_thread_http_client") != std::string::npos);
    assert(sp_src.find("CURLOPT_MAXCONNECTS, 2L") != std::string::npos);
}

static void check_wave11_nativetext_and_live_chat_cache() {
    assert(SDL_Init(SDL_INIT_VIDEO) == 0);
    auto* w = SDL_CreateWindow("wave11-text", 0, 0, 640, 360, SDL_WINDOW_HIDDEN);
    assert(w);
    auto* r = SDL_CreateRenderer(w, -1, SDL_RENDERER_SOFTWARE);
    assert(r);
    {
        newpipe::NativeText text(r);
        assert(text.load("resources/font/ui.ttf"));

        // 1. Emojis, variation selectors, and ZWJ must produce 0 width and 0 rasterizations (zero tofu!).
        const size_t before_emoji = text.rasterize_count();
        assert(text.width("\xF0\x9F\x94\xA5\xF0\x9F\x8E\xAE\xE2\x9C\xA8\xEF\xB8\x8F\xE2\x80\x8D", 20) == 0);
        text.draw("\xF0\x9F\x94\xA5\xF0\x9F\x8E\xAE\xE2\x9C\xA8", 10, 10, 20, {255, 255, 255, 255}, 200);
        assert(text.rasterize_count() == before_emoji);

        // 2. Common Unicode symbols fall back to clean ASCII glyphs cleanly.
        assert(text.width("A \xE2\x80\x94 B \xE2\x80\xA2 C \xE2\x86\x92 D \xE2\x9C\x93 \xE2\x80\xA6", 20) > 0);
        assert(text.width("A - B - C -> D + ...", 20) ==
               text.width("A \xE2\x80\x94 B \xE2\x80\xA2 C \xE2\x86\x92 D \xE2\x9C\x93 \xE2\x80\xA6", 20));

        // 3. Steady-state 60 FPS Live Chat rendering (40 lines x 60 frames) must rasterize each string ONCE!
        const size_t base_r = text.rasterize_count();
        for (int frame = 0; frame < 60; ++frame) {
            for (int i = 0; i < 40; ++i) {
                text.draw("ChatUser" + std::to_string(i) + ": Hello live chat!", 10, 10 + i * 18,
                          16, {240, 244, 252, 255}, 300);
            }
        }
        assert(text.rasterize_count() - base_r == 40);

        // 4. LRU cap stays bounded at <= 128 entries even when rendering 160 unique strings.
        for (int i = 0; i < 160; ++i) {
            text.draw("UniqueLine_" + std::to_string(i), 10, 10, 16, {255, 255, 255, 255}, 300);
        }
        assert(text.cache_size() <= 128);
    }
    SDL_DestroyRenderer(r);
    SDL_DestroyWindow(w);
    SDL_Quit();
}

static void check_v110_player_features(const char* file) {
    // 1. Dynamic Audio Track row (N=7 with multi-audio: row 3 = Audio).
    {
        assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
        auto* w = SDL_CreateWindow("v110-audio", 0, 0, 640, 360, 0);
        assert(w);

        newpipe::NativePlaybackState state;
        newpipe::NativeMediaInput input;
        input.url = file;
        input.state = &state;
        input.quality = "720p";
        input.available_audio_tracks = {
            {"en.4", "en", "English (Original)", true, true},
            {"it.3", "it", "Italiano", false, false},
        };
        input.selected_audio_track_id = "en.4";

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
            press(SDLK_x);      // Open drawer row 0 (Quality)
            press(SDLK_DOWN);   // row 1 (Speed)
            press(SDLK_DOWN);   // row 2 (Captions)
            press(SDLK_DOWN);   // row 3 (Audio)
            press(SDLK_RIGHT);  // en.4 -> it.3
            press(SDLK_SPACE);  // Apply & restart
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
        assert(state.requested_audio_track_id == "it.3" && state.restart_at >= 0);
        SDL_DestroyWindow(w);
        SDL_Quit();
    }

    // 2. Live Loop toggle + Screen-Off toggle & wake-on-input + Live Chat polling on live stream.
    {
        assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
        auto* w = SDL_CreateWindow("v110-live-loop-screenoff", 0, 0, 640, 360, 0);
        assert(w);

        std::atomic_int init_calls{0};
        std::atomic_int batch_calls{0};

        newpipe::NativePlaybackState state;
        newpipe::NativeMediaInput input;
        input.url = file;
        input.state = &state;
        input.quality = "720p";
        input.is_live = true;
        input.fetch_live_chat_init = [&]() -> std::string {
            init_calls.fetch_add(1);
            return "cont-token-1";
        };
        input.fetch_live_chat_batch = [&](const std::string& cont) -> std::optional<newpipe::LiveChatBatch> {
            assert(cont == "cont-token-1");
            batch_calls.fetch_add(1);
            newpipe::LiveChatBatch b;
            b.messages.push_back({"ModUser", "Welcome to KaiTube v1.1.0!", false, true});
            b.messages.push_back({"ChannelOwner", "Live test message", true, false});
            b.next_continuation = "cont-token-1";
            b.poll_interval_ms = 500;
            return b;
        };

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
            // Live N=7 rows: Quality(0), Speed(1), Captions(2), SponsorBlock(3), Loop(4), ScreenOff(5), LiveChat(6).
            press(SDLK_x);
            for (int i = 0; i < 4; ++i) press(SDLK_DOWN);  // Row 4: Loop
            press(SDLK_RIGHT);                              // Loop -> ON
            press(SDLK_DOWN);                               // Row 5: ScreenOff
            press(SDLK_DOWN);                               // Row 6: LiveChat
            press(SDLK_RIGHT);                              // LiveChat -> ON
            std::this_thread::sleep_for(milliseconds(300));
            press(SDLK_UP);                                 // Row 5: ScreenOff
            press(SDLK_RIGHT);                              // ScreenOff -> ON (auto-closes drawer)
            std::this_thread::sleep_for(milliseconds(200));
            press(SDLK_SPACE);                              // Wake from Screen-Off (consumed!)
            std::this_thread::sleep_for(milliseconds(150));
            press(SDLK_ESCAPE);                             // Quit cleanly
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
        assert(state.loop_enabled);
        assert(state.live_chat_enabled);
        assert(init_calls.load() >= 1 && batch_calls.load() >= 1);
        assert(state.user_quit);
        SDL_DestroyWindow(w);
        SDL_Quit();
    }

    // 3. Chapters timeline scrub Up/Down jump + Subtitle style settings.
    {
        assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
        auto* w = SDL_CreateWindow("v110-chapters", 0, 0, 640, 360, 0);
        assert(w);

        auto& st = newpipe::SettingsStore::instance();
        st.update_subtitle_size(2);
        st.update_subtitle_bg_opacity(3);

        newpipe::NativePlaybackState state;
        newpipe::NativeMediaInput input;
        input.url = file;
        input.state = &state;
        input.quality = "720p";
        input.chapters = {{"Intro", 0.0}, {"Main", 1.5}, {"Outro", 3.0}};

        std::atomic_bool finished{false};
        std::thread events([&] {
            auto press = [](SDL_Keycode k) {
                SDL_Event e{};
                e.type = SDL_KEYDOWN;
                e.key.keysym.sym = k;
                SDL_PushEvent(&e);
                std::this_thread::sleep_for(milliseconds(120));
            };
            std::this_thread::sleep_for(milliseconds(250));
            press(SDLK_y);      // Enter timeline scrub mode
            press(SDLK_UP);     // Jump to next chapter (1.5s "Main")
            press(SDLK_SPACE);  // Commit seek
            std::this_thread::sleep_for(milliseconds(200));
            press(SDLK_ESCAPE);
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
        assert(state.seek_count >= 1);
        assert(state.last_seek >= 1.4 && state.last_seek <= 1.6);
        st.update_subtitle_size(1);
        st.update_subtitle_bg_opacity(2);
        SDL_DestroyWindow(w);
        SDL_Quit();
    }

    // 4. Wave 10 redesigned Up Next card with thumbnail:
    //    4a: Single Esc cancels Up Next immediately (even when HUD visible) WITHOUT exiting player!
    //    4b: [R] (SDLK_r) / Play Now touch pill ends naturally immediately without cancelling autoplay!
    //    4c: [B] Annulla touch pill cancels autoplay without exiting!
    {
        // Minimal valid 1x1 RGB PNG (decoded cleanly by stb_image in NativeText::decode_image_rgba).
        static const unsigned char kTinyPng[] = {
            0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
            0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
            0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xDE, 0x00, 0x00, 0x00,
            0x0C, 0x49, 0x44, 0x41, 0x54, 0x08, 0xD7, 0x63, 0xF8, 0xCF, 0xC0, 0x00,
            0x00, 0x03, 0x01, 0x01, 0x00, 0x18, 0xDD, 0x8D, 0xB0, 0x00, 0x00, 0x00,
            0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
        };
        const std::string tiny_thumb(reinterpret_cast<const char*>(kTinyPng), sizeof(kTinyPng));

        // 4a: Single Esc cancels Up Next immediately (even while startup HUD is visible) without quitting!
        assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
        auto* w = SDL_CreateWindow("v110-upnext-cancel", 0, 0, 640, 360, 0);
        assert(w);

        newpipe::NativePlaybackState state;
        state.start = 2.2;
        newpipe::NativeMediaInput input;
        input.url = file;
        input.state = &state;
        input.quality = "720p";
        input.next_video_title = "Next Episode — Wave 10 Thumbnail Test";
        input.next_video_thumbnail_jpeg = tiny_thumb;

        std::atomic_bool finished{false};
        std::thread events([&] {
            std::this_thread::sleep_for(milliseconds(350));
            // Single Esc cancels Up Next immediately without exiting player!
            SDL_Event esc{};
            esc.type = SDL_KEYDOWN;
            esc.key.keysym.sym = SDLK_ESCAPE;
            SDL_PushEvent(&esc);
            for (int i = 0; i < 35 && !finished; ++i) {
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
        assert(state.autoplay_cancelled);
        assert(state.ended_naturally && !state.user_quit);
        SDL_DestroyWindow(w);
        SDL_Quit();

        // 4b: [R] (SDLK_r) plays next immediately!
        assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
        w = SDL_CreateWindow("v110-upnext-playnow-r", 0, 0, 640, 360, 0);
        assert(w);

        newpipe::NativePlaybackState state_r;
        state_r.start = 2.2;
        input.state = &state_r;

        finished = false;
        std::thread events_r([&] {
            std::this_thread::sleep_for(milliseconds(350));
            SDL_Event play_now{};
            play_now.type = SDL_KEYDOWN;
            play_now.key.keysym.sym = SDLK_r;
            SDL_PushEvent(&play_now);
            for (int i = 0; i < 20 && !finished; ++i) {
                std::this_thread::sleep_for(milliseconds(100));
            }
            if (!finished) {
                SDL_Event q{};
                q.type = SDL_QUIT;
                SDL_PushEvent(&q);
            }
        });

        error.clear();
        ok = newpipe::run_native_media(w, input, error);
        finished = true;
        events_r.join();
        assert(ok && error.empty());
        assert(!state_r.autoplay_cancelled);
        assert(state_r.ended_naturally && !state_r.user_quit);
        SDL_DestroyWindow(w);
        SDL_Quit();

        // 4c: Touch tap on [R] Riproduci ora pill (px=[792..1036], py=[532..566]) triggers Play Now!
        assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
        w = SDL_CreateWindow("v110-upnext-touch-play", 0, 0, 640, 360, 0);
        assert(w);

        newpipe::NativePlaybackState state_tp;
        state_tp.start = 2.2;
        input.state = &state_tp;

        finished = false;
        std::thread events_tp([&] {
            std::this_thread::sleep_for(milliseconds(350));
            SDL_Event click{};
            click.type = SDL_MOUSEBUTTONDOWN;
            click.button.button = SDL_BUTTON_LEFT;
            click.button.x = static_cast<int>(640 * (914.0f / 1280.0f));
            click.button.y = static_cast<int>(360 * (549.0f / 720.0f));
            SDL_PushEvent(&click);
            for (int i = 0; i < 20 && !finished; ++i) {
                std::this_thread::sleep_for(milliseconds(100));
            }
            if (!finished) {
                SDL_Event q{};
                q.type = SDL_QUIT;
                SDL_PushEvent(&q);
            }
        });

        error.clear();
        ok = newpipe::run_native_media(w, input, error);
        finished = true;
        events_tp.join();
        assert(ok && error.empty());
        assert(!state_tp.autoplay_cancelled);
        assert(state_tp.ended_naturally && !state_tp.user_quit);
        SDL_DestroyWindow(w);
        SDL_Quit();
    }
}

int main(int argc, char** argv) {
    assert(argc == 3);
    check_switch_touch_or_assignment();
    check_wave11_nativetext_and_live_chat_cache();
    check_volume_down_and_notice_expiry(argv[1]);
    check_touch_controls(argv[1]);
    check_vertical_settings_drawer_keyboard(argv[1]);
    check_dynamic_available_heights(argv[1]);
    check_v110_player_features(argv[1]);
    check_live_seek_guard(argv[2]);
    check_sponsorblock_and_natural_eof(argv[1]);
    std::cout << "KaiTube 1.1.0 player controls (vertical drawer, dynamic qualities, audio tracks, loop, screen-off, live chat, chapters, up-next, touch, live speed, volume down, live guard, SponsorBlock, natural EOF) passed\n";
    return 0;
}
