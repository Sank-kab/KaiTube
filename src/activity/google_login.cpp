// SPDX-License-Identifier: GPL-3.0-or-later
#include "activity/google_login.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <borealis.hpp>

#include "newpipe/auth_store.hpp"
#include "newpipe/http_client.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/log.hpp"
#include "newpipe/runtime.hpp"
#include "newpipe/tv_oauth.hpp"
#include "newpipe/ui_job.hpp"
#include "newpipe/ui_text.hpp"
#include "newpipe/youtube_catalog_service.hpp"
#include "view/svg_image.hpp"
#include "view/tab_focus.hpp"

namespace {

// ---------------------------------------------------------------------------
// Compact ISO/IEC 18004 QR Code encoder (Byte mode, ECC Level M, Versions 1-10)
// Pure C++ with zero external dependencies; renders crisp modules via NanoVG.
// ---------------------------------------------------------------------------
struct QrMatrix {
    int size = 0;
    std::vector<uint8_t> modules;  // 1 = dark, 0 = light

    bool get(int x, int y) const {
        if (x < 0 || y < 0 || x >= size || y >= size) return false;
        return modules[static_cast<size_t>(y * size + x)] != 0;
    }
};

namespace qr {

struct VersionSpec {
    int version;
    int total_cw;
    int ec_cw_per_block;
    int g1_blocks;
    int g1_data_cw;
    int g2_blocks;
    int g2_data_cw;
    int align_count;
    int align_pos[3];
};

// ECC Level M table for Versions 1..10 (ISO/IEC 18004 Table 9 & Annex E)
constexpr VersionSpec kSpecs[] = {
    { 1,  26, 10, 1, 16, 0,  0, 0, { 0,  0,  0}},
    { 2,  44, 16, 1, 28, 0,  0, 2, { 6, 18,  0}},
    { 3,  70, 26, 1, 44, 0,  0, 2, { 6, 22,  0}},
    { 4, 100, 18, 2, 32, 0,  0, 2, { 6, 26,  0}},
    { 5, 134, 24, 2, 43, 0,  0, 2, { 6, 30,  0}},
    { 6, 172, 16, 4, 27, 0,  0, 2, { 6, 34,  0}},
    { 7, 196, 18, 4, 31, 0,  0, 3, { 6, 22, 38}},
    { 8, 242, 22, 2, 38, 2, 39, 3, { 6, 24, 42}},
    { 9, 292, 22, 3, 36, 2, 37, 3, { 6, 26, 46}},
    {10, 346, 26, 4, 43, 1, 44, 3, { 6, 28, 50}},
};

uint8_t gf_mul(uint8_t a, uint8_t b) {
    uint8_t res = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1) res ^= a;
        const bool hi = (a & 0x80) != 0;
        a = static_cast<uint8_t>(a << 1);
        if (hi) a ^= 0x1D;
        b >>= 1;
    }
    return res;
}

std::vector<uint8_t> rs_generator(int degree) {
    std::vector<uint8_t> poly(static_cast<size_t>(degree), 0);
    poly.back() = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            poly[static_cast<size_t>(j)] = gf_mul(poly[static_cast<size_t>(j)], root);
            if (j + 1 < degree) {
                poly[static_cast<size_t>(j)] ^= poly[static_cast<size_t>(j + 1)];
            }
        }
        root = gf_mul(root, 2);
    }
    return poly;
}

std::vector<uint8_t> rs_remainder(const uint8_t* data, size_t len, const std::vector<uint8_t>& gen) {
    std::vector<uint8_t> rem(gen.size(), 0);
    for (size_t i = 0; i < len; ++i) {
        const uint8_t factor = static_cast<uint8_t>(data[i] ^ rem[0]);
        std::memmove(rem.data(), rem.data() + 1, rem.size() - 1);
        rem.back() = 0;
        for (size_t j = 0; j < gen.size(); ++j) {
            rem[j] ^= gf_mul(gen[j], factor);
        }
    }
    return rem;
}

void append_bits(std::vector<uint8_t>& bits, uint32_t value, int count) {
    for (int i = count - 1; i >= 0; --i) {
        bits.push_back(static_cast<uint8_t>((value >> i) & 1U));
    }
}

bool mask_predicate(int mask, int r, int c) {
    switch (mask) {
        case 0: return ((r + c) % 2) == 0;
        case 1: return (r % 2) == 0;
        case 2: return (c % 3) == 0;
        case 3: return ((r + c) % 3) == 0;
        case 4: return (((r / 2) + (c / 3)) % 2) == 0;
        case 5: return ((r * c) % 2 + (r * c) % 3) == 0;
        case 6: return ((((r * c) % 2) + ((r * c) % 3)) % 2) == 0;
        case 7: return ((((r + c) % 2) + ((r * c) % 3)) % 2) == 0;
        default: return false;
    }
}

