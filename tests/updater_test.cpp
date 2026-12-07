// Host regression test for KaiTube v1.1.0 GitHub release checker & safe .nro self-updater.
#include "newpipe/updater.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string build_synthetic_nro(uint32_t nro_size, uint32_t total_size, uint8_t fill_byte,
                                bool valid_nro_magic = true, bool valid_aset_magic = true) {
    assert(total_size >= nro_size + 16 && nro_size >= 0x80);
    std::string bytes(total_size, static_cast<char>(fill_byte));
    if (valid_nro_magic) {
        std::memcpy(bytes.data() + 0x10, "NRO0", 4);
    } else {
        std::memcpy(bytes.data() + 0x10, "BAD0", 4);
    }
    bytes[0x18] = static_cast<char>(nro_size & 0xFFU);
    bytes[0x19] = static_cast<char>((nro_size >> 8U) & 0xFFU);
    bytes[0x1A] = static_cast<char>((nro_size >> 16U) & 0xFFU);
    bytes[0x1B] = static_cast<char>((nro_size >> 24U) & 0xFFU);
    if (valid_aset_magic) {
        std::memcpy(bytes.data() + nro_size, "ASET", 4);
    } else {
        std::memcpy(bytes.data() + nro_size, "NOPE", 4);
    }
    return bytes;
}

std::string read_file_bytes(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    assert(in.good());
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void write_file_bytes(const std::filesystem::path& p, const std::string& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    assert(out.good());
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.close();
    assert(out.good());
}

class LoopbackHttpServer {
public:
    LoopbackHttpServer() {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        assert(listen_fd_ >= 0);
        int opt = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        assert(::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        socklen_t len = sizeof(addr);
        assert(::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        port_ = ntohs(addr.sin_port);
        assert(::listen(listen_fd_, 8) == 0);

        thread_ = std::thread([this]() { serve(); });
    }

    ~LoopbackHttpServer() {
        stop_.store(true);
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    void set_route(const std::string& path, const std::string& body) {
        std::lock_guard<std::mutex> lock(mutex_);
        routes_[path] = body;
    }

    std::string url(const std::string& path) const {
        return "http://127.0.0.1:" + std::to_string(port_) + path;
    }

private:
    void serve() {
        while (!stop_.load()) {
            sockaddr_in cli{};
            socklen_t clen = sizeof(cli);
            int fd = ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&cli), &clen);
            if (fd < 0) {
                if (stop_.load()) break;
                continue;
            }
            char req[2048]{};
            const ssize_t n = ::recv(fd, req, sizeof(req) - 1, 0);
            if (n > 0) {
                std::string s(req, static_cast<size_t>(n));
                std::string path = "/";
                const size_t sp1 = s.find(' ');
                if (sp1 != std::string::npos) {
                    const size_t sp2 = s.find(' ', sp1 + 1);
                    if (sp2 != std::string::npos) {
                        path = s.substr(sp1 + 1, sp2 - sp1 - 1);
                    }
                }
                std::string body;
                bool found = false;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    auto it = routes_.find(path);
                    if (it != routes_.end()) {
                        body = it->second;
                        found = true;
                    }
                }
                std::string resp;
                if (found) {
                    resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size())
                         + "\r\nConnection: close\r\n\r\n";
                    ::send(fd, resp.data(), resp.size(), 0);
                    size_t sent = 0;
                    while (sent < body.size()) {
                        ssize_t w = ::send(fd, body.data() + sent, body.size() - sent, 0);
                        if (w <= 0) break;
                        sent += static_cast<size_t>(w);
                    }
                } else {
                    resp = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    ::send(fd, resp.data(), resp.size(), 0);
                }
            }
            ::close(fd);
        }
    }

    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::atomic_bool stop_{false};
    std::mutex mutex_;
    std::map<std::string, std::string> routes_;
    std::thread thread_;
};

class MockReleaseHttpClient final : public newpipe::HttpClient {
public:
    std::string response_body;
    std::optional<std::string> get(
        const std::string& url,
        const std::vector<newpipe::HttpHeader>& /*headers*/ = {}) override {
        if (url.find("api.github.com/repos/Sank-kab/KaiTube/releases/latest") != std::string::npos) {
            return response_body;
        }
        return std::nullopt;
    }
    std::optional<std::string> post(
        const std::string& /*url*/,
        const std::string& /*body*/,
        const std::vector<newpipe::HttpHeader>& /*headers*/ = {}) override {
        return std::nullopt;
    }
};

}  // namespace

