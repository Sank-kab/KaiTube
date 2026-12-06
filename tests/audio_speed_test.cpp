#include "newpipe/native_player.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

void verify_speed_case(int in_rate, int in_channels, bool planar, double speed) {
    const double duration_sec = 2.0;
    const size_t total_frames = static_cast<size_t>(in_rate * duration_sec);
    std::vector<float> input(total_frames * static_cast<size_t>(in_channels));
    for (size_t i = 0; i < total_frames; ++i) {
        const float sample = 0.5f * static_cast<float>(std::sin(2.0 * kPi * 440.0 * static_cast<double>(i) / in_rate));
        for (int c = 0; c < in_channels; ++c) {
            input[i * static_cast<size_t>(in_channels) + static_cast<size_t>(c)] = sample;
        }
    }

    std::vector<int16_t> out;
    std::string error;
    const bool ok = newpipe::process_audio_speed_test_pcm(
        input.data(), total_frames, in_rate, in_channels, 1024, speed, out, error, planar);
    if (!ok) {
        std::cerr << "FAIL rate=" << in_rate << " ch=" << in_channels
                  << " planar=" << planar << " speed=" << speed
                  << " err=" << error << "\n";
    }
    assert(ok && error.empty());
    assert(!out.empty() && (out.size() % 2) == 0);

    const size_t out_frames = out.size() / 2;
    const double expected_frames = (duration_sec / speed) * 48000.0;
    const double rel_dur_err = std::abs(static_cast<double>(out_frames) - expected_frames) / expected_frames;
    assert(rel_dur_err < 0.05);

    // Measure steady-state interior (skip first/last 10% filter warmup/tail).
    const size_t start = out_frames / 10;
    const size_t end = out_frames - out_frames / 10;
    assert(end > start + 1000);

    double sum_sq_l = 0.0, sum_sq_r = 0.0;
    int peak = 0;
    int max_jump = 0;
    for (size_t i = start; i < end; ++i) {
        const int l = out[i * 2];
        const int r = out[i * 2 + 1];
        peak = std::max(peak, std::max(std::abs(l), std::abs(r)));
        sum_sq_l += static_cast<double>(l) * l;
        sum_sq_r += static_cast<double>(r) * r;
        if (i > start) {
            const int prev_l = out[(i - 1) * 2];
            const int prev_r = out[(i - 1) * 2 + 1];
            max_jump = std::max(max_jump, std::max(std::abs(l - prev_l), std::abs(r - prev_r)));
        }
    }
    const double count = static_cast<double>(end - start);
    const double rms_l = std::sqrt(sum_sq_l / count);
    const double rms_r = std::sqrt(sum_sq_r / count);

    // Expected 0.5 full-scale 440Hz sine:
    // - Stereo input: peak ~16384, RMS ~11585
    // - Mono -> stereo upmix applies -3 dB (1/sqrt(2)) pan law: peak ~11585, RMS ~8192
    const int min_peak = (in_channels == 1) ? 9500 : 13000;
    const double min_rms = (in_channels == 1) ? 6500.0 : 9000.0;
    if (peak < min_peak || peak > 22000 || rms_l < min_rms || rms_l > 15000.0 || max_jump >= 3500) {
        std::cerr << "FAIL rate=" << in_rate << " ch=" << in_channels
                  << " planar=" << planar << " speed=" << speed
                  << " peak=" << peak << " rms_l=" << rms_l << " rms_r=" << rms_r
                  << " max_jump=" << max_jump << "\n";
    }
    assert(peak >= min_peak && peak <= 22000);
    assert(rms_l >= min_rms && rms_l <= 15000.0);
    assert(std::abs(rms_l - rms_r) / rms_l < 0.05);
    assert(max_jump < 3500);
}

}  // namespace

int main() {
    for (double speed : {0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0}) {
        verify_speed_case(48000, 2, true, speed);   // 48kHz stereo planar fltp (AAC/Opus typical)
        verify_speed_case(44100, 2, true, speed);   // 44.1kHz stereo planar fltp (AAC music)
        verify_speed_case(44100, 1, false, speed);  // 44.1kHz mono packed flt
    }
    std::cout << "Audio speed pipeline (440Hz sine across 0.5x..2.0x, 21 cases) passed\n";
    return 0;
}