uint32_t format_bits_for_mask(int mask) {
    // ECC Level M = 00
    const uint32_t data = static_cast<uint32_t>(mask & 7);
    uint32_t rem = data;
    for (int i = 0; i < 10; ++i) {
        rem = (rem << 1) ^ ((rem >> 9) * 0x537U);
    }
    return ((data << 10) | rem) ^ 0x5412U;
}

uint32_t version_bits(int version) {
    uint32_t rem = static_cast<uint32_t>(version);
    for (int i = 0; i < 12; ++i) {
        rem = (rem << 1) ^ ((rem >> 11) * 0x1F25U);
    }
    return (static_cast<uint32_t>(version) << 12) | rem;
}

int penalty_score(const std::vector<uint8_t>& m, int sz) {
    auto at = [&](int r, int c) { return m[static_cast<size_t>(r * sz + c)] != 0; };
    int score = 0;
    // Rule 1: 5+ consecutive same-color modules in row/col
    for (int r = 0; r < sz; ++r) {
        int run = 1;
        for (int c = 1; c < sz; ++c) {
            if (at(r, c) == at(r, c - 1)) {
                ++run;
                if (run == 5) score += 3;
                else if (run > 5) score += 1;
            } else {
                run = 1;
            }
        }
    }
    for (int c = 0; c < sz; ++c) {
        int run = 1;
        for (int r = 1; r < sz; ++r) {
            if (at(r, c) == at(r - 1, c)) {
                ++run;
                if (run == 5) score += 3;
                else if (run > 5) score += 1;
            } else {
                run = 1;
            }
        }
    }
    // Rule 2: 2x2 blocks
    for (int r = 0; r + 1 < sz; ++r) {
        for (int c = 0; c + 1 < sz; ++c) {
            const bool v = at(r, c);
            if (v == at(r, c + 1) && v == at(r + 1, c) && v == at(r + 1, c + 1)) {
                score += 3;
            }
        }
    }
    // Rule 4: dark ratio balance
    int dark = 0;
    for (uint8_t v : m) dark += (v != 0);
    const int total = sz * sz;
    const int diff = std::abs(dark * 20 - total * 10);
    score += (diff / total) * 10;
    return score;
}

