// Exercise the production HLS selector, codec ranking, /live/ IDs, and caption parsing.
#include "../src/common/youtube_resolver.cpp"
#include <cassert>
#include <iostream>
int main() {
 using namespace newpipe;
 const std::string manifest=R"(#EXTM3U
#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=8000000,BANDWIDTH=9000000,RESOLUTION=3840x2160,CODECS="hvc1.1",AUDIO="a"
4k-hevc.m3u8
#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=7000000,BANDWIDTH=8500000,RESOLUTION=3840x2160,CODECS="vp09.00.51.08",AUDIO="a"
4k-vp9.m3u8
#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=6000000,BANDWIDTH=7500000,RESOLUTION=2560x1440,CODECS="av01.0.09M.08",AUDIO="a"
1440-av1.m3u8
#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=1800000,BANDWIDTH=2000000,RESOLUTION=1280x720,CODECS="vp09.00.31.08",AUDIO="a"
720-vp9.m3u8
#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=1700000,BANDWIDTH=2100000,RESOLUTION=1280x720,CODECS="avc1.64001f",AUDIO="a"
720-avc.m3u8
#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=900000,BANDWIDTH=1000000,RESOLUTION=640x360,CODECS="avc1.64001e",AUDIO="a"
360.m3u8
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="a",NAME="English",LANGUAGE="en",URI="dub.m3u8"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="a",NAME="Italian original",LANGUAGE="it",URI="original.m3u8"
)";
 // Word-boundary attribute extraction: BANDWIDTH must not match AVERAGE-BANDWIDTH.
 assert(extract_int_attribute(
     "#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=1700000,BANDWIDTH=2100000,RESOLUTION=1280x720",
     "BANDWIDTH") == 2100000);
 // <= 1080p prefers H.264 over VP9 at the same height, and original audio over AI dub.
 auto result=pick_preferred_hls_playback("https://example.com/master.m3u8",manifest,720,"en");
 assert(result&&result->selected_height==720&&result->video_codec=="avc1"&&result->video_url=="https://example.com/720-avc.m3u8");
 assert(result->bitrate==2100000);
 assert(result->audio_url=="https://example.com/original.m3u8");
 // 1080p target falls back to best under (720p AVC).
 result=pick_preferred_hls_playback("https://example.com/master.m3u8",manifest,1080,"en");
 assert(result&&result->selected_height==720&&result->video_codec=="avc1");
 // 1440p picks AV1; 2160p picks VP9 (and skips unsupported hvc1).
 result=pick_preferred_hls_playback("https://example.com/master.m3u8",manifest,1440,"en");
 assert(result&&result->selected_height==1440&&result->video_codec=="av01"&&result->video_url=="https://example.com/1440-av1.m3u8");
 result=pick_preferred_hls_playback("https://example.com/master.m3u8",manifest,2160,"en");
 assert(result&&result->selected_height==2160&&result->video_codec=="vp09"&&result->video_url=="https://example.com/4k-vp9.m3u8");
 // App language preference when no "original" track is marked.
 const std::string lang_manifest=R"(#EXTM3U
#EXT-X-STREAM-INF:BANDWIDTH=2000000,RESOLUTION=1280x720,CODECS="avc1.64001f",AUDIO="g"
720.m3u8
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="g",NAME="English",LANGUAGE="en",DEFAULT=YES,URI="en.m3u8"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="g",NAME="Italian",LANGUAGE="it",URI="it.m3u8"
)";
 result=pick_preferred_hls_playback("https://example.com/master.m3u8",lang_manifest,720,"it");
 assert(result&&result->audio_url=="https://example.com/it.m3u8"&&result->audio_language=="it");
 // Video ID extraction including /live/<id>.
 assert(YouTubeResolver::extract_video_id("https://www.youtube.com/watch?v=dQw4w9WgXcQ") == "dQw4w9WgXcQ");
 assert(YouTubeResolver::extract_video_id("https://youtu.be/dQw4w9WgXcQ?t=10") == "dQw4w9WgXcQ");
 assert(YouTubeResolver::extract_video_id("https://www.youtube.com/shorts/abcDEF12345") == "abcDEF12345");
 assert(YouTubeResolver::extract_video_id("https://www.youtube.com/live/LiveId12345?feature=share") == "LiveId12345");
 // Caption track label extraction for both simpleText and runs.
 json cap_root = json::parse(R"({"captions":{"playerCaptionsTracklistRenderer":{"captionTracks":[
   {"baseUrl":"https://ex/c1","languageCode":"en","name":{"simpleText":"English"}},
   {"baseUrl":"https://ex/c2","languageCode":"it","kind":"asr","name":{"runs":[{"text":"Italiano"}]}}
 ]}}})");
 std::vector<CaptionTrack> tracks;
 extract_caption_tracks(cap_root, tracks);
 assert(tracks.size() == 2);
 assert(tracks[0].label == "English" && !tracks[0].automatic);
 assert(tracks[1].label == "Italiano (auto)" && tracks[1].automatic);
 // Wave 7: portrait & ultrawide effective quality height classification.
 assert(effective_quality_height(1080, 1920) == 1080);
 assert(effective_quality_height(2160, 3840) == 2160);
 assert(effective_quality_height(3840, 1600) == 2160);
 assert(effective_quality_height(1920, 1080) == 1080);
 const std::string portrait_manifest = R"(#EXTM3U
#EXT-X-STREAM-INF:BANDWIDTH=4000000,RESOLUTION=1080x1920,CODECS="avc1.640028",AUDIO="a"
portrait-1080.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=2000000,RESOLUTION=720x1280,CODECS="avc1.64001f",AUDIO="a"
portrait-720.m3u8
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="a",NAME="English",LANGUAGE="en",DEFAULT=YES,URI="a.m3u8"
)";
 result = pick_preferred_hls_playback("https://example.com/p.m3u8", portrait_manifest, 1080, "en");
 assert(result && result->selected_height == 1080 && result->video_url == "https://example.com/portrait-1080.m3u8");
 // Wave 7: resolved_stream_cache + YouTubeResolver::invalidate_cache().
 {
   ResolvedPlayback cached;
   cached.stream_url = "https://example.com/cached-1080.m3u8";
   cached.selected_height = 1080;
   cached.quality_label = "1080p H.264 HLS";
   store_cached_resolved_playback("vid#1#1080#auto#0", cached);
   assert(get_cached_resolved_playback("vid#1#1080#auto#0").has_value());
   YouTubeResolver::invalidate_cache();
   assert(!get_cached_resolved_playback("vid#1#1080#auto#0").has_value());
 }
 std::cout<<"HLS resolution/VP9/AV1/audio selection, portrait/ultrawide heights, cache invalidation, /live/ IDs, and captions tests passed\n";
}
