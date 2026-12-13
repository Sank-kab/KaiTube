// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/updater.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <sys/stat.h>
#include <vector>

#include <curl/curl.h>
#include "nlohmann/json.hpp"
#include "newpipe/log.hpp"

#ifdef __SWITCH__
#include <mbedtls/sha256.h>
#include <mbedtls/version.h>
#else
#include <openssl/evp.h>
#endif

namespace newpipe {
namespace {

using nlohmann::json;

constexpr const char* kLatestReleaseApiUrl =
    "https://api.github.com/repos/Sank-kab/KaiTube/releases/latest";
constexpr const char* kUpdaterUserAgent = "KaiTube/1.1.0";

std::mutex g_running_path_mutex;
std::string g_running_nro_path;

std::string trim(std::string s) {
    auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
    s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
    return s;
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return s;
}

bool ends_with_ci(const std::string& value, const std::string& suffix) {
    if (value.size() < suffix.size()) {
        return false;
    }
    const std::string tail = to_lower(value.substr(value.size() - suffix.size()));
    return tail == to_lower(suffix);
}

struct ParsedSemver {
    int major = 0;
    int minor = 0;
    int patch = 0;
    std::string prerelease;
    bool valid = false;
};

ParsedSemver parse_semver(const std::string& raw) {
    ParsedSemver out;
    std::string s = trim(raw);
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) {
        s.erase(s.begin());
    }
    if (s.empty()) {
        return out;
    }

    const size_t plus_pos = s.find('+');
    if (plus_pos != std::string::npos) {
        s.erase(plus_pos);
    }
    const size_t dash_pos = s.find('-');
    if (dash_pos != std::string::npos) {
        out.prerelease = s.substr(dash_pos + 1);
        s.erase(dash_pos);
    }

    std::vector<int> parts;
    std::stringstream ss(s);
    std::string token;
    while (std::getline(ss, token, '.')) {
        if (token.empty()) {
            return ParsedSemver{};
        }
        for (unsigned char ch : token) {
            if (!std::isdigit(ch)) {
                return ParsedSemver{};
            }
        }
        try {
            parts.push_back(std::stoi(token));
        } catch (...) {
            return ParsedSemver{};
        }
    }
    if (parts.empty()) {
        return out;
    }
    out.major = parts[0];
    out.minor = parts.size() > 1 ? parts[1] : 0;
    out.patch = parts.size() > 2 ? parts[2] : 0;
    out.valid = true;
    return out;
}

std::string strip_leading_v(const std::string& tag) {
    std::string s = trim(tag);
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) {
        s.erase(s.begin());
    }
    return s;
}

uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0])
        | (static_cast<uint32_t>(p[1]) << 8U)
        | (static_cast<uint32_t>(p[2]) << 16U)
        | (static_cast<uint32_t>(p[3]) << 24U);
}

bool ensure_parent_directory(const std::string& file_path) {
    const size_t slash = file_path.rfind('/');
    if (slash == std::string::npos || slash == 0) {
        return true;
    }
    std::string dir = file_path.substr(0, slash);
    size_t pos = 0;
    const size_t colon_slash = dir.find(":/");
    if (colon_slash != std::string::npos) {
        pos = colon_slash + 2;
    } else if (!dir.empty() && dir[0] == '/') {
        pos = 1;
    }
    while (pos <= dir.size()) {
        const size_t next = dir.find('/', pos);
        const std::string prefix = (next == std::string::npos) ? dir : dir.substr(0, next);
        if (!prefix.empty()) {
            if (::mkdir(prefix.c_str(), 0777) != 0 && errno != EEXIST) {
                struct stat st {};
                if (::stat(prefix.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                    return false;
                }
            }
        }
        if (next == std::string::npos) {
            break;
        }
        pos = next + 1;
    }
    return true;
}

bool is_allowed_update_url(const std::string& url) {
    if (url.rfind("https://", 0) == 0) {
        return true;
    }
#ifndef __SWITCH__
    if (url.rfind("http://127.0.0.1", 0) == 0
        || url.rfind("http://localhost", 0) == 0
        || url.rfind("file://", 0) == 0) {
        return true;
    }
#endif
    return false;
}

struct FileDownloadContext {
    FILE* file = nullptr;
    uint64_t written = 0;
    uint64_t expected_total = 0;
    const std::atomic<bool>* cancel_flag = nullptr;
    UpdateProgressCallback on_progress;
};

size_t write_file_callback(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<FileDownloadContext*>(userdata);
    if (!ctx || !ctx->file) {
        return 0;
    }
    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_acquire)) {
        return 0;
    }
    const size_t written = std::fwrite(ptr, size, nmemb, ctx->file);
    ctx->written += static_cast<uint64_t>(written) * static_cast<uint64_t>(size);
    return written;
}