QrMatrix encode(const std::string& text) {
    const VersionSpec* spec = nullptr;
    for (const auto& candidate : kSpecs) {
        const int data_cw =
            candidate.g1_blocks * candidate.g1_data_cw +
            candidate.g2_blocks * candidate.g2_data_cw;
        const int count_bits = candidate.version >= 10 ? 16 : 8;
        const size_t needed_bits = 4 + static_cast<size_t>(count_bits) + text.size() * 8;
        if (needed_bits <= static_cast<size_t>(data_cw) * 8) {
            spec = &candidate;
            break;
        }
    }
    if (!spec) {
        return {};
    }

    const int version = spec->version;
    const int sz = version * 4 + 17;
    const int total_data_cw =
        spec->g1_blocks * spec->g1_data_cw + spec->g2_blocks * spec->g2_data_cw;

    std::vector<uint8_t> bits;
    bits.reserve(static_cast<size_t>(total_data_cw) * 8);
    append_bits(bits, 0x4U, 4);  // Byte mode
    append_bits(bits, static_cast<uint32_t>(text.size()), version >= 10 ? 16 : 8);
    for (unsigned char ch : text) {
        append_bits(bits, ch, 8);
    }
    const size_t cap_bits = static_cast<size_t>(total_data_cw) * 8;
    const size_t term = std::min<size_t>(4, cap_bits - bits.size());
    append_bits(bits, 0, static_cast<int>(term));
    while (bits.size() % 8 != 0) {
        bits.push_back(0);
    }

    std::vector<uint8_t> data_cw;
    data_cw.reserve(static_cast<size_t>(total_data_cw));
    for (size_t i = 0; i < bits.size(); i += 8) {
        uint8_t b = 0;
        for (int j = 0; j < 8; ++j) {
            b = static_cast<uint8_t>((b << 1) | bits[i + static_cast<size_t>(j)]);
        }
        data_cw.push_back(b);
    }
    static constexpr uint8_t kPad[2] = {0xEC, 0x11};
    int pad_idx = 0;
    while (static_cast<int>(data_cw.size()) < total_data_cw) {
        data_cw.push_back(kPad[pad_idx & 1]);
        ++pad_idx;
    }

    const auto gen = rs_generator(spec->ec_cw_per_block);
    std::vector<std::vector<uint8_t>> data_blocks;
    std::vector<std::vector<uint8_t>> ec_blocks;
    size_t offset = 0;
    auto push_blocks = [&](int count, int len) {
        for (int i = 0; i < count; ++i) {
            std::vector<uint8_t> blk(data_cw.begin() + static_cast<ptrdiff_t>(offset),
                                     data_cw.begin() + static_cast<ptrdiff_t>(offset + static_cast<size_t>(len)));
            offset += static_cast<size_t>(len);
            ec_blocks.push_back(rs_remainder(blk.data(), blk.size(), gen));
            data_blocks.push_back(std::move(blk));
        }
    };
    push_blocks(spec->g1_blocks, spec->g1_data_cw);
    push_blocks(spec->g2_blocks, spec->g2_data_cw);

    std::vector<uint8_t> interleaved;
    interleaved.reserve(static_cast<size_t>(spec->total_cw));
    const int max_data_len = std::max(spec->g1_data_cw, spec->g2_data_cw);
    for (int col = 0; col < max_data_len; ++col) {
        for (const auto& blk : data_blocks) {
            if (col < static_cast<int>(blk.size())) {
                interleaved.push_back(blk[static_cast<size_t>(col)]);
            }
        }
    }
    for (int col = 0; col < spec->ec_cw_per_block; ++col) {
        for (const auto& ec : ec_blocks) {
            interleaved.push_back(ec[static_cast<size_t>(col)]);
        }
    }

    std::vector<uint8_t> base(static_cast<size_t>(sz * sz), 0);
    std::vector<uint8_t> is_func(static_cast<size_t>(sz * sz), 0);

    auto set_func = [&](int r, int c, bool dark) {
        if (r < 0 || c < 0 || r >= sz || c >= sz) return;
        base[static_cast<size_t>(r * sz + c)] = dark ? 1 : 0;
        is_func[static_cast<size_t>(r * sz + c)] = 1;
    };

    // Timing patterns
    for (int i = 0; i < sz; ++i) {
        set_func(6, i, (i % 2) == 0);
        set_func(i, 6, (i % 2) == 0);
    }

    // Finder patterns + separators
    auto draw_finder = [&](int top, int left) {
        for (int dr = -1; dr <= 7; ++dr) {
            for (int dc = -1; dc <= 7; ++dc) {
                const int r = top + dr;
                const int c = left + dc;
                if (r < 0 || c < 0 || r >= sz || c >= sz) continue;
                const int dist = std::max(std::abs(dr - 3), std::abs(dc - 3));
                const bool dark = (dist != 2 && dist != 4);
                set_func(r, c, dark);
            }
        }
    };
    draw_finder(0, 0);
    draw_finder(0, sz - 7);
    draw_finder(sz - 7, 0);

    // Alignment patterns
    for (int i = 0; i < spec->align_count; ++i) {
        for (int j = 0; j < spec->align_count; ++j) {
            if ((i == 0 && j == 0) ||
                (i == 0 && j == spec->align_count - 1) ||
                (i == spec->align_count - 1 && j == 0)) {
                continue;
            }
            const int cr = spec->align_pos[i];
            const int cc = spec->align_pos[j];
            for (int dr = -2; dr <= 2; ++dr) {
                for (int dc = -2; dc <= 2; ++dc) {
                    const int dist = std::max(std::abs(dr), std::abs(dc));
                    set_func(cr + dr, cc + dc, dist != 1);
                }
            }
        }
    }

    // Reserve format info & dark module
    auto draw_format = [&](std::vector<uint8_t>& grid, int mask) {
        const uint32_t fb = format_bits_for_mask(mask);
        auto put = [&](int r, int c, bool dark) {
            grid[static_cast<size_t>(r * sz + c)] = dark ? 1 : 0;
            is_func[static_cast<size_t>(r * sz + c)] = 1;
        };
        for (int i = 0; i <= 5; ++i) put(8, i, ((fb >> (14 - i)) & 1U) != 0);
        put(8, 7, ((fb >> 8) & 1U) != 0);
        put(8, 8, ((fb >> 7) & 1U) != 0);
        put(7, 8, ((fb >> 6) & 1U) != 0);
        for (int i = 9; i < 15; ++i) put(14 - i, 8, ((fb >> (14 - i)) & 1U) != 0);

        for (int i = 0; i < 8; ++i) put(8, sz - 1 - i, ((fb >> i) & 1U) != 0);
        for (int i = 8; i < 15; ++i) put(sz - 15 + i, 8, ((fb >> i) & 1U) != 0);
        put(sz - 8, 8, true);  // Dark module
    };
    draw_format(base, 0);

    // Version info for Version >= 7
    if (version >= 7) {
        const uint32_t vb = version_bits(version);
        for (int i = 0; i < 18; ++i) {
            const bool dark = ((vb >> i) & 1U) != 0;
            const int a = sz - 11 + (i % 3);
            const int b = i / 3;
            set_func(a, b, dark);
            set_func(b, a, dark);
        }
    }

    // Place data + EC bits in zigzag columns
    size_t bit_idx = 0;
    const size_t total_bits = interleaved.size() * 8;
    for (int right = sz - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        const bool upward = (((right + 1) & 2) == 0);
        for (int vert = 0; vert < sz; ++vert) {
            const int r = upward ? (sz - 1 - vert) : vert;
            for (int j = 0; j < 2; ++j) {
                const int c = right - j;
                if (is_func[static_cast<size_t>(r * sz + c)]) continue;
                bool dark = false;
                if (bit_idx < total_bits) {
                    const uint8_t byte = interleaved[bit_idx >> 3];
                    dark = ((byte >> (7 - (bit_idx & 7))) & 1U) != 0;
                    ++bit_idx;
                }
                base[static_cast<size_t>(r * sz + c)] = dark ? 1 : 0;
            }
        }
    }

    // Pick best mask (0..7)
    int best_mask = 0;
    int best_penalty = 1 << 30;
    std::vector<uint8_t> best_grid;
    for (int mask = 0; mask < 8; ++mask) {
        std::vector<uint8_t> candidate = base;
        for (int r = 0; r < sz; ++r) {
            for (int c = 0; c < sz; ++c) {
                const size_t idx = static_cast<size_t>(r * sz + c);
                if (!is_func[idx] && mask_predicate(mask, r, c)) {
                    candidate[idx] ^= 1;
                }
            }
        }
        draw_format(candidate, mask);
        const int score = penalty_score(candidate, sz);
        if (score < best_penalty) {
            best_penalty = score;
            best_mask = mask;
            best_grid = std::move(candidate);
        }
    }
    (void)best_mask;

    QrMatrix out;
    out.size = sz;
    out.modules = std::move(best_grid);
    return out;
}

}  // namespace qr

