#include "newpipe/auth_store.hpp"
#include "newpipe/http_client.hpp"
#include "newpipe/tv_oauth.hpp"
#include "newpipe/youtube_catalog_service.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>
#include <unistd.h>

namespace {

class MockHttpClient final : public newpipe::HttpClient {
public:
    std::unordered_map<std::string, std::string> get_responses;
    std::vector<newpipe::HttpResponse> token_poll_queue;
    size_t token_poll_idx = 0;
    std::string device_code_response;
    std::string refresh_response;
    std::string browse_response;
    std::vector<std::string> browse_queue;
    size_t browse_idx = 0;
    std::string last_browse_auth_header;
    std::string last_browse_body;
    std::vector<std::string> browse_bodies;

    std::optional<std::string> get(
        const std::string& url,
        const std::vector<newpipe::HttpHeader>& /*headers*/) override {
        auto it = get_responses.find(url);
        if (it != get_responses.end()) {
            return it->second;
        }
        return std::nullopt;
    }

    std::optional<std::string> post(
        const std::string& url,
        const std::string& body,
        const std::vector<newpipe::HttpHeader>& headers) override {
        if (url.find("/youtubei/v1/browse") != std::string::npos) {
            last_browse_body = body;
            browse_bodies.push_back(body);
            last_browse_auth_header.clear();
            for (const auto& h : headers) {
                if (h.name == "Authorization") {
                    last_browse_auth_header = h.value;
                }
            }
            if (browse_idx < browse_queue.size()) {
                return browse_queue[browse_idx++];
            }
            if (!browse_response.empty()) {
                return browse_response;
            }
        }
        return std::nullopt;
    }

    newpipe::HttpResponse post_raw(
        const std::string& url,
        const std::string& body,
        const std::vector<newpipe::HttpHeader>& /*headers*/) override {
        if (url.find("/device/code") != std::string::npos) {
            return {200, device_code_response, true};
        }
        if (url.find("/token") != std::string::npos) {
            if (body.find("grant_type=refresh_token") != std::string::npos) {
                return {200, refresh_response, true};
            }
            if (token_poll_idx < token_poll_queue.size()) {
                return token_poll_queue[token_poll_idx++];
            }
        }
        return {};
    }
};

}  // namespace