int progress_callback(
    void* clientp,
    curl_off_t dltotal,
    curl_off_t dlnow,
    curl_off_t /*ultotal*/,
    curl_off_t /*ulnow*/) {
    auto* ctx = static_cast<FileDownloadContext*>(clientp);
    if (!ctx) {
        return 0;
    }
    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_acquire)) {
        return 1;
    }
    if (ctx->on_progress) {
        const uint64_t downloaded = dlnow > 0 ? static_cast<uint64_t>(dlnow) : ctx->written;
        const uint64_t total = dltotal > 0 ? static_cast<uint64_t>(dltotal) : ctx->expected_total;
        ctx->on_progress(downloaded, total, "downloading");
    }
    return 0;
}

size_t write_string_callback(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    const size_t total = size * nmemb;
    if (out && total > 0) {
        out->append(static_cast<const char*>(ptr), total);
    }
    return total;
}

bool download_url_to_string(
    const std::string& url,
    const std::atomic<bool>* cancel_flag,
    std::string& out_body,
    std::string* err) {
    if (!is_allowed_update_url(url)) {
        if (err) {
            *err = "unsupported update URL scheme";
        }
        return false;
    }

#ifndef __SWITCH__
    if (url.rfind("file://", 0) == 0) {
        const std::string local_path = url.substr(7);
        std::ifstream in(local_path, std::ios::binary);
        if (!in.good()) {
            if (err) {
                *err = "failed to open local checksum file";
            }
            return false;
        }
        out_body.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return true;
    }
#endif

    CURL* curl = curl_easy_init();
    if (!curl) {
        if (err) {
            *err = "curl_easy_init failed";
        }
        return false;
    }

    FileDownloadContext cancel_ctx;
    cancel_ctx.cancel_flag = cancel_flag;
    out_body.clear();
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, kUpdaterUserAgent);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef __SWITCH__
    curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/certs/cacert.pem");
#endif
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &write_string_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out_body);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &progress_callback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancel_ctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

    const CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);

    if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
        if (err) {
            *err = "update cancelled";
        }
        return false;
    }
    if (rc != CURLE_OK || status < 200 || status >= 300) {
        if (err) {
            *err = "checksum download failed (curl=" + std::to_string(static_cast<int>(rc))
                + ", http=" + std::to_string(status) + ")";
        }
        return false;
    }
    return true;
}

bool download_url_to_file(
    const std::string& url,
    const std::string& dest_path,
    uint64_t expected_total,
    UpdateProgressCallback on_progress,
    const std::atomic<bool>* cancel_flag,
    uint64_t* out_written,
    std::string* err) {
    if (!is_allowed_update_url(url)) {
        if (err) {
            *err = "unsupported update URL scheme";
        }
        return false;
    }

#ifndef __SWITCH__
    if (url.rfind("file://", 0) == 0) {
        const std::string local_path = url.substr(7);
        std::ifstream in(local_path, std::ios::binary);
        if (!in.good()) {
            if (err) {
                *err = "failed to open local NRO source";
            }
            return false;
        }
        std::ofstream out(dest_path, std::ios::binary | std::ios::trunc);
        if (!out.good()) {
            if (err) {
                *err = "failed to create staging NRO file";
            }
            return false;
        }
        std::array<char, 65536> buf{};
        uint64_t copied = 0;
        while (in.good()) {
            if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
                out.close();
                std::remove(dest_path.c_str());
                if (err) {
                    *err = "update cancelled";
                }
                return false;
            }
            in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const std::streamsize got = in.gcount();
            if (got > 0) {
                out.write(buf.data(), got);
                if (!out.good()) {
                    out.close();
                    std::remove(dest_path.c_str());
                    if (err) {
                        *err = "write failed while staging NRO";
                    }
                    return false;
                }
                copied += static_cast<uint64_t>(got);
                if (on_progress) {
                    on_progress(copied, expected_total > 0 ? expected_total : copied, "downloading");
                }
            }
        }
        out.flush();
        if (!out.good()) {
            out.close();
            std::remove(dest_path.c_str());
            if (err) {
                *err = "flush failed while staging NRO";
            }
            return false;
        }
        if (out_written) {
            *out_written = copied;
        }
        return true;
    }
