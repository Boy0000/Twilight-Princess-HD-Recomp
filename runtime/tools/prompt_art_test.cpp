// Redrawn button icons (prompt_art.h, mods/prompt_textures.h) and Xbox letters in message text (mods/prompt_messages.h) on made-up data
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "Cafe/HW/Latte/LatteAddrLib/LatteAddrLib.h"
#include "gx2_surface_calc.h"
#include "gx2_texture_regs.h"
#include "mods/prompt_messages.h"
#include "mods/prompt_textures.h"
#include "prompt_art.h"

using input_map::FaceStyle;
using input_map::PromptStyle;
using input_map::ShoulderStyle;

static int g_failed = 0;
#define CHECK(x)                                                    \
    do {                                                            \
        if (!(x)) {                                                 \
            fprintf(stderr, "%s:%d: FAILED %s\n", __FILE__, __LINE__, #x); \
            g_failed++;                                             \
        }                                                           \
    } while (0)

static int channel(uint32_t c, int i) { return (int)(c >> (24 - 8 * i)) & 255; }
static bool greyish(uint32_t c) {
    return std::abs(channel(c, 0) - channel(c, 1)) <= 4 && std::abs(channel(c, 1) - channel(c, 2)) <= 4;
}

// A light cap (grey 200) on a transparent square with a dark "T" (grey 40) for its letter
static prompt_art::Image icon() {
    prompt_art::Image img;
    img.w = img.h = 64;
    img.px.assign(64 * 64, 0);
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            const float dx = x + 0.5f - 32, dy = y + 0.5f - 32;
            if (dx * dx + dy * dy > 28 * 28) continue;
            const bool letter = (x >= 29 && x < 35 && y >= 18 && y < 46) || (y >= 18 && y < 24 && x >= 21 && x < 43);
            img.at(x, y) = letter ? 0x282828FFu : 0xC8C8C8FFu;
        }
    return img;
}

static PromptStyle playstation(bool colours, std::array<int, 4> buttons = {1, 0, 3, 2}) {
    PromptStyle s;
    s.face = FaceStyle::kPlayStation;
    s.shoulders = ShoulderStyle::kNumbered;
    s.colours = colours;
    s.buttons = buttons;
    return s;
}

static void targets() {
    const auto* a = prompt_art::find("tr_a_btn_00.bti.gtx");
    CHECK(a && a->kind == prompt_art::Kind::kIcon && a->input == 0);
    const auto* zl = prompt_art::find("font_06.bti.gtx");
    CHECK(zl && zl->kind == prompt_art::Kind::kShoulder && zl->input == 2);
    CHECK(!prompt_art::find("tr_cross_btn.bti.gtx"));
    CHECK(!prompt_art::styled(*a, PromptStyle{}));
    CHECK(prompt_art::styled(*a, playstation(true)));
    PromptStyle shoulders_only;
    shoulders_only.shoulders = ShoulderStyle::kNumbered;
    CHECK(!prompt_art::styled(*a, shoulders_only) && prompt_art::styled(*zl, shoulders_only));
}

static void icons() {
    const auto& a = *prompt_art::find("tr_a_btn_00.bti.gtx");
    prompt_art::Image img = icon();
    CHECK(!prompt_art::restyle(a, PromptStyle{}, img));
    CHECK(img.px == icon().px);

    // by position A is the right button: Circle, in its colour; the letter's crossbar is painted out
    CHECK(prompt_art::restyle(a, playstation(true), img));
    CHECK(channel(img.at(22, 19), 0) > 150 && greyish(img.at(22, 19)));  // outside the ring
    CHECK(channel(img.at(32, 33), 0) > 150 && greyish(img.at(32, 33)));  // inside it
    int red = 0, dark = 0;
    for (uint32_t c : img.px) {
        if (channel(c, 0) > 150 && channel(c, 1) < 110 && channel(c, 3) == 255) red++;
        if ((c & 255) == 255 && channel(c, 0) < 100 && greyish(c)) dark++;
    }
    CHECK(red > 40);
    CHECK(dark == 0);
    CHECK((img.at(0, 0) & 255) == 0);

    // by label A is Cross; without colours it takes the letter's ink
    img = icon();
    CHECK(prompt_art::restyle(a, playstation(false, {0, 1, 2, 3}), img));
    CHECK(channel(img.at(32, 32), 0) < 90 && greyish(img.at(32, 32)));  // where the strokes cross
    CHECK(channel(img.at(32, 20), 0) > 150);
    for (uint32_t c : img.px) CHECK(greyish(c));

    // a cap without a letter is left alone
    prompt_art::Image blank = icon();
    for (uint32_t& c : blank.px)
        if (c) c = 0xC8C8C8FFu;
    const auto before = blank.px;
    CHECK(!prompt_art::restyle(a, playstation(true), blank));
    CHECK(blank.px == before);
}