class QrCodeView : public brls::View {
public:
    QrCodeView() {
        this->setDimensions(236, 236);
        this->setCornerRadius(14);
    }

    void setData(const std::string& text) {
        matrix_ = text.empty() ? QrMatrix{} : qr::encode(text);
        this->invalidate();
    }

    void draw(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        brls::Style,
        brls::FrameContext*) override {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, y, width, height, 14.0f);
        nvgFillColor(vg, nvgRGB(255, 255, 255));
        nvgFill(vg);

        if (matrix_.size <= 0) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x + 22, y + 22, width - 44, height - 44, 8.0f);
            nvgFillColor(vg, nvgRGB(232, 236, 244));
            nvgFill(vg);
            return;
        }

        const int quiet = 3;
        const int total_cells = matrix_.size + quiet * 2;
        const float side = std::min(width, height);
        const float cell = std::floor(side / static_cast<float>(total_cells));
        const float qr_px = cell * static_cast<float>(total_cells);
        const float ox = x + std::floor((width - qr_px) * 0.5f) + cell * static_cast<float>(quiet);
        const float oy = y + std::floor((height - qr_px) * 0.5f) + cell * static_cast<float>(quiet);

        nvgFillColor(vg, nvgRGB(10, 15, 26));
        nvgBeginPath(vg);
        for (int r = 0; r < matrix_.size; ++r) {
            for (int c = 0; c < matrix_.size; ++c) {
                if (matrix_.get(c, r)) {
                    nvgRect(
                        vg,
                        ox + static_cast<float>(c) * cell,
                        oy + static_cast<float>(r) * cell,
                        cell,
                        cell);
                }
            }
        }
        nvgFill(vg);
    }

private:
    QrMatrix matrix_;
};

void finish_session_change(const std::function<void()>& on_changed, const std::string& notice) {
    newpipe::YouTubeCatalogService::invalidate_all_caches();
    newpipe::invalidate_ui_caches();
    newpipe::restore_video_focus = false;
    newpipe::restore_activity = {};
    if (on_changed) {
        on_changed();
    }
    if (!notice.empty()) {
        brls::Application::notify(notice);
    }
    newpipe::ui_reload = true;
}

