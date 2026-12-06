#include "newpipe/captions.hpp"
#include "nlohmann/json.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h>
int main() {
  using namespace newpipe;
  assert(caption_url_with_format(
             "https://example.com/api?v=1&fmt=srv3&lang=it&fmt=xml", "json3") ==
         "https://example.com/api?v=1&lang=it&fmt=json3");
  assert(caption_url_with_format("https://example.com/api", "vtt") ==
         "https://example.com/api?fmt=vtt");
  auto cues = parse_captions(
      R"({"events":[{"tStartMs":2000,"dDurationMs":1000,"segs":[{"utf8":"due"}]},{"tStartMs":500,"dDurationMs":1000,"segs":[{"utf8":"ciao "},{"utf8":"mondo"}]}]})");
  assert(cues.size() == 2 && caption_at(cues, .49).empty());
  assert(caption_at(cues, .5) == "ciao mondo");
  assert(caption_at(cues, 1.5).empty());
  assert(caption_at(cues, 2.2) == "due");
  cues = parse_captions(
      "WEBVTT\n\n00:01.200 --> 00:02.300\n<b>ciao</b>\nmondo\n\n00:00:03,000 "
      "--> 00:00:04,000\naltro\n\n00:00:05.000 --> 00:00:06.000\n   \t  \n\n"
      "00:00:07.000 --> 00:00:09.000\n<c.colorE5E5E5>tag</c> <00:00:07.500>strip\n");
  assert(cues.size() == 3 && caption_at(cues, 1.3) == "ciao\nmondo" &&
         caption_at(cues, 3.5) == "altro" &&
         caption_at(cues, 5.5).empty() &&
         caption_at(cues, 7.5) == "tag strip");
  // Overlapping YouTube ASR cues: progressive rolling prefix + independent simultaneous lines.
  auto asr = parse_captions(R"({"events":[
    {"tStartMs":1000,"dDurationMs":4000,"segs":[{"utf8":"hello"}]},
    {"tStartMs":1500,"dDurationMs":3500,"segs":[{"utf8":"hello world"}]},
    {"tStartMs":2000,"dDurationMs":3000,"segs":[{"utf8":"second line"}]},
    {"tStartMs":2500,"dDurationMs":1000,"segs":[{"utf8":"   "}]}
  ]})");
  assert(asr.size() == 3);
  assert(caption_at(asr, 1.2) == "hello");
  assert(caption_at(asr, 1.7) == "hello world");
  assert(caption_at(asr, 2.5) == "hello world\nsecond line");
  assert(caption_at(asr, 5.1).empty());
  std::cout << "Caption parsing, VTT tags, overlapping ASR cues and format selection passed\n";
}