static void shoulders() {
    prompt_art::Image img = icon();
    CHECK(prompt_art::restyle(*prompt_art::find("tr_zl_btn_00.bti.gtx"), playstation(true), img));
    int ink = 0;
    for (uint32_t c : img.px)
        if ((c & 255) == 255 && channel(c, 0) < 100) ink++;
    CHECK(ink > 30);
    for (uint32_t c : img.px) CHECK(greyish(c));  // names keep the plate's ink, coloured or not
}

// A one-texture GTX: `img` as R8G8 (intensity and alpha), 2D tiled, laid out like the game's
static std::vector<uint8_t> gtx(const prompt_art::Image& img) {
    GX2::GX2Texture tex{};
    tex.surface.dim = Latte::E_DIM::DIM_2D;
    tex.surface.width = img.w, tex.surface.height = img.h, tex.surface.depth = 1, tex.surface.numLevels = 1;
    tex.surface.format = (Latte::E_GX2SURFFMT)0x07;
    tex.surface.resFlag = 1;
    tex.surface.tileMode = Latte::E_GX2TILEMODE::TM_2D_TILED_THIN1;
    gx2calc::CalcSurfaceSizeAndAlignment(&tex.surface);
    tex.viewNumMips = 1, tex.viewNumSlices = 1, tex.compSel = 0x00000001;
    GX2::GX2InitTextureRegs(&tex);
    std::vector<uint8_t> image(tex.surface.imageSize);
    for (int y = 0; y < img.h; y++)
        for (int x = 0; x < img.w; x++) {
            const uint32_t at = LatteAddrLib::ComputeSurfaceAddrFromCoordMacroTiled(
                x, y, 0, 0, 16, tex.surface.pitch, img.h, 1, Latte::E_HWTILEMODE::TM_2D_TILED_THIN1, false, 0, 0);
            image[at] = (uint8_t)channel(img.at(x, y), 0), image[at + 1] = (uint8_t)(img.at(x, y) & 255);
        }
    std::vector<uint8_t> g = {'G', 'f', 'x', '2', 0, 0, 0, 0x20, 0, 0, 0, 7, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 1};
    g.resize(0x20, 0);
    const auto block = [&](uint32_t type, const uint8_t* data, uint32_t size) {
        const uint8_t h[0x20] = {'B', 'L', 'K', '{', 0, 0, 0, 0x20, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, (uint8_t)type,
                                 (uint8_t)(size >> 24), (uint8_t)(size >> 16), (uint8_t)(size >> 8), (uint8_t)size};
        g.insert(g.end(), h, h + 0x20);
        if (data) g.insert(g.end(), data, data + size);
        else g.resize(g.size() + size, 0);
    };
    block(0x0B, (const uint8_t*)&tex, sizeof tex);
    block(0x02, nullptr, (uint32_t)(0x800 - (g.size() + 0x40) % 0x800));
    block(0x0C, image.data(), (uint32_t)image.size());
    block(0x01, nullptr, 0);
    return g;
}

static uint32_t be32(const std::vector<uint8_t>& d, size_t at) {
    return (uint32_t)d[at] << 24 | d[at + 1] << 16 | d[at + 2] << 8 | d[at + 3];
}
static void put32(std::vector<uint8_t>& d, size_t at, uint32_t v) {
    for (int i = 0; i < 4; i++) d[at + i] = (uint8_t)(v >> (24 - 8 * i));
}