int main() {
    using namespace newpipe;
    namespace fs = std::filesystem;

    auto dir = fs::temp_directory_path() / ("kaitube-tvoauth-test-" + std::to_string(getpid()));
    fs::create_directories(dir);
    auto orig_cwd = fs::current_path();
    fs::current_path(dir);

    // 1. Test runtime bundle extraction with synthetic (non-real) identifiers.
    const std::string fake_id = "123456789012-synthetictestclientid0001.apps.example.com";
    const std::string fake_secret = "SyntheticSecret_TestValue_0001";
    const std::string js_bundle =
        "var x={foo:1,client_id:\"" + fake_id + "\",client_secret:\"" + fake_secret + "\"};";
    auto extracted = extract_tv_oauth_client_from_bundle(js_bundle);
    assert(extracted.has_value() && extracted->valid());
    assert(extracted->client_id == fake_id);
    assert(extracted->client_secret == fake_secret);
    assert(extracted->source == "tv_discovery");

    // Minified positional extraction strategy.
    const std::string minified = "a=[\"" + fake_id + "\",\"" + fake_secret + "\"];";
    auto extracted2 = extract_tv_oauth_client_from_bundle(minified);
    assert(extracted2.has_value() && extracted2->client_id == fake_id && extracted2->client_secret == fake_secret);

    // 2. Test full discovery -> device code -> poll (pending, slow_down, authorized, expired, denied) -> refresh.
    MockHttpClient mock;
    mock.get_responses["https://www.youtube.com/tv"] =
        "<html><script src=\"/s/tv/html5/tv-player.js\"></script></html>";
    mock.get_responses["https://www.youtube.com/s/tv/html5/tv-player.js"] = js_bundle;

    std::string err;
    auto discovered = discover_tv_oauth_client(&mock, &err);
    assert(discovered.has_value() && discovered->client_id == fake_id && err.empty());

    mock.device_code_response =
        R"({"device_code":"dev-abc","user_code":"ABCD-EFGH","verification_url":"https://www.google.com/device","interval":5,"expires_in":1800})";
    auto dc = request_tv_device_code(&mock, *discovered, &err);
    assert(dc.has_value() && dc->device_code == "dev-abc" && dc->user_code == "ABCD-EFGH");
    assert(dc->verification_url == "https://www.google.com/device");

    mock.token_poll_queue = {
        {428, R"({"error":"authorization_pending"})", true},
        {400, R"({"error":"slow_down"})", true},
        {200, R"({"access_token":"tok-initial","refresh_token":"ref-123","token_type":"Bearer","expires_in":3600})", true},
        {400, R"({"error":"expired_token"})", true},
        {403, R"({"error":"access_denied"})", true},
    };
    auto p1 = poll_tv_device_token(&mock, *dc);
    assert(p1.status == TvTokenPollStatus::PENDING);
    auto p2 = poll_tv_device_token(&mock, *dc);
    assert(p2.status == TvTokenPollStatus::SLOW_DOWN && p2.next_interval_seconds == 10);
    auto p3 = poll_tv_device_token(&mock, *dc);
    assert(p3.status == TvTokenPollStatus::AUTHORIZED);
    assert(p3.tokens.access_token == "tok-initial" && p3.tokens.refresh_token == "ref-123");
    auto p4 = poll_tv_device_token(&mock, *dc);
    assert(p4.status == TvTokenPollStatus::EXPIRED);
    auto p5 = poll_tv_device_token(&mock, *dc);
    assert(p5.status == TvTokenPollStatus::DENIED);

    // 3. Test AuthStore TV OAuth persistence, reload, and automatic refresh when near expiry.
    auto& store = AuthStore::instance();
    assert(store.clear(&err));
    assert(store.save_tv_oauth_session(p3.tokens, *discovered, "YouTube TV", &err));
    assert(store.has_session() && store.is_tv_oauth());

    assert(store.reload(&err) && store.load(&err));
    assert(store.has_session() && store.is_tv_oauth());
    assert(store.session().access_token == "tok-initial");
    assert(store.session().refresh_token == "ref-123");

    // Force near-expiry to trigger refresh_tv_access_token.
    TvOAuthTokens expiring = p3.tokens;
    expiring.expires_at = 1;  // expired in 1970
    assert(store.update_tv_oauth_tokens(expiring, &err));
    mock.refresh_response =
        R"({"access_token":"tok-refreshed","token_type":"Bearer","expires_in":3600})";
    std::string fresh_token;
    assert(store.ensure_fresh_access_token(&mock, &fresh_token, &err));
    assert(fresh_token == "tok-refreshed");
    assert(store.session().access_token == "tok-refreshed");
    assert(store.session().refresh_token == "ref-123");  // preserved when refresh response omits it

    // 4. Test custom OAuth client file fallback save/load.
    assert(save_custom_oauth_client_file(*discovered, &err));
    auto custom_loaded = load_custom_oauth_client_file();
    assert(custom_loaded.has_value() && custom_loaded->client_id == fake_id && custom_loaded->source == "custom");

    // 5. Test YouTubeCatalogService TVHTML5 browse request & tileRenderer parsing!
    mock.browse_response = R"({
      "contents": {
        "tvBrowseRenderer": {
          "content": {
            "tvSurfaceContentRenderer": {
              "content": {
                "sectionListRenderer": {
                  "contents": [{
                    "shelfRenderer": {
                      "content": {
                        "horizontalListRenderer": {
                          "items": [{
                            "tileRenderer": {
                              "contentId": "dQw4w9WgXcQ",
                              "contentType": "TILE_CONTENT_TYPE_VIDEO",
                              "header": {
                                "tileHeaderRenderer": {
                                  "thumbnail": {"thumbnails": [{"url": "//i.ytimg.com/vi/dQw4w9WgXcQ/hqdefault.jpg"}]},
                                  "thumbnailOverlays": [{
                                    "thumbnailOverlayTimeStatusRenderer": {"text": {"simpleText": "3:33"}}
                                  }]
                                }
                              },
                              "metadata": {
                                "tileMetadataRenderer": {
                                  "title": {"simpleText": "TV Test Video"},
                                  "lines": [
                                    {"lineRenderer": {"items": [{"lineItemRenderer": {"text": {"simpleText": "Test Channel"}}}]}},
                                    {"lineRenderer": {"items": [{"lineItemRenderer": {"text": {"simpleText": "1M views"}}}, {"lineItemRenderer": {"text": {"simpleText": "2 days ago"}}}]}}
                                  ]
                                }
                              },
                              "onSelectCommand": {
                                "watchEndpoint": {"videoId": "dQw4w9WgXcQ"}
                              }
                            }
                          }]
                        }
                      }
                    }
                  }]
                }
              }
            }
          }
        }
      }
    })";

    YouTubeCatalogService::invalidate_all_caches();
    YouTubeCatalogService catalog(&mock, &store);
    auto feed = catalog.get_subscriptions_feed(true);
    assert(feed.has_value());
    assert(mock.last_browse_auth_header == "Bearer tok-refreshed");
    assert(mock.last_browse_body.find("TVHTML5") != std::string::npos);
    assert(feed->items.size() == 1);
    assert(feed->items[0].id == "dQw4w9WgXcQ");
    assert(feed->items[0].title == "TV Test Video");
    assert(feed->items[0].channel_name == "Test Channel");
    assert(feed->items[0].duration_text == "3:33");

    // 6. Wave 5: Test TVHTML5 Home nextContinuationData, reloadContinuationData,
    //    sectionListContinuation pagination, force_refresh cache bypass, and clean title!
    auto make_tv_tile = [](const std::string& vid, const std::string& title) {
        return std::string(R"({"tileRenderer":{"contentId":")") + vid +
               R"(","contentType":"TILE_CONTENT_TYPE_VIDEO","header":{"tileHeaderRenderer":{"thumbnail":{"thumbnails":[{"url":"https://i.ytimg.com/vi/)" +
               vid + R"(/hqdefault.jpg"}]},"thumbnailOverlays":[{"thumbnailOverlayTimeStatusRenderer":{"text":{"simpleText":"4:20"}}}]}},"metadata":{"tileMetadataRenderer":{"title":{"simpleText":")" +
               title + R"("},"lines":[{"lineRenderer":{"items":[{"lineItemRenderer":{"text":{"simpleText":"Chan"}}}]}}]}},"onSelectCommand":{"watchEndpoint":{"videoId":")" +
               vid + R"("}}}})";
    };
    // Build 18 initial items so initial Home completes in 1 HTTP request and keeps nextContinuationData!
    std::string initial_tiles;
    for (int i = 0; i < 18; ++i) {
        if (i > 0) initial_tiles += ",";
        char vid[16];
        std::snprintf(vid, sizeof(vid), "HomeVid%04d", i);
        initial_tiles += make_tv_tile(vid, "Home Video " + std::to_string(i));
    }
    const std::string tv_home_page1 =
        R"({"contents":{"tvBrowseRenderer":{"content":{"tvSurfaceContentRenderer":{"content":{"sectionListRenderer":{"continuations":[{"nextContinuationData":{"continuation":"tv-next-tok-1"}},{"reloadContinuationData":{"continuation":"tv-reload-tok-1"}}],"contents":[{"shelfRenderer":{"content":{"horizontalListRenderer":{"items":[)" +
        initial_tiles + R"(]}}}}]}}}}}}})";
    const std::string tv_home_page2 =
        R"({"continuationContents":{"sectionListContinuation":{"continuations":[{"nextContinuationData":{"continuation":"tv-next-tok-2"}}],"contents":[{"shelfRenderer":{"content":{"horizontalListRenderer":{"items":[)" +
        make_tv_tile("NextVid0001", "Loaded More Video") + R"(]}}}}]}}})";
    const std::string tv_home_refreshed =
        R"({"continuationContents":{"sectionListContinuation":{"continuations":[{"nextContinuationData":{"continuation":"tv-after-reload-tok"}}],"contents":[{"shelfRenderer":{"content":{"horizontalListRenderer":{"items":[)" +
        make_tv_tile("FreshVid001", "Refreshed Recommendation") + R"(]}}}}]}}})";

    YouTubeCatalogService::invalidate_all_caches();
    mock.browse_queue = {tv_home_page1, tv_home_page2, tv_home_refreshed};
    mock.browse_idx = 0;
    mock.browse_bodies.clear();

    auto home1 = catalog.get_home_feed("recommended", false);
    assert(home1.has_value());
    assert(home1->items.size() == 18);
    assert(home1->continuation_token == "tv-next-tok-1");
    assert(home1->kiosk.title.find("Public") == std::string::npos);
    assert(home1->kiosk.title.find("pubblici") == std::string::npos);
    assert(home1->kiosk.title == "Recommended");

    // Non-forced call hits cache (no extra browse request).
    const size_t reqs_after_page1 = mock.browse_bodies.size();
    auto home1_cached = catalog.get_home_feed("recommended", false);
    assert(home1_cached.has_value() && mock.browse_bodies.size() == reqs_after_page1);

    // Load More continuation via TVHTML5 sectionListContinuation!
    auto more = catalog.fetch_browse_continuation(home1->continuation_token, true);
    assert(more.has_value());
    assert(more->items.size() == 1 && more->items[0].id == "NextVid0001");
    assert(more->continuation_token == "tv-next-tok-2");
    assert(mock.last_browse_body.find("tv-next-tok-1") != std::string::npos);
    assert(mock.last_browse_auth_header == "Bearer tok-refreshed");

    // Explicit Refresh (force_refresh = true) bypasses cache and uses reloadContinuationData!
    auto refreshed = catalog.get_home_feed("recommended", true);
    assert(refreshed.has_value());
    assert(!refreshed->items.empty() && refreshed->items[0].id == "FreshVid001");
    bool used_reload_token = false;
    for (const auto& b : mock.browse_bodies) {
        if (b.find("tv-reload-tok-1") != std::string::npos) {
            used_reload_token = true;
            break;
        }
    }
    assert(used_reload_token);

    assert(store.clear(&err));
    fs::current_path(orig_cwd);
    fs::remove_all(dir);
    std::cout << "TV OAuth device flow, AuthStore persistence/refresh, TVHTML5 Home pagination & force_refresh passed\n";
    return 0;
}
