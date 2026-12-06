#include "../src/common/auth_store.cpp"
#include <cassert>
#include <filesystem>
#include <unistd.h>
namespace newpipe { void logf(const char*, ...) {} void log_line(const std::string&) {} }
bool fail_commit = false;
int sd_rename(const char* from, const char* to) {
    if (fail_commit && std::string(from) == "sd-session.tmp") { errno=EIO; return -1; }
    if (std::filesystem::exists(to)) { errno=EEXIST; return -1; }
    return std::rename(from,to);
}
int main() {
 using namespace newpipe;
 std::string err;
 assert(is_google_cookie_domain(".youtube.com"));
 assert(!is_google_cookie_domain("youtube.com.evil.example"));
 assert(!is_google_cookie_domain("notyoutube.com"));
 auto n=parse_auth_source("# Netscape HTTP Cookie File\n#HttpOnly_.youtube.com\tTRUE\t/\tTRUE\t0\tSAPISID\ttest-only\n", "test", "", &err);
 assert(n && n->sapisid=="test-only");
 auto a=parse_auth_source(R"([{"domain":".youtube.com","name":"SAPISID","value":"test-only"}])", "test", "", &err);
 assert(a && a->authenticated());
 assert(!parse_auth_source("SAPISID=test\r\nInjected: value", "test", "", &err));
 auto dir=std::filesystem::temp_directory_path()/("kaitube-auth-"+std::to_string(getpid()));
 std::filesystem::create_directory(dir);std::filesystem::current_path(dir);
 assert(write_text_file("sd-session", "old", sd_rename));
 assert(write_text_file("sd-session", "new", sd_rename));
 std::string saved;assert(read_text_file("sd-session", saved) && saved=="new");
 fail_commit=true;
 assert(!write_text_file("sd-session", "broken", sd_rename));
 assert(read_text_file("sd-session", saved) && saved=="new");
 fail_commit=false;
 auto& store=AuthStore::instance();
 assert(store.update_from_cookie_header("SAPISID=first", "test", &err));
 assert(store.reload(&err) && store.load(&err));assert(store.session().sapisid=="first");
 // Force temporary-file failure; previous session must survive in memory and disk.
 std::filesystem::create_directory(default_auth_session_path()+".tmp");
 assert(!store.update_from_cookie_header("SAPISID=second", "test", &err));
 assert(store.session().sapisid=="first");
 assert(store.reload(&err) && store.load(&err));assert(store.session().sapisid=="first");
 std::filesystem::remove(default_auth_session_path()+".tmp");
 // Simulate interruption after moving the old session to backup.
 assert(std::rename(default_auth_session_path().c_str(), (default_auth_session_path()+".bak").c_str())==0);
 assert(store.reload(&err) && store.load(&err));assert(store.session().sapisid=="first");
 // Verify SAPISIDHASH / SAPISID1PHASH / SAPISID3PHASH + OpenSSL EVP SHA1 digest.
 assert(sha1_hex("abc") == "a9993e364706816aba3e25717850c26c9cd0d89d");
 assert(build_sapisid_hash_scheme("SAPISIDHASH", "1700000000", "secret", "https://www.youtube.com") ==
        "SAPISIDHASH 1700000000_" + sha1_hex("1700000000 secret https://www.youtube.com"));
 assert(store.update_from_cookie_header(
     "SAPISID=sap0; __Secure-1PAPISID=sap1p; __Secure-3PAPISID=sap3p", "test-multi", &err));
 {
     auto headers = store.build_youtube_headers("https://www.youtube.com", "https://www.youtube.com/", &err);
     assert(err.empty());
     std::string auth;
     for (const auto& h : headers) if (h.name == "Authorization") auth = h.value;
     assert(auth.find("SAPISIDHASH ") != std::string::npos);
     assert(auth.find("SAPISID1PHASH ") != std::string::npos);
     assert(auth.find("SAPISID3PHASH ") != std::string::npos);
     // Extract shared timestamp from SAPISIDHASH <ts>_<hash> and verify exact EVP SHA1 hashes.
     const size_t ts_start = auth.find("SAPISIDHASH ") + 12;
     const size_t ts_end = auth.find('_', ts_start);
     assert(ts_end != std::string::npos);
     const std::string ts = auth.substr(ts_start, ts_end - ts_start);
     assert(auth.find("SAPISIDHASH " + ts + "_" + sha1_hex(ts + " sap0 https://www.youtube.com")) != std::string::npos);
     assert(auth.find("SAPISID1PHASH " + ts + "_" + sha1_hex(ts + " sap1p https://www.youtube.com")) != std::string::npos);
     assert(auth.find("SAPISID3PHASH " + ts + "_" + sha1_hex(ts + " sap3p https://www.youtube.com")) != std::string::npos);
 }
 assert(store.update_from_cookie_header("__Secure-3PAPISID=only3p", "test-3p", &err));
 {
     auto headers = store.build_youtube_headers("https://www.youtube.com", "https://www.youtube.com/", &err);
     assert(err.empty());
     std::string auth;
     for (const auto& h : headers) if (h.name == "Authorization") auth = h.value;
     assert(auth.find("SAPISIDHASH ") != std::string::npos);
     assert(auth.find("SAPISID1PHASH ") == std::string::npos);
     assert(auth.find("SAPISID3PHASH ") != std::string::npos);
 }
 assert(store.clear(&err));assert(!store.has_session());
 assert(!std::filesystem::exists(default_auth_session_path()));
 assert(!std::filesystem::exists(default_auth_session_path()+".bak"));
 assert(store.reload(&err) && store.load(&err) && !store.has_session());
 std::filesystem::current_path(dir.parent_path());std::filesystem::remove_all(dir);
 puts("Cookie import, SAPISIDHASH/1P/3P EVP SHA1, domain filtering, rollback, reload and logout passed");
}