static void packs() {
    const char* names[2] = {"tex/LayoutRevo/main2DR/main2dr/timg/tr_a_btn_01.bti.gtx", "tex/other/kept.bti.gtx"};
    const std::vector<uint8_t> files[2] = {gtx(icon()), std::vector<uint8_t>(100, 0xAB)};
    std::vector<uint8_t> pack(0x10 + 2 * 16, 0);
    memcpy(pack.data(), "TMPK", 4);
    put32(pack, 4, 2), put32(pack, 8, 0x1000);
    for (int i = 0; i < 2; i++) {
        put32(pack, 0x10 + 16 * i, (uint32_t)pack.size());
        pack.insert(pack.end(), names[i], names[i] + strlen(names[i]) + 1);
    }
    for (int i = 0; i < 2; i++) {
        pack.resize((pack.size() + 0xFFF) / 0x1000 * 0x1000, 0);
        put32(pack, 0x10 + 16 * i + 4, (uint32_t)pack.size()), put32(pack, 0x10 + 16 * i + 8, (uint32_t)files[i].size());
        pack.insert(pack.end(), files[i].begin(), files[i].end());
    }
    std::vector<uint8_t> same = pack;
    CHECK(mods::prompt_textures::restyle_pack(same, PromptStyle{}) == 0 && same == pack);
    CHECK(mods::prompt_textures::restyle_pack(pack, playstation(true)) == 1);

    // the kept file moved but is the same; the icon became RGBA8 with its image aligned and Circle in red
    const uint32_t kept = be32(pack, 0x10 + 16 + 4);
    CHECK(kept % 0x1000 == 0 && be32(pack, 0x10 + 16 + 8) == 100 && pack[kept] == 0xAB && pack[kept + 99] == 0xAB);
    const uint32_t at = be32(pack, 0x10 + 4);
    CHECK(at % 0x1000 == 0);
    const std::vector<uint8_t> g(pack.begin() + at, pack.begin() + at + be32(pack, 0x10 + 8));
    GX2::GX2Texture tex;
    size_t image = 0;
    for (size_t p = be32(g, 4); p + 0x20 <= g.size();) {
        const uint32_t type = be32(g, p + 0x10), size = be32(g, p + 0x14);
        if (type == 0x0B) memcpy(&tex, &g[p + 0x20], sizeof tex);
        if (type == 0x0C) image = p + 0x20;
        p += 0x20 + size;
        if (type == 0x01) break;
    }
    CHECK(image && image % tex.surface.alignment == 0);
    CHECK((uint32_t)tex.surface.format.value() == 0x1A && tex.compSel == 0x00010203);
    GX2::GX2Texture expected = tex;
    GX2::GX2InitTextureRegs(&expected);
    CHECK(memcmp(&expected, &tex, sizeof tex) == 0);
    int red = 0;
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            const uint8_t* p = &g[image + LatteAddrLib::ComputeSurfaceAddrFromCoordMacroTiled(
                                              x, y, 0, 0, 32, tex.surface.pitch, 64, 1, Latte::E_HWTILEMODE::TM_2D_TILED_THIN1, false, 0, 0)];
            if (p[0] > 150 && p[1] < 110 && p[3] == 255) red++;
        }
    CHECK(red > 40);
}

// One BMG (MESGbmg1, one DAT1 section) holding A, B, X and Y icon escapes
static std::vector<uint8_t> message() {
    std::vector<uint8_t> dat = {'D', 'A', 'T', '1', 0, 0, 0, 0};
    for (uint8_t icon : {0x0A, 0x0B, 0x0F, 0x10}) dat.insert(dat.end(), {0x1A, 5, 0, 0, icon, 'x'});
    put32(dat, 4, (uint32_t)dat.size());
    std::vector<uint8_t> d = {'M', 'E', 'S', 'G', 'b', 'm', 'g', '1'};
    d.resize(0x20, 0);
    d[0x10] = 1;
    d.insert(d.end(), dat.begin(), dat.end());
    put32(d, 8, (uint32_t)d.size());
    return d;
}
static void messages() {
    std::vector<uint8_t> d = message();
    CHECK(mods::prompt_messages::swap_message_icons(d, {0, 1, 2, 3}) == 0 && d == message());
    CHECK(mods::prompt_messages::swap_message_icons(d) == 4);
    CHECK(d[0x20 + 8 + 4] == 0x0B && d[0x20 + 14 + 4] == 0x0A && d[0x20 + 20 + 4] == 0x10 && d[0x20 + 26 + 4] == 0x0F);
    d = message();
    CHECK(mods::prompt_messages::swap_message_icons(d, {0, 1, 3, 2}) == 2);
    CHECK(d[0x20 + 8 + 4] == 0x0A && d[0x20 + 20 + 4] == 0x10);
    mods::prompt_messages::enable(true, {0, 1, 2, 3});
    CHECK(!mods::prompt_messages::enabled());
    mods::prompt_messages::enable(true, {1, 0, 3, 2});
    CHECK(mods::prompt_messages::enabled());
}

int main() {
    targets();
    icons();
    shoulders();
    packs();
    messages();
    if (g_failed) return fprintf(stderr, "prompt_art_test: %d checks failed\n", g_failed), 1;
    puts("prompt_art_test: ok");
    return 0;
}
