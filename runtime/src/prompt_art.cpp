// The game's letter is found as the darkest part of the cap and painted out from the cap around it.
// The new mark (button_glyph_art.h's PlayStation shapes, or a shoulder name in plain strokes) is drawn at the letter's place, size and stroke weight, in the letter's ink or the shape's colour.
// Every icon is redrawn from the game's own texture, so no artwork is shipped
#include "prompt_art.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "button_glyph_art.h"

namespace prompt_art {
namespace {
const Target kTargets[] = {
    // HUD, menus and the message Next icon (main2DR)
    {"tr_a_btn_00.bti.gtx", Kind::kIcon, 0}, {"tr_a_btn_01.bti.gtx", Kind::kIcon, 0},
    {"tr_b_btn_00.bti.gtx", Kind::kIcon, 1}, {"tr_b_btn_03.bti.gtx", Kind::kIcon, 1},
    {"tr_x_btn_00.bti.gtx", Kind::kIcon, 2}, {"tr_x_btn_01.bti.gtx", Kind::kIcon, 2},
    {"tr_y_btn_00.bti.gtx", Kind::kIcon, 3}, {"tr_y_btn_01.bti.gtx", Kind::kIcon, 3},
    {"tr_l_btn_00.bti.gtx", Kind::kShoulder, 0}, {"tr_l_btn_01.bti.gtx", Kind::kShoulder, 0},
    {"tr_r_btn_00.bti.gtx", Kind::kShoulder, 1}, {"tr_r_btn_01.bti.gtx", Kind::kShoulder, 1},
    {"tr_zl_btn_00.bti.gtx", Kind::kShoulder, 2}, {"tr_zl_btn_01.bti.gtx", Kind::kShoulder, 2},
    {"tr_zr_btn_00.bti.gtx", Kind::kShoulder, 3}, {"tr_zr_btn_01.bti.gtx", Kind::kShoulder, 3},
    {"tt_zelda_button_a_text.bti.gtx", Kind::kLetter, 0}, {"tt_zelda_button_b_text.bti.gtx", Kind::kLetter, 1},
    {"tt_zelda_button_x_text.bti.gtx", Kind::kLetter, 2}, {"tt_zelda_button_y_text.bti.gtx", Kind::kLetter, 3},
    // icons inside message text (main2DR's font_*)
    {"font_00.bti.gtx", Kind::kIcon, 0}, {"font_01.bti.gtx", Kind::kIcon, 1},
    {"font_02.bti.gtx", Kind::kIcon, 2}, {"font_03.bti.gtx", Kind::kIcon, 3},
    {"font_40.bti.gtx", Kind::kIcon, 1}, {"font_41.bti.gtx", Kind::kIcon, 2}, {"font_42.bti.gtx", Kind::kIcon, 3},
    {"font_04.bti.gtx", Kind::kShoulder, 0}, {"font_05.bti.gtx", Kind::kShoulder, 1},
    {"font_06.bti.gtx", Kind::kShoulder, 2}, {"font_37.bti.gtx", Kind::kShoulder, 2},
    {"font_59.bti.gtx", Kind::kShoulder, 3},
    // item ring (ringresR)
    {"btn_a.bti.gtx", Kind::kIcon, 0}, {"btn_x.bti.gtx", Kind::kIcon, 2}, {"btn_y.bti.gtx", Kind::kIcon, 3},
    {"btn_r.bti.gtx", Kind::kShoulder, 1}, {"btn_ZL.bti.gtx", Kind::kShoulder, 2},
};

int channel(uint32_t c, int i) { return (int)(c >> (24 - 8 * i)) & 255; }
int luma(uint32_t c) { return (channel(c, 0) * 299 + channel(c, 1) * 587 + channel(c, 2) * 114) / 1000; }
uint32_t rgba(float r, float g, float b, float a) {
    const auto q = [](float v) { return (uint32_t)std::clamp((int)std::lround(v), 0, 255); };
    return q(r) << 24 | q(g) << 16 | q(b) << 8 | q(a);
}
uint32_t mix(uint32_t a, uint32_t b, float t) {
    float o[4];
    for (int i = 0; i < 4; i++) o[i] = channel(a, i) + (channel(b, i) - channel(a, i)) * t;
    return rgba(o[0], o[1], o[2], o[3]);
}

// Distance from each pixel of `in` to the nearest pixel outside it (0 outside), searched up to `limit`
std::vector<float> inner_distance(const std::vector<uint8_t>& in, int w, int h, int limit) {
    std::vector<float> d(in.size(), 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            if (!in[(size_t)y * w + x]) continue;
            float best = (float)limit;
            for (int dy = -limit; dy <= limit; dy++)
                for (int dx = -limit; dx <= limit; dx++) {
                    const int sx = x + dx, sy = y + dy;
                    const bool outside = sx < 0 || sy < 0 || sx >= w || sy >= h || !in[(size_t)sy * w + sx];
                    if (outside) best = std::min(best, std::hypot((float)dx, (float)dy));
                }
            d[(size_t)y * w + x] = best;
        }
    return d;
}

// The game's letter (or shoulder name) on a cap: dark pixels well inside the opaque part
struct Letter {
    std::vector<uint8_t> mask;  // painted out: the letter and its soft edge
    int x0 = 0, y0 = 0, x1 = -1, y1 = -1;  // the letter's solid part
    uint32_t ink = 0;
    float stroke = 0;
    bool found() const { return x1 >= x0; }
};

Letter find_letter(const Image& img) {
    const int w = img.w, h = img.h;
    Letter l;
    std::vector<uint8_t> opaque(img.px.size());
    int bx0 = w, by0 = h, bx1 = -1, by1 = -1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if ((img.at(x, y) & 255) >= 224) {
                opaque[(size_t)y * w + x] = 1;
                bx0 = std::min(bx0, x), by0 = std::min(by0, y), bx1 = std::max(bx1, x), by1 = std::max(by1, y);
            }
    if (bx1 < 0) return l;
    // the cap's rim and edge shading are left alone
    const int rim = std::max(2, (int)std::lround(0.12f * std::min(bx1 - bx0 + 1, by1 - by0 + 1)));
    const std::vector<float> depth = inner_distance(opaque, w, h, rim + 1);
    std::vector<int> levels;
    for (size_t i = 0; i < depth.size(); i++)
        if (depth[i] > rim) levels.push_back(luma(img.px[i]));
    if (levels.size() < 16) return l;
    std::sort(levels.begin(), levels.end());
    const int face = levels[levels.size() * 3 / 4], ink = levels[levels.size() / 50];
    if (face - ink < 24) return l;
    std::vector<uint8_t> core(img.px.size());
    l.mask.assign(img.px.size(), 0);
    double sum[4] = {};
    int count = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const size_t i = (size_t)y * w + x;
            if (depth[i] <= rim) continue;
            const int v = luma(img.px[i]);
            if (v < face - (face - ink) / 4) l.mask[i] = 1;
            if (v > ink + (face - ink) * 2 / 5) continue;
            core[i] = 1;
            l.x0 = count ? std::min(l.x0, x) : x, l.y0 = count ? std::min(l.y0, y) : y;
            l.x1 = std::max(l.x1, x), l.y1 = std::max(l.y1, y);
            for (int c = 0; c < 4; c++) sum[c] += channel(img.px[i], c);
            count++;
        }
    if (!count) return l;
    l.ink = rgba(sum[0] / count, sum[1] / count, sum[2] / count, sum[3] / count);
    // the soft edge: one pixel around the letter
    std::vector<uint8_t> grown = l.mask;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            if (!l.mask[(size_t)y * w + x]) continue;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    const int sx = x + dx, sy = y + dy;
                    if (sx >= 0 && sy >= 0 && sx < w && sy < h && opaque[(size_t)sy * w + sx]) grown[(size_t)sy * w + sx] = 1;
                }
        }
    l.mask = std::move(grown);
    // stroke weight: twice the depth most of the letter has (joins are deeper, so not the deepest)
    const std::vector<float> into = inner_distance(core, w, h, 16);
    std::vector<float> depths;
    for (size_t i = 0; i < core.size(); i++)
        if (core[i]) depths.push_back(into[i]);
    std::sort(depths.begin(), depths.end());
    l.stroke = std::max(1.5f, 2.0f * depths[depths.size() * 9 / 10] - 0.5f);
    return l;
}