void prompt_delete_sd_import_file(const std::function<void()>& on_changed) {
    const std::string import_path = newpipe::default_auth_import_path();
    auto* confirm = new brls::Dialog(
        newpipe::ui("Cookie importati correttamente! Vuoi eliminare il file temporaneo dalla SD per sicurezza?") +
        "\n\n" + import_path);
    confirm->addButton(newpipe::ui("Elimina"), [import_path, on_changed]() {
        std::remove(import_path.c_str());
        finish_session_change(
            on_changed,
            newpipe::ui("Cookie importati e file SD rimosso. Aggiornamento in corso..."));
    });
    confirm->addButton(newpipe::ui("Mantieni"), [on_changed]() {
        finish_session_change(
            on_changed,
            newpipe::ui("Cookie importati. Aggiornamento in corso..."));
    });
    confirm->setCancelable(false);
    confirm->open();
}

std::string build_qr_url(const newpipe::TvDeviceCode& code) {
    if (code.verification_url.empty()) {
        return {};
    }
    if (code.user_code.empty()) {
        return code.verification_url;
    }
    const char sep = code.verification_url.find('?') == std::string::npos ? '?' : '&';
    return code.verification_url + sep + "user_code=" + code.user_code;
}

class TvLoginActivity : public brls::Activity {
public:
    explicit TvLoginActivity(std::function<void()> on_changed)
        : on_changed_(std::move(on_changed)) {}

    ~TvLoginActivity() override {
        stopWorker();
    }

    brls::View* createContentView() override {
        brls::Theme theme = brls::Application::getTheme();

        auto* root = new brls::Box(brls::Axis::COLUMN);
        root->setWidthPercentage(100);
        root->setHeightPercentage(100);
        root->setBackgroundColor(theme["color/newpipe_bg"]);
        root->setAlignItems(brls::AlignItems::CENTER);
        root->setJustifyContent(brls::JustifyContent::CENTER);
        root->setPadding(24, 36, 24, 36);

        auto* card = new brls::Box(brls::Axis::COLUMN);
        card->setWidth(960);
        card->setClipsToBounds(true);
        card->setCornerRadius(18);
        card->setBackgroundColor(theme["color/newpipe_card"]);
        card->setBorderColor(theme["color/newpipe_border"]);
        card->setBorderThickness(1.0f);
        card->setPadding(28, 32, 28, 32);

        // Header row
        auto* header = new brls::Box(brls::Axis::ROW);
        header->setAlignItems(brls::AlignItems::CENTER);
        header->setMarginBottom(22);

        auto* badge = new brls::Box(brls::Axis::ROW);
        badge->setCornerRadius(8);
        badge->setPadding(6, 8, 6, 8);
        badge->setMarginRight(12);
        badge->setBackgroundColor(theme["color/newpipe"]);
        auto* playIcon = new SVGImage();
        playIcon->setDimensions(18, 18);
        playIcon->setImageFromSVGRes("svg/play_badge.svg");
        badge->addView(playIcon);
        header->addView(badge);

        auto* title = new brls::Label();
        title->setText(newpipe::ui("Accedi con YouTube TV (QR / Codice)"));
        title->setFontSize(26);
        title->setTextColor(theme["color/newpipe_text"]);
        header->addView(title);
        card->addView(header);

        // Main row: QR left + instructions/code right
        auto* body = new brls::Box(brls::Axis::ROW);
        body->setAlignItems(brls::AlignItems::CENTER);
        body->setMarginBottom(22);

        qrView_ = new QrCodeView();
        qrView_->setMarginRight(30);
        body->addView(qrView_);

        auto* infoCol = new brls::Box(brls::Axis::COLUMN);
        infoCol->setGrow(1.0f);

        auto* step1 = new brls::Label();
        step1->setText(newpipe::ui("1. Inquadra il QR code oppure visita dal telefono/PC:"));
        step1->setFontSize(16);
        step1->setTextColor(theme["color/newpipe_text_muted"]);
        step1->setMarginBottom(6);
        infoCol->addView(step1);

        urlLabel_ = new brls::Label();
        urlLabel_->setText("https://www.google.com/device");
        urlLabel_->setFontSize(22);
        urlLabel_->setTextColor(theme["color/newpipe"]);
        urlLabel_->setMarginBottom(16);
        infoCol->addView(urlLabel_);

        auto* step2 = new brls::Label();
        step2->setText(newpipe::ui("2. Inserisci questo codice di attivazione:"));
        step2->setFontSize(16);
        step2->setTextColor(theme["color/newpipe_text_muted"]);
        step2->setMarginBottom(8);
        infoCol->addView(step2);

        auto* codeBox = new brls::Box(brls::Axis::ROW);
        codeBox->setCornerRadius(12);
        codeBox->setBackgroundColor(theme["color/newpipe_bg"]);
        codeBox->setBorderColor(theme["color/newpipe_border"]);
        codeBox->setBorderThickness(1.0f);
        codeBox->setPadding(12, 22, 12, 22);
        codeBox->setMarginBottom(16);
        codeBox->setJustifyContent(brls::JustifyContent::CENTER);

        codeLabel_ = new brls::Label();
        codeLabel_->setText("---- - ----");
        codeLabel_->setFontSize(34);
        codeLabel_->setTextColor(theme["color/newpipe_text"]);
        codeBox->addView(codeLabel_);
        infoCol->addView(codeBox);

        statusLabel_ = new brls::Label();
        statusLabel_->setText(newpipe::ui("Richiesta codice YouTube TV in corso..."));
        statusLabel_->setFontSize(16);
        statusLabel_->setLineHeight(1.4f);
        statusLabel_->setTextColor(theme["color/newpipe_text_body"]);
        infoCol->addView(statusLabel_);

        body->addView(infoCol);
        card->addView(body);

        // Action buttons row
        auto* btnRow = new brls::Box(brls::Axis::ROW);
        btnRow->setAlignItems(brls::AlignItems::CENTER);
        btnRow->setJustifyContent(brls::JustifyContent::FLEX_START);
        btnRow->setClipsToBounds(true);

        retryButton_ = new brls::Button();
        retryButton_->setStyle(&brls::BUTTONSTYLE_PRIMARY);
        retryButton_->setText(newpipe::ui("Nuovo codice"));
        retryButton_->setFontSize(17);
        retryButton_->setPadding(8, 18, 8, 18);
        retryButton_->setHeight(44);
        retryButton_->setMarginRight(12);
        retryButton_->setClipsToBounds(true);
        retryButton_->registerClickAction([this](brls::View*) {
            startDeviceLoginFlow();
            return true;
        });
        btnRow->addView(retryButton_);

        customCredsButton_ = new brls::Button();
        customCredsButton_->setStyle(&brls::BUTTONSTYLE_DEFAULT);
        customCredsButton_->setText(newpipe::ui("Credenziali OAuth"));
        customCredsButton_->setFontSize(17);
        customCredsButton_->setPadding(8, 18, 8, 18);
        customCredsButton_->setHeight(44);
        customCredsButton_->setMarginRight(12);
        customCredsButton_->setClipsToBounds(true);
        customCredsButton_->registerClickAction([this](brls::View*) {
            openCustomCredentialsFlow();
            return true;
        });
        btnRow->addView(customCredsButton_);

        cancelButton_ = new brls::Button();
        cancelButton_->setStyle(&brls::BUTTONSTYLE_BORDERED);
        cancelButton_->setText(newpipe::ui("Annulla"));
        cancelButton_->setFontSize(17);
        cancelButton_->setPadding(8, 18, 8, 18);
        cancelButton_->setHeight(44);
        cancelButton_->setClipsToBounds(true);
        cancelButton_->registerClickAction([this](brls::View*) {
            stopWorker();
            brls::Application::popActivity();
            return true;
        });
        btnRow->addView(cancelButton_);

        card->addView(btnRow);
        root->addView(card);
        auto* frame = new brls::AppletFrame(root);
        frame->setHeaderVisibility(brls::Visibility::GONE);
        frame->setFooterVisibility(brls::Visibility::VISIBLE);
        return frame;
    }