#endif

    FILE* fp = std::fopen(dest_path.c_str(), "wb");
    if (!fp) {
        if (err) {
            *err = "failed to create staging file (errno=" + std::to_string(errno) + ")";
        }
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        std::fclose(fp);
        std::remove(dest_path.c_str());
        if (err) {
            *err = "curl_easy_init failed";
        }
        return false;
    }

    FileDownloadContext ctx;
    ctx.file = fp;
    ctx.expected_total = expected_total;
    ctx.cancel_flag = cancel_flag;
    ctx.on_progress = std::move(on_progress);

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, kUpdaterUserAgent);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 65536L);
    curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef __SWITCH__
    curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/certs/cacert.pem");
#endif
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &write_file_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &progress_callback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

    const CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);

    const int flush_rc = std::fflush(fp);
    const int close_rc = std::fclose(fp);

    if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
        std::remove(dest_path.c_str());
        if (err) {
            *err = "update cancelled";
        }
        return false;
    }
    if (rc != CURLE_OK || status < 200 || status >= 300 || flush_rc != 0 || close_rc != 0) {
        std::remove(dest_path.c_str());
        if (err) {
            *err = "NRO download failed (curl=" + std::to_string(static_cast<int>(rc))
                + ", http=" + std::to_string(status) + ")";
        }
        return false;
    }
    if (out_written) {
        *out_written = ctx.written;
    }
    return true;
}

}  // namespace

int compare_semver(const std::string& a, const std::string& b) {
    const ParsedSemver pa = parse_semver(a);
    const ParsedSemver pb = parse_semver(b);
    if (!pa.valid && !pb.valid) {
        return 0;
    }
    if (!pa.valid) {
        return -1;
    }
    if (!pb.valid) {
        return 1;
    }
    if (pa.major != pb.major) return pa.major < pb.major ? -1 : 1;
    if (pa.minor != pb.minor) return pa.minor < pb.minor ? -1 : 1;
    if (pa.patch != pb.patch) return pa.patch < pb.patch ? -1 : 1;

    // Release version > prerelease of same numeric core.
    if (pa.prerelease.empty() != pb.prerelease.empty()) {
        return pa.prerelease.empty() ? 1 : -1;
    }
    if (pa.prerelease != pb.prerelease) {
        return pa.prerelease < pb.prerelease ? -1 : 1;
    }
    return 0;
}

std::optional<UpdateInfo> parse_github_release_json(
    const std::string& json_body,
    const std::string& current_version,
    std::string* err) {
    const json root = json::parse(json_body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        if (err) {
            *err = "invalid GitHub release JSON";
        }
        return std::nullopt;
    }

    if (root.value("draft", false) || root.value("prerelease", false)) {
        if (err) {
            *err = "latest release is draft or prerelease";
        }
        return std::nullopt;
    }

    UpdateInfo info;
    info.current_version = strip_leading_v(current_version);
    info.tag_name = root.value("tag_name", std::string{});
    info.latest_version = strip_leading_v(info.tag_name);
    info.release_notes = root.value("body", std::string{});
    info.html_url = root.value("html_url", std::string{});

    if (info.latest_version.empty()) {
        if (err) {
            *err = "release tag_name missing";
        }
        return std::nullopt;
    }

    if (root.contains("assets") && root.at("assets").is_array()) {
        for (const auto& asset : root.at("assets")) {
            if (!asset.is_object()) {
                continue;
            }
            const std::string name = asset.value("name", std::string{});
            const std::string url = asset.value("browser_download_url", std::string{});
            if (name.empty() || url.empty()) {
                continue;
            }
            if (info.nro_download_url.empty() && ends_with_ci(name, ".nro")) {
                info.nro_filename = name;
                info.nro_download_url = url;
                if (asset.contains("size") && asset.at("size").is_number_unsigned()) {
                    info.nro_size_bytes = asset.at("size").get<uint64_t>();
                } else if (asset.contains("size") && asset.at("size").is_number_integer()) {
                    const auto sz = asset.at("size").get<int64_t>();
                    info.nro_size_bytes = sz > 0 ? static_cast<uint64_t>(sz) : 0;
                }
            } else if (info.sha256sums_url.empty()
                       && (name == "SHA256SUMS" || ends_with_ci(name, "sha256sums")
                           || ends_with_ci(name, "sha256sums.txt"))) {
                info.sha256sums_url = url;
            }
        }
    }

    info.update_available =
        (compare_semver(info.current_version, info.latest_version) < 0)
        && !info.nro_download_url.empty();

    if (err) {
        err->clear();
    }
    return info;
}