// Each painted-out pixel from the nearest kept cap pixels left, right, above and below, weighted by nearness
void paint_out(Image& img, const std::vector<uint8_t>& mask) {
    const int w = img.w, h = img.h;
    const Image src = img;
    const int steps[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            if (!mask[(size_t)y * w + x]) continue;
            float acc[4] = {}, total = 0;
            for (const auto& s : steps) {
                int sx = x, sy = y, n = 0;
                do sx += s[0], sy += s[1], n++;
                while (sx >= 0 && sy >= 0 && sx < w && sy < h && mask[(size_t)sy * w + sx]);
                if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
                const uint32_t c = src.at(sx, sy);
                if ((c & 255) < 224) continue;  // off the cap
                const float weight = 1.0f / n;
                for (int k = 0; k < 4; k++) acc[k] += channel(c, k) * weight;
                total += weight;
            }
            if (total > 0) img.at(x, y) = rgba(acc[0] / total, acc[1] / total, acc[2] / total, acc[3] / total);
        }
}

// Coverage of a mark (distance `dist(x, y)` from its centre line within half the stroke) per pixel, 4x4 samples
template <class Dist>
void draw(Image& img, uint32_t ink, float stroke, Dist dist, bool replace_alpha = false) {
    for (int y = 0; y < img.h; y++)
        for (int x = 0; x < img.w; x++) {
            int inside = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++)
                    if (dist(x + (sx + 0.5f) / 4, y + (sy + 0.5f) / 4) <= stroke * 0.5f) inside++;
            if (!inside) continue;
            const float cover = inside / 16.0f;
            uint32_t& p = img.at(x, y);
            if (replace_alpha) {
                p = (ink & 0xFFFFFF00u) | (uint32_t)std::lround(cover * (ink & 255));
                continue;
            }
            const uint32_t a = p & 255;
            p = (mix(p, ink, cover) & 0xFFFFFF00u) | std::max<uint32_t>(a, (uint32_t)std::lround(cover * (ink & 255)));
        }
}