int main() {
    using namespace newpipe;
    namespace fs = std::filesystem;

    // 1. Semver comparison.
    assert(compare_semver("1.0.1", "1.1.0") < 0);
    assert(compare_semver("v1.1.0", "1.1.0") == 0);
    assert(compare_semver("1.2.0", "1.10.0") < 0);
    assert(compare_semver("v2.0", "1.9.9") > 0);
    assert(compare_semver("1.1.0-beta.1", "1.1.0") < 0);
    assert(compare_semver("1.1.0", "1.1.0-rc1") > 0);

    // 2. GitHub release JSON parsing (newer / equal / older / draft / prerelease / missing asset).
    std::string err;
    const std::string release_v120 = R"({
        "tag_name": "v1.2.0",
        "draft": false,
        "prerelease": false,
        "html_url": "https://github.com/Sank-kab/KaiTube/releases/tag/v1.2.0",
        "body": "What's new in 1.2.0",
        "assets": [
            {"name": "KaiTube-1.2.0.nro", "size": 45000000, "browser_download_url": "https://github.com/Sank-kab/KaiTube/releases/download/v1.2.0/KaiTube-1.2.0.nro"},
            {"name": "SHA256SUMS", "size": 84, "browser_download_url": "https://github.com/Sank-kab/KaiTube/releases/download/v1.2.0/SHA256SUMS"}
        ]
    })";
    {
        MockReleaseHttpClient mock;
        mock.response_body = release_v120;
        auto newer = check_for_github_update(&mock, "1.1.0", &err);
        assert(newer.has_value() && err.empty());
        assert(newer->update_available);
        assert(newer->latest_version == "1.2.0");
        assert(newer->nro_filename == "KaiTube-1.2.0.nro");
        assert(newer->nro_size_bytes == 45000000ULL);
        assert(!newer->sha256sums_url.empty());

        auto equal = parse_github_release_json(release_v120, "1.2.0", &err);
        assert(equal.has_value() && !equal->update_available);

        auto older = parse_github_release_json(release_v120, "1.3.0", &err);
        assert(older.has_value() && !older->update_available);

        auto prerelease = parse_github_release_json(
            R"({"tag_name":"v1.3.0-rc1","draft":false,"prerelease":true,"assets":[]})", "1.1.0", &err);
        assert(!prerelease.has_value());

        auto draft = parse_github_release_json(
            R"({"tag_name":"v1.3.0","draft":true,"prerelease":false,"assets":[]})", "1.1.0", &err);
        assert(!draft.has_value());

        auto missing_nro = parse_github_release_json(
            R"({"tag_name":"v1.3.0","draft":false,"prerelease":false,"assets":[{"name":"SHA256SUMS","browser_download_url":"https://example.invalid/SHA256SUMS"}]})",
            "1.1.0", &err);
        assert(missing_nro.has_value() && !missing_nro->update_available);
    }

    // 3. Temp dir setup + SHA-256 NIST vector + SHA256SUMS parsing.
    const fs::path tmp_dir = fs::temp_directory_path() / ("kaitube-updater-test-" + std::to_string(getpid()));
    fs::create_directories(tmp_dir);

    {
        const fs::path abc_file = tmp_dir / "abc.bin";
        write_file_bytes(abc_file, "abc");
        std::string hex;
        assert(compute_file_sha256_hex(abc_file.string(), hex, &err));
        assert(hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

        const std::string sums =
            "0000000000000000000000000000000000000000000000000000000000000000  other.bin\n"
            "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD *output/KaiTube-1.2.0.nro\n";
        auto extracted = extract_sha256_for_filename(sums, "KaiTube-1.2.0.nro");
        assert(extracted.has_value() && *extracted == hex);
        assert(!extract_sha256_for_filename(sums, "missing.nro").has_value());
    }

    // 4. NRO0 / ASET validation.
    const std::string nro_old = build_synthetic_nro(8192, 12288, 0x11);
    const std::string nro_new = build_synthetic_nro(8192, 12288, 0x22);
    const std::string nro_bad_magic = build_synthetic_nro(8192, 12288, 0x33, false, true);
    const std::string nro_bad_aset = build_synthetic_nro(8192, 12288, 0x44, true, false);
    {
        const fs::path p_ok = tmp_dir / "ok.nro";
        const fs::path p_bad1 = tmp_dir / "bad_magic.nro";
        const fs::path p_bad2 = tmp_dir / "bad_aset.nro";
        const fs::path p_small = tmp_dir / "small.nro";
        write_file_bytes(p_ok, nro_new);
        write_file_bytes(p_bad1, nro_bad_magic);
        write_file_bytes(p_bad2, nro_bad_aset);
        write_file_bytes(p_small, "short");

        assert(validate_nro_file(p_ok.string(), 4096, &err));
        assert(!validate_nro_file(p_bad1.string(), 4096, &err));
        assert(!validate_nro_file(p_bad2.string(), 4096, &err));
        assert(!validate_nro_file(p_small.string(), 4096, &err));
    }

    // 5. End-to-end loopback HTTP download + SHA-256 + NRO0/ASET + atomic replace + rollback checks.
    {
        LoopbackHttpServer server;
        const fs::path tmp_new = tmp_dir / "ref_new.nro";
        const fs::path tmp_bad = tmp_dir / "ref_bad.nro";
        write_file_bytes(tmp_new, nro_new);
        write_file_bytes(tmp_bad, nro_bad_magic);

        std::string hash_new, hash_bad;
        assert(compute_file_sha256_hex(tmp_new.string(), hash_new, &err));
        assert(compute_file_sha256_hex(tmp_bad.string(), hash_bad, &err));

        server.set_route("/KaiTube-1.2.0.nro", nro_new);
        server.set_route("/SHA256SUMS.ok", hash_new + "  KaiTube-1.2.0.nro\n");
        server.set_route("/SHA256SUMS.bad", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff  KaiTube-1.2.0.nro\n");
        server.set_route("/KaiTube-bad.nro", nro_bad_magic);
        server.set_route("/SHA256SUMS.badnro", hash_bad + "  KaiTube-bad.nro\n");

        const fs::path target = tmp_dir / "installed" / "KaiTube.nro";
        fs::create_directories(target.parent_path());
        write_file_bytes(target, nro_old);

        // 5a: Successful update + progress callbacks + atomic swap (no leftover .tmp/.bak).
        UpdateInfo info;
        info.current_version = "1.1.0";
        info.latest_version = "1.2.0";
        info.nro_filename = "KaiTube-1.2.0.nro";
        info.nro_download_url = server.url("/KaiTube-1.2.0.nro");
        info.nro_size_bytes = nro_new.size();
        info.sha256sums_url = server.url("/SHA256SUMS.ok");
        info.update_available = true;

        bool saw_verifying = false, saw_installing = false;
        std::atomic<bool> cancel{false};
        assert(download_and_apply_nro_update(
            info, target.string(),
            [&](uint64_t, uint64_t, const std::string& stage) {
                if (stage == "verifying") saw_verifying = true;
                if (stage == "installing") saw_installing = true;
            },
            &cancel, &err));
        assert(saw_verifying && saw_installing);
        assert(read_file_bytes(target) == nro_new);
        assert(!fs::exists(target.string() + ".new.tmp"));
        assert(!fs::exists(target.string() + ".bak"));

        // 5b: Rollback on SHA-256 mismatch — target.nro MUST stay untouched!
        info.sha256sums_url = server.url("/SHA256SUMS.bad");
        assert(!download_and_apply_nro_update(info, target.string(), {}, &cancel, &err));
        assert(err.find("SHA-256") != std::string::npos);
        assert(read_file_bytes(target) == nro_new);
        assert(!fs::exists(target.string() + ".new.tmp"));

        // 5c: Rollback on invalid NRO0 magic (even with matching SHA-256) — target.nro MUST stay untouched!
        info.nro_filename = "KaiTube-bad.nro";
        info.nro_download_url = server.url("/KaiTube-bad.nro");
        info.sha256sums_url = server.url("/SHA256SUMS.badnro");
        assert(!download_and_apply_nro_update(info, target.string(), {}, &cancel, &err));
        assert(read_file_bytes(target) == nro_new);
        assert(!fs::exists(target.string() + ".new.tmp"));

        // 5d: Pre-cancelled update aborts cleanly without modifying target.nro.
        info.nro_filename = "KaiTube-1.2.0.nro";
        info.nro_download_url = server.url("/KaiTube-1.2.0.nro");
        info.sha256sums_url = server.url("/SHA256SUMS.ok");
        cancel.store(true);
        assert(!download_and_apply_nro_update(info, target.string(), {}, &cancel, &err));
        assert(read_file_bytes(target) == nro_new);
    }

    // 6. running_nro_path setter/getter.
    set_running_nro_path("sdmc:/switch/KaiTube-1.1.0.nro");
    assert(running_nro_path() == "sdmc:/switch/KaiTube-1.1.0.nro");
    set_running_nro_path("not_an_nro_binary");
    assert(running_nro_path().empty());

    fs::remove_all(tmp_dir);
    std::cout << "Updater semver, GitHub JSON, SHA-256, NRO0/ASET, atomic swap & rollback tests passed\n";
    return 0;
}