std::optional<UpdateInfo> check_for_github_update(
    HttpClient* client,
    const std::string& current_version,
    std::string* err) {
    HttpsHttpClient owned_client;
    HttpClient* active_client = client ? client : &owned_client;

    const auto body = active_client->get(
        kLatestReleaseApiUrl,
        {
            {"Accept", "application/vnd.github+json"},
            {"User-Agent", kUpdaterUserAgent},
        });
    if (!body.has_value() || body->empty()) {
        if (err) {
            *err = "GitHub release API request failed";
        }
        return std::nullopt;
    }

    return parse_github_release_json(*body, current_version, err);
}

bool compute_file_sha256_hex(
    const std::string& path,
    std::string& out_hex,
    std::string* err) {
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) {
        if (err) {
            *err = "cannot open file for SHA-256: " + path;
        }
        return false;
    }

    std::array<uint8_t, 32> digest{};
    std::array<char, 65536> buffer{};

#ifdef __SWITCH__
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 3
    int rc = mbedtls_sha256_starts(&ctx, 0);
#else
    int rc = mbedtls_sha256_starts_ret(&ctx, 0);
#endif
    if (rc != 0) {
        mbedtls_sha256_free(&ctx);
        if (err) {
            *err = "mbedtls_sha256_starts failed";
        }
        return false;
    }

    while (in.good()) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = in.gcount();
        if (got > 0) {
#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 3
            rc = mbedtls_sha256_update(
                &ctx,
                reinterpret_cast<const unsigned char*>(buffer.data()),
                static_cast<size_t>(got));
#else
            rc = mbedtls_sha256_update_ret(
                &ctx,
                reinterpret_cast<const unsigned char*>(buffer.data()),
                static_cast<size_t>(got));
#endif
            if (rc != 0) {
                mbedtls_sha256_free(&ctx);
                if (err) {
                    *err = "mbedtls_sha256_update failed";
                }
                return false;
            }
        }
    }

#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 3
    rc = mbedtls_sha256_finish(&ctx, digest.data());
#else
    rc = mbedtls_sha256_finish_ret(&ctx, digest.data());
#endif
    mbedtls_sha256_free(&ctx);
    if (rc != 0) {
        if (err) {
            *err = "mbedtls_sha256_finish failed";
        }
        return false;
    }
#else
    EVP_MD_CTX* md_ctx = EVP_MD_CTX_new();
    if (!md_ctx) {
        if (err) {
            *err = "EVP_MD_CTX_new failed";
        }
        return false;
    }
    if (EVP_DigestInit_ex(md_ctx, EVP_sha256(), nullptr) != 1) {
        EVP_MD_CTX_free(md_ctx);
        if (err) {
            *err = "EVP_DigestInit_ex failed";
        }
        return false;
    }
    while (in.good()) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = in.gcount();
        if (got > 0 && EVP_DigestUpdate(md_ctx, buffer.data(), static_cast<size_t>(got)) != 1) {
            EVP_MD_CTX_free(md_ctx);
            if (err) {
                *err = "EVP_DigestUpdate failed";
            }
            return false;
        }
    }
    unsigned int digest_len = 0;
    const int ok = EVP_DigestFinal_ex(md_ctx, digest.data(), &digest_len);
    EVP_MD_CTX_free(md_ctx);
    if (ok != 1 || digest_len != 32) {
        if (err) {
            *err = "EVP_DigestFinal_ex failed";
        }
        return false;
    }