// Shoulder names in plain strokes on a 1-high em (y down): segments and arcs (angles in radians, y down)
struct Stroke {
    bool arc;
    float a, b, c, d, e;  // segment: x0 y0 x1 y1; arc: cx cy r from to
};
struct Glyph {
    char ch;
    float width;
    std::vector<Stroke> strokes;
};
const float kPi = 3.14159265f;
const Glyph kGlyphs[] = {
    {'L', 0.52f, {{false, 0, 0, 0, 1, 0}, {false, 0, 1, 0.52f, 1, 0}}},
    {'R', 0.6f, {{false, 0, 0, 0, 1, 0}, {false, 0, 0, 0.3f, 0, 0}, {true, 0.3f, 0.25f, 0.25f, -kPi / 2, kPi / 2},
                 {false, 0.3f, 0.5f, 0, 0.5f, 0}, {false, 0.28f, 0.5f, 0.6f, 1, 0}}},
    {'1', 0.34f, {{false, 0.3f, 0, 0.3f, 1, 0}, {false, 0.3f, 0, 0.02f, 0.24f, 0}}},
    {'2', 0.58f, {{true, 0.28f, 0.28f, 0.28f, -kPi, kPi / 6}, {false, 0.522f, 0.42f, 0, 1, 0}, {false, 0, 1, 0.58f, 1, 0}}},
};
const Glyph* glyph(char ch) {
    for (const auto& g : kGlyphs)
        if (g.ch == ch) return &g;
    return nullptr;
}
float stroke_distance(const Stroke& s, float x, float y) {
    if (!s.arc) return button_glyphs::art::segment(x, y, s.a, s.b, s.c, s.d);
    const float dx = x - s.a, dy = y - s.b;
    float angle = std::atan2(dy, dx);
    while (angle < s.d) angle += 2 * kPi;
    if (angle <= s.e) return std::fabs(std::hypot(dx, dy) - s.c);
    const float ex0 = s.a + s.c * std::cos(s.d), ey0 = s.b + s.c * std::sin(s.d);
    const float ex1 = s.a + s.c * std::cos(s.e), ey1 = s.b + s.c * std::sin(s.e);
    return std::min(std::hypot(x - ex0, y - ey0), std::hypot(x - ex1, y - ey1));
}

