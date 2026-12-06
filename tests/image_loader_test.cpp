#include "newpipe/http_client.hpp"
#include "newpipe/image_loader.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(KAITUBE_HAS_WEBP)
#include <webp/encode.h>
#endif

int main() {
    using namespace newpipe;

    // 1. Protocol-relative & whitespace URL normalization.
    assert(normalize_image_url("  //i.ytimg.com/vi/dQw4w9WgXcQ/hqdefault.jpg  ") ==
           "https://i.ytimg.com/vi/dQw4w9WgXcQ/hqdefault.jpg");
    assert(normalize_image_url("https://example.com/a.jpg") == "https://example.com/a.jpg");
    assert(normalize_image_url("   ").empty());

    // 2. YouTube thumbnail candidate fallback chain (mqdefault -> hqdefault -> 0.jpg)
    //    for vi, vi_webp, ?sqp=..., i9.ytimg.com, and img.youtube.com.
    for (const std::string& input : {
             std::string("//i.ytimg.com/vi_webp/dQw4w9WgXcQ/hq720.webp?sqp=-oaymwEc"),
             std::string("https://i9.ytimg.com/vi/dQw4w9WgXcQ/maxresdefault.jpg?sqp=123"),
             std::string("http://img.youtube.com/vi/dQw4w9WgXcQ/sddefault.jpg"),
         }) {
        auto cands = build_image_candidate_urls(input);
        assert(cands.size() == 3);
        assert(cands[0] == "https://i.ytimg.com/vi/dQw4w9WgXcQ/mqdefault.jpg");
        assert(cands[1] == "https://i.ytimg.com/vi/dQw4w9WgXcQ/hqdefault.jpg");
        assert(cands[2] == "https://i.ytimg.com/vi/dQw4w9WgXcQ/0.jpg");
    }

    // Non-ytimg WebP URL retains original + .jpg fallback.
    {
        auto cands = build_image_candidate_urls("//cdn.example.com/vi_webp/thumb.webp?v=1");
        assert(cands.size() == 2);
        assert(cands[0] == "https://cdn.example.com/vi_webp/thumb.webp?v=1");
        assert(cands[1] == "https://cdn.example.com/vi/thumb.jpg?v=1");
    }

    // 3. Supported image magic validation.
    assert(is_supported_image_bytes(std::string("\xFF\xD8\xFF\xE0\x00\x10", 6)));
    assert(is_supported_image_bytes(std::string("\x89PNG\r\n\x1a\n\x00\x00", 10)));
    assert(is_supported_image_bytes("GIF89a1234"));
    assert(!is_supported_image_bytes("<html>404 Not Found</html>"));
    assert(!is_supported_image_bytes(""));

    // 4. WebP detection & decode_webp_to_png (when KAITUBE_HAS_WEBP is enabled).
#if defined(KAITUBE_HAS_WEBP)
    {
        const uint8_t rgba[4 * 4] = {
            255, 0, 0, 255,   0, 255, 0, 255,
            0, 0, 255, 255,   255, 255, 255, 255,
        };
        uint8_t* encoded = nullptr;
        size_t encoded_size = WebPEncodeLosslessRGBA(rgba, 2, 2, 2 * 4, &encoded);
        assert(encoded != nullptr && encoded_size >= 12);
        std::string webp_bytes(reinterpret_cast<const char*>(encoded), encoded_size);
        WebPFree(encoded);

        assert(is_webp_bytes(webp_bytes));
        assert(!is_supported_image_bytes(webp_bytes));

        std::string png_out;
        assert(decode_webp_to_png(webp_bytes, &png_out));
        assert(is_supported_image_bytes(png_out));
        assert(png_out.size() > 33);
        assert(std::memcmp(png_out.data(), "\x89PNG\r\n\x1a\n", 8) == 0);
        assert(png_out.find("IHDR") != std::string::npos);
        assert(png_out.find("IDAT") != std::string::npos);
        assert(png_out.find("IEND") != std::string::npos);

        // Corrupt WebP must fail gracefully.
        std::string bad_out;
        assert(!decode_webp_to_png("RIFF\x10\x00\x00\x00WEBPVP8 bad", &bad_out));
    }
#endif

    // 5. Wave 4 regression: ui_requests_cancel=true (UI exit into video playback)
    //    must NOT abort HttpsHttpClient outside a UI HttpCancelScope, while
    //    requests inside HttpCancelScope(&ui_requests_cancel) MUST abort immediately.
    {
        int sfd = ::socket(AF_INET, SOCK_STREAM, 0);
        assert(sfd >= 0);
        int opt = 1;
        ::setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        assert(::bind(sfd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        socklen_t len = sizeof(addr);
        assert(::getsockname(sfd, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        const int port = ntohs(addr.sin_port);
        assert(::listen(sfd, 4) == 0);

        std::thread server([sfd]() {
            int cfd = ::accept(sfd, nullptr, nullptr);
            if (cfd >= 0) {
                char req[512];
                (void)::recv(cfd, req, sizeof(req), 0);
                const char* resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nOK";
                (void)::send(cfd, resp, std::strlen(resp), 0);
                ::close(cfd);
            }
            ::close(sfd);
        });

        ui_requests_cancel.store(true);
        HttpsHttpClient client;
        const std::string url = "http://127.0.0.1:" + std::to_string(port) + "/player";

        // Outside UI cancel scope: player API request MUST succeed even when ui_requests_cancel==true!
        auto player_res = client.get(url);
        assert(player_res.has_value() && *player_res == "OK");

        // Inside UI cancel scope: UI request MUST abort immediately without hitting network!
        {
            HttpCancelScope ui_scope(&ui_requests_cancel);
            auto ui_res = client.get(url);
            assert(!ui_res.has_value());
        }

        ui_requests_cancel.store(false);
        server.join();
    }

    // 6. ImageLoader lifecycle & HTTP shutdown safety (must start, stop cleanly, and unwind CURL).
    ImageLoader::instance().start();
    ImageLoader::instance().stop();
    cleanup_thread_http_client();
    shutdown_http_client();
    assert(ui_requests_cancel.load());

    std::cout << "ImageLoader URL normalization, fallback chain, WebP->PNG decode, ui_requests_cancel isolation, and clean HTTP shutdown passed\n";
    return 0;
}