#endif

    static constexpr char kHex[] = "0123456789abcdef";
    out_hex.resize(64);
    for (size_t i = 0; i < 32; ++i) {
        out_hex[i * 2] = kHex[(digest[i] >> 4U) & 0xFU];
        out_hex[i * 2 + 1] = kHex[digest[i] & 0xFU];
    }
    if (err) {
        err->clear();
    }
    return true;
}

std::optional<std::string> extract_sha256_for_filename(
    const std::string& sha256sums_body,
    const std::string& filename) {
    if (sha256sums_body.empty() || filename.empty()) {
        return std::nullopt;
    }

    const std::string wanted_lower = to_lower(filename);
    std::stringstream ss(sha256sums_body);
    std::string line;
    while (std::getline(ss, line)) {
        line = trim(line);
        if (line.size() < 66) {
            continue;
        }
        const std::string hash_part = to_lower(line.substr(0, 64));
        bool all_hex = true;
        for (char ch : hash_part) {
            if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
                all_hex = false;
                break;
            }
        }
        if (!all_hex || !std::isspace(static_cast<unsigned char>(line[64]))) {
            continue;
        }

        std::string entry_name = trim(line.substr(65));
        if (!entry_name.empty() && entry_name[0] == '*') {
            entry_name.erase(entry_name.begin());
        }
        const std::string entry_lower = to_lower(entry_name);
        if (entry_lower == wanted_lower) {
            return hash_part;
        }
        const size_t slash = entry_lower.find_last_of("/\\");
        if (slash != std::string::npos && entry_lower.substr(slash + 1) == wanted_lower) {
            return hash_part;
        }
    }
    return std::nullopt;
}

bool validate_nro_file(
    const std::string& path,
    uint64_t expected_min_size,
    std::string* err) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        if (err) {
            *err = "NRO file not found";
        }
        return false;
    }
    const uint64_t file_size = st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0ULL;
    const uint64_t min_required = std::max<uint64_t>(expected_min_size, 0x80ULL);
    if (file_size < min_required) {
        if (err) {
            *err = "NRO file is smaller than minimum expected size";
        }
        return false;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in.good()) {
        if (err) {
            *err = "cannot open NRO file for validation";
        }
        return false;
    }

    std::array<uint8_t, 0x80> header{};
    in.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (in.gcount() < static_cast<std::streamsize>(header.size())) {
        if (err) {
            *err = "NRO header truncated";
        }
        return false;
    }

    if (std::memcmp(header.data() + 0x10, "NRO0", 4) != 0) {
        if (err) {
            *err = "invalid NRO0 magic at offset 0x10";
        }
        return false;
    }

    const uint32_t nro_size = read_le32(header.data() + 0x18);
    if (nro_size < 0x80U || static_cast<uint64_t>(nro_size) + 4ULL > file_size) {
        if (err) {
            *err = "invalid NRO size or missing ASET section";
        }
        return false;
    }

    in.seekg(static_cast<std::streamoff>(nro_size), std::ios::beg);
    char aset_magic[4]{};
    in.read(aset_magic, 4);
    if (in.gcount() != 4 || std::memcmp(aset_magic, "ASET", 4) != 0) {
        if (err) {
            *err = "invalid ASET magic at NRO asset offset";
        }
        return false;
    }

    if (err) {
        err->clear();
    }
    return true;
}

bool atomic_replace_nro_file(
    const std::string& staged_nro_path,
    const std::string& target_nro_path,
    std::string* err) {
    if (staged_nro_path.empty() || target_nro_path.empty()) {
        if (err) {
            *err = "missing staging or target NRO path";
        }
        return false;
    }

    const std::string backup_path = target_nro_path + ".bak";
    struct stat target_stat {};
    const bool target_exists = (::stat(target_nro_path.c_str(), &target_stat) == 0);

    if (target_exists) {
        if (std::remove(backup_path.c_str()) != 0 && errno != ENOENT) {
            if (err) {
                *err = "failed to clear stale backup NRO";
            }
            return false;
        }
        if (std::rename(target_nro_path.c_str(), backup_path.c_str()) != 0) {
            if (err) {
                *err = "failed to back up existing NRO (errno=" + std::to_string(errno) + ")";
            }
            return false;
        }
    }

    if (std::rename(staged_nro_path.c_str(), target_nro_path.c_str()) != 0) {
        const int replace_errno = errno;
        if (target_exists) {
            const int rb = std::rename(backup_path.c_str(), target_nro_path.c_str());
            logf("updater: atomic swap failed errno=%d rollback=%d", replace_errno, rb);
        }
        std::remove(staged_nro_path.c_str());
        if (err) {
            *err = "failed to install updated NRO (errno=" + std::to_string(replace_errno) + ")";
        }
        return false;
    }

    if (target_exists) {
        std::remove(backup_path.c_str());
    }
    if (err) {
        err->clear();
    }
    return true;
}