bool restyle_icon(const Target& t, const input_map::PromptStyle& style, Image& img) {
    const Letter l = find_letter(img);
    if (!l.found()) return false;
    paint_out(img, l.mask);
    const int shape = style.buttons[t.input & 3];
    const float cx = (l.x0 + l.x1 + 1) * 0.5f, cy = (l.y0 + l.y1 + 1) * 0.5f;
    const float s = (l.y1 - l.y0 + 1) * 0.5f;
    const float stroke = std::clamp(l.stroke, 1.5f, s * 0.4f);
    const uint32_t ink = style.colours ? button_glyphs::kShapeColours[shape] : l.ink;
    draw(img, ink, stroke, [&](float x, float y) { return button_glyphs::art::shape_distance(shape, x - cx, y - cy, s - stroke * 0.5f); });
    return true;
}

// The letter alone as coverage (white where drawn): the shape takes its place, white, and the game colours it
bool restyle_letter(const Target& t, const input_map::PromptStyle& style, Image& img) {
    std::vector<uint8_t> core(img.px.size());
    int x0 = img.w, y0 = img.h, x1 = -1, y1 = -1;
    for (int y = 0; y < img.h; y++)
        for (int x = 0; x < img.w; x++)
            if ((img.at(x, y) & 255) >= 128) {
                core[(size_t)y * img.w + x] = 1;
                x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
            }
    if (x1 < 0) return false;
    const std::vector<float> into = inner_distance(core, img.w, img.h, 16);
    std::vector<float> depths;
    for (size_t i = 0; i < core.size(); i++)
        if (core[i]) depths.push_back(into[i]);
    std::sort(depths.begin(), depths.end());
    const float cx = (x0 + x1 + 1) * 0.5f, cy = (y0 + y1 + 1) * 0.5f;
    const float s = std::min((y1 - y0 + 1) * 0.5f, img.w * 0.5f - 1);
    const float stroke = std::clamp(2.0f * depths[depths.size() * 9 / 10] - 0.5f, 1.5f, s * 0.4f);
    const int shape = style.buttons[t.input & 3];
    std::fill(img.px.begin(), img.px.end(), 0u);
    draw(img, 0xFFFFFFFFu, stroke, [&](float x, float y) { return button_glyphs::art::shape_distance(shape, x - cx, y - cy, s - stroke * 0.5f); }, true);
    return true;
}

bool restyle_shoulder(const Target& t, Image& img) {
    static const char* const kNames[4] = {"L1", "R1", "L2", "R2"};
    const Letter l = find_letter(img);
    if (!l.found()) return false;
    paint_out(img, l.mask);
    const std::string name = kNames[t.input & 3];
    const float stroke = std::max(1.5f, l.stroke);
    // the name as tall as the old one; narrower if it would not fit the old one's width and a half
    float em = std::max(2.0f, (l.y1 - l.y0 + 1) - stroke), gap = 0.2f, width = -gap;
    for (char ch : name) width += glyph(ch)->width + gap;
    const float room = std::max<float>(l.x1 - l.x0 + 1, (l.y1 - l.y0 + 1) * 0.6f) * 1.5f - stroke;
    if (width * em > room) em = room / width;
    float x = (l.x0 + l.x1 + 1) * 0.5f - width * em * 0.5f;
    const float top = (l.y0 + l.y1 + 1) * 0.5f - em * 0.5f;
    for (char ch : name) {
        const Glyph* g = glyph(ch);
        const float left = x;
        draw(img, l.ink, stroke, [&](float px, float py) {
            float best = 1e9f;
            for (const auto& s : g->strokes) best = std::min(best, stroke_distance(s, (px - left) / em, (py - top) / em) * em);
            return best;
        });
        x += (g->width + gap) * em;
    }
    return true;
}
}  // namespace

const Target* find(std::string_view file) {
    for (const auto& t : kTargets)
        if (file == t.file) return &t;
    return nullptr;
}

bool styled(const Target& t, const input_map::PromptStyle& style) {
    if (t.kind == Kind::kShoulder) return style.shoulders == input_map::ShoulderStyle::kNumbered;
    return style.face == input_map::FaceStyle::kPlayStation;
}

bool restyle(const Target& t, const input_map::PromptStyle& style, Image& img) {
    if (!styled(t, style) || img.w <= 0 || img.h <= 0 || img.px.size() != (size_t)img.w * img.h) return false;
    switch (t.kind) {
    case Kind::kIcon: return restyle_icon(t, style, img);
    case Kind::kLetter: return restyle_letter(t, style, img);
    case Kind::kShoulder: return restyle_shoulder(t, img);
    }
    return false;
}
}  // namespace prompt_art