    void onContentAvailable() override {
        this->registerAction(newpipe::tr("hints/back"), brls::BUTTON_B, [this](brls::View*) {
            stopWorker();
            brls::Application::popActivity();
            return true;
        });
        if (cancelButton_) {
            brls::Application::giveFocus(cancelButton_);
        }
        startDeviceLoginFlow();
    }

private:
    void stopWorker() {
        life_->alive = false;
        if (cancel_flag_) {
            cancel_flag_->store(true);
        }
        if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
            worker_.join();
        }
    }

    void openCustomCredentialsFlow() {
        const auto existing = newpipe::load_custom_oauth_client_file();
        const std::string initial_id = existing.has_value() ? existing->client_id : "";
        const std::string initial_secret = existing.has_value() ? existing->client_secret : "";

        brls::Application::getImeManager()->openForText(
            [this, life = life_, initial_secret](const std::string& client_id) {
                if (!life->alive || client_id.empty()) return;
                brls::Application::getImeManager()->openForText(
                    [this, life, client_id](const std::string& client_secret) {
                        if (!life->alive || client_secret.empty()) return;
                        newpipe::TvOAuthClientConfig cfg;
                        cfg.client_id = client_id;
                        cfg.client_secret = client_secret;
                        cfg.source = "custom";
                        std::string err;
                        if (!newpipe::save_custom_oauth_client_file(cfg, &err)) {
                            brls::Application::notify(
                                err.empty() ? newpipe::ui("Failed to save OAuth client credentials")
                                            : err);
                            return;
                        }
                        brls::Application::notify(
                            newpipe::ui("Credenziali OAuth salvate. Richiesta codice..."));
                        startDeviceLoginFlow();
                    },
                    newpipe::ui("OAuth Client Secret"),
                    newpipe::ui("Client TV / dispositivi con input limitato"),
                    160,
                    initial_secret);
            },
            newpipe::ui("OAuth Client ID"),
            newpipe::ui("Client TV / dispositivi con input limitato"),
            160,
            initial_id);
    }

    void startDeviceLoginFlow() {
        stopWorker();
        life_ = std::make_shared<newpipe::UiLifetime>();
        cancel_flag_ = std::make_shared<std::atomic<bool>>(false);

        if (codeLabel_) codeLabel_->setText("---- - ----");
        if (qrView_) qrView_->setData("");
        if (statusLabel_) {
            statusLabel_->setText(newpipe::ui("Richiesta codice YouTube TV in corso..."));
            statusLabel_->setTextColor(nvgRGB(189, 199, 217));
        }

        auto life = life_;
        auto cancel = cancel_flag_;
        auto on_changed = on_changed_;

        worker_ = std::thread([this, life, cancel, on_changed]() {
            struct ThreadHttpCleanup {
                ~ThreadHttpCleanup() { newpipe::cleanup_thread_http_client(); }
            } http_cleanup_guard;
            newpipe::HttpCancelScope scope(cancel.get());
            newpipe::HttpsHttpClient client;

            std::string err;
            auto cfg = newpipe::discover_tv_oauth_client(&client, &err);
            if (cancel->load() || newpipe::ui_requests_cancel.load()) return;

            if (!cfg.has_value() || !cfg->valid()) {
                const std::string msg =
                    err.empty()
                        ? newpipe::ui("Could not discover YouTube TV OAuth client. Add custom OAuth credentials in Account settings.")
                        : err;
                brls::sync([this, life, msg]() {
                    if (!life->alive) return;
                    if (statusLabel_) {
                        statusLabel_->setText(msg);
                        statusLabel_->setTextColor(nvgRGB(255, 130, 145));
                    }
                    if (customCredsButton_) {
                        brls::Application::giveFocus(customCredsButton_);
                    }
                });
                return;
            }

            err.clear();
            auto device_code = newpipe::request_tv_device_code(&client, *cfg, &err);
            if (cancel->load() || newpipe::ui_requests_cancel.load()) return;

            if (!device_code.has_value()) {
                const std::string msg =
                    err.empty() ? newpipe::ui("Failed to request YouTube TV login code") : err;
                brls::sync([this, life, msg]() {
                    if (!life->alive) return;
                    if (statusLabel_) {
                        statusLabel_->setText(msg);
                        statusLabel_->setTextColor(nvgRGB(255, 130, 145));
                    }
                });
                return;
            }

            const std::string qr_url = build_qr_url(*device_code);
            const std::string display_url = device_code->verification_url;
            const std::string user_code = device_code->user_code;
            brls::sync([this, life, qr_url, display_url, user_code]() {
                if (!life->alive) return;
                if (urlLabel_) urlLabel_->setText(display_url);
                if (codeLabel_) codeLabel_->setText(user_code);
                if (qrView_) qrView_->setData(qr_url);
                if (statusLabel_) {
                    statusLabel_->setText(newpipe::ui("In attesa di conferma dal telefono/PC..."));
                    statusLabel_->setTextColor(nvgRGB(189, 199, 217));
                }
            });

            int interval = std::max(3, device_code->interval_seconds);
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(std::max(60, device_code->expires_in_seconds));

            while (!cancel->load() && !newpipe::ui_requests_cancel.load()) {
                // Interruptible wait in 100ms slices
                const auto wake_at =
                    std::chrono::steady_clock::now() + std::chrono::seconds(interval);
                while (std::chrono::steady_clock::now() < wake_at) {
                    if (cancel->load() || newpipe::ui_requests_cancel.load()) return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    const std::string msg =
                        newpipe::ui("YouTube TV login code expired. Please try again.");
                    brls::sync([this, life, msg]() {
                        if (!life->alive) return;
                        if (statusLabel_) {
                            statusLabel_->setText(msg);
                            statusLabel_->setTextColor(nvgRGB(255, 190, 110));
                        }
                    });
                    return;
                }

                const auto poll = newpipe::poll_tv_device_token(&client, *device_code);
                if (cancel->load() || newpipe::ui_requests_cancel.load()) return;

                switch (poll.status) {
                    case newpipe::TvTokenPollStatus::PENDING:
                        continue;
                    case newpipe::TvTokenPollStatus::SLOW_DOWN:
                        interval = std::max(interval + 5, poll.next_interval_seconds);
                        continue;
                    case newpipe::TvTokenPollStatus::AUTHORIZED: {
                        std::string save_err;
                        const bool saved = newpipe::AuthStore::instance().save_tv_oauth_session(
                            poll.tokens, device_code->client, "YouTube TV", &save_err);
                        brls::sync([this, life, saved, save_err, on_changed]() {
                            if (!life->alive) return;
                            if (!saved) {
                                if (statusLabel_) {
                                    statusLabel_->setText(
                                        save_err.empty()
                                            ? newpipe::ui("Salvataggio sessione non riuscito")
                                            : save_err);
                                    statusLabel_->setTextColor(nvgRGB(255, 130, 145));
                                }
                                return;
                            }
                            life->alive = false;
                            brls::Application::popActivity();
                            finish_session_change(
                                on_changed,
                                newpipe::ui("Accesso YouTube TV completato. Aggiornamento in corso..."));
                        });
                        return;
                    }
                    case newpipe::TvTokenPollStatus::EXPIRED:
                    case newpipe::TvTokenPollStatus::DENIED:
                    case newpipe::TvTokenPollStatus::ERROR: {
                        const std::string msg =
                            poll.error_message.empty()
                                ? newpipe::ui("Accesso YouTube TV non riuscito. Riprova.")
                                : poll.error_message;
                        brls::sync([this, life, msg]() {
                            if (!life->alive) return;
                            if (statusLabel_) {
                                statusLabel_->setText(msg);
                                statusLabel_->setTextColor(nvgRGB(255, 130, 145));
                            }
                        });
                        return;
                    }
                }
            }
        });
    }

    std::function<void()> on_changed_;
    std::shared_ptr<newpipe::UiLifetime> life_ = std::make_shared<newpipe::UiLifetime>();
    std::shared_ptr<std::atomic<bool>> cancel_flag_ = std::make_shared<std::atomic<bool>>(false);
    std::thread worker_;

    QrCodeView* qrView_ = nullptr;
    brls::Label* urlLabel_ = nullptr;
    brls::Label* codeLabel_ = nullptr;
    brls::Label* statusLabel_ = nullptr;
    brls::Button* retryButton_ = nullptr;
    brls::Button* customCredsButton_ = nullptr;
    brls::Button* cancelButton_ = nullptr;
};

}  // namespace