bool download_and_apply_nro_update(
    const UpdateInfo& info,
    const std::string& target_nro_path,
    UpdateProgressCallback on_progress,
    const std::atomic<bool>* cancel_flag,
    std::string* err) {
    if (info.nro_download_url.empty() || target_nro_path.empty()) {
        if (err) {
            *err = "missing NRO download URL or target path";
        }
        return false;
    }
    if (!ensure_parent_directory(target_nro_path)) {
        if (err) {
            *err = "failed to create target NRO directory";
        }
        return false;
    }

    const std::string staged_path = target_nro_path + ".new.tmp";
    std::remove(staged_path.c_str());

    uint64_t downloaded_bytes = 0;
    if (!download_url_to_file(
            info.nro_download_url,
            staged_path,
            info.nro_size_bytes,
            on_progress,
            cancel_flag,
            &downloaded_bytes,
            err)) {
        std::remove(staged_path.c_str());
        return false;
    }

    if (on_progress) {
        on_progress(downloaded_bytes,
                    info.nro_size_bytes > 0 ? info.nro_size_bytes : downloaded_bytes,
                    "verifying");
    }

    if (!info.sha256sums_url.empty()) {
        std::string sums_body;
        if (!download_url_to_string(info.sha256sums_url, cancel_flag, sums_body, err)) {
            std::remove(staged_path.c_str());
            return false;
        }
        const std::string match_name = !info.nro_filename.empty()
            ? info.nro_filename
            : target_nro_path.substr(target_nro_path.find_last_of("/\\") + 1);
        const auto expected_hash = extract_sha256_for_filename(sums_body, match_name);
        if (!expected_hash.has_value()) {
            std::remove(staged_path.c_str());
            if (err) {
                *err = "SHA256SUMS missing entry for " + match_name;
            }
            return false;
        }
        std::string actual_hash;
        if (!compute_file_sha256_hex(staged_path, actual_hash, err)) {
            std::remove(staged_path.c_str());
            return false;
        }
        if (actual_hash != *expected_hash) {
            std::remove(staged_path.c_str());
            logf("updater: SHA-256 mismatch expected=%s actual=%s",
                 expected_hash->c_str(), actual_hash.c_str());
            if (err) {
                *err = "SHA-256 verification failed";
            }
            return false;
        }
    }

    const uint64_t min_size = info.nro_size_bytes > 0
        ? std::min<uint64_t>(info.nro_size_bytes, 4096ULL)
        : 4096ULL;
    if (!validate_nro_file(staged_path, min_size, err)) {
        std::remove(staged_path.c_str());
        return false;
    }

    if (on_progress) {
        on_progress(downloaded_bytes,
                    info.nro_size_bytes > 0 ? info.nro_size_bytes : downloaded_bytes,
                    "installing");
    }

    if (!atomic_replace_nro_file(staged_path, target_nro_path, err)) {
        std::remove(staged_path.c_str());
        return false;
    }

    logf("updater: successfully updated %s to v%s (%llu bytes)",
         target_nro_path.c_str(),
         info.latest_version.c_str(),
         static_cast<unsigned long long>(downloaded_bytes));
    return true;
}

void set_running_nro_path(const std::string& argv0_path) {
    std::lock_guard<std::mutex> lock(g_running_path_mutex);
    const std::string cleaned = trim(argv0_path);
    if (!cleaned.empty() && ends_with_ci(cleaned, ".nro")) {
        g_running_nro_path = cleaned;
    } else {
        g_running_nro_path.clear();
    }
}

std::string running_nro_path() {
    std::lock_guard<std::mutex> lock(g_running_path_mutex);
    if (!g_running_nro_path.empty()) {
        return g_running_nro_path;
    }
#ifdef __SWITCH__
    return "sdmc:/switch/KaiTube.nro";
#else
    return {};
#endif
}

}  // namespace newpipe