void show_google_login(bool, std::function<void()> on_changed) {
    const bool signed_in = newpipe::AuthStore::instance().has_session();
    const bool is_tv_oauth = newpipe::AuthStore::instance().is_tv_oauth();

    std::string title = newpipe::tr("settings/session/title");
    if (signed_in) {
        title += " | " + (is_tv_oauth ? newpipe::ui("YouTube TV")
                                      : newpipe::tr("settings/session/saved"));
    }

    std::vector<std::string> options;
    std::vector<int> actions;
    options.push_back(newpipe::ui("Accedi con YouTube TV (QR / Codice)"));
    actions.push_back(0);
    options.push_back(newpipe::ui("Importa da file SD"));
    actions.push_back(1);
    if (signed_in) {
        options.push_back(newpipe::ui("Disconnetti"));
        actions.push_back(2);
    }

    auto* menu = new brls::Dropdown(
        title,
        options,
        [](int) {},
        0,
        [on_changed = std::move(on_changed), actions](int choice) {
            if (choice < 0 || choice >= static_cast<int>(actions.size())) {
                return;
            }
            const int action = actions[static_cast<size_t>(choice)];
            brls::sync([action, on_changed]() {
                if (action == 0) {
                    brls::Application::pushActivity(new TvLoginActivity(on_changed));
                } else if (action == 1) {
                    std::string error;
                    if (newpipe::AuthStore::instance().import_from_file({}, &error)) {
                        prompt_delete_sd_import_file(on_changed);
                    } else {
                        brls::Application::notify(
                            error.empty() ? newpipe::ui("Importazione cookie non riuscita") : error);
                    }
                } else if (action == 2) {
                    std::string error;
                    newpipe::AuthStore::instance().clear(&error);
                    if (error.empty()) {
                        finish_session_change(
                            on_changed,
                            newpipe::ui("Sessione rimossa. Aggiornamento in corso..."));
                    } else {
                        brls::Application::notify(error);
                    }
                }
            });
        });
    brls::Application::pushActivity(new brls::Activity(menu));
}
