// A pack is a TMPK (big-endian: file count +4, data alignment +8; from +0x10, 16 bytes a file: name offset, data offset, size) of GTX files.
// A GTX is "Gfx2" (header size +4), then blocks "BLK{" (header size +4, type +0x10, data size +0x14): 0x0B a GX2Texture, 0x0C its image, 0x02 padding that aligns the image.
// An icon stored as intensity and alpha (R8G8 read as RRRG) that gains colour becomes RGBA8 with its surface and registers worked out again, so the pack is laid out anew
#include "prompt_textures.h"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>

#include "../prompt_art.h"
#include "Cafe/HW/Latte/LatteAddrLib/LatteAddrLib.h"
#include "gx2_surface_calc.h"
#include "gx2_texture_regs.h"

namespace mods::prompt_textures {
namespace {
std::mutex g_mu;
std::optional<input_map::PromptStyle> g_style;

// HUD, menus and message text; the item ring
const char* const kPacks[] = {"res/LayoutRevo/main2DR.pack.gz", "res/LayoutRevo/ringresR.pack.gz"};

constexpr uint32_t kRGBA8 = 0x1A, kR8G8 = 0x07, kR8 = 0x01;
constexpr uint32_t kSelRGBA = 0x00010203, kSelRRRG = 0x00000001, kSelRRRR = 0x00000000;

uint32_t be32(const std::vector<uint8_t>& d, size_t at) {
    return at + 4 <= d.size() ? (uint32_t)d[at] << 24 | d[at + 1] << 16 | d[at + 2] << 8 | d[at + 3] : 0;
}
void put32(std::vector<uint8_t>& d, size_t at, uint32_t v) {
    for (int i = 0; i < 4; i++) d[at + i] = (uint8_t)(v >> (24 - 8 * i));
}

struct Block {
    size_t header, data;
    uint32_t type, size;
};
std::vector<Block> blocks(const std::vector<uint8_t>& g) {
    std::vector<Block> out;
    if (g.size() < 0x20 || be32(g, 0) != 0x47667832) return out;  // "Gfx2"
    for (size_t p = be32(g, 4); p + 0x20 <= g.size() && be32(g, p) == 0x424C4B7B;) {  // "BLK{"
        Block b{p, p + be32(g, p + 4), be32(g, p + 0x10), be32(g, p + 0x14)};
        if (b.data + b.size > g.size()) return {};
        out.push_back(b);
        p = b.data + b.size;
        if (b.type == 1) break;  // end
    }
    return out;
}

struct Tiling {
    const GX2::GX2Texture& tex;
    uint32_t bpp;
    uint32_t at(int x, int y) const {
        const uint32_t swizzle = tex.surface.swizzle;
        return LatteAddrLib::ComputeSurfaceAddrFromCoordMacroTiled(x, y, 0, 0, bpp, tex.surface.pitch, tex.surface.height, 1,
                                                                   Latte::E_HWTILEMODE::TM_2D_TILED_THIN1, false, (swizzle >> 8) & 1,
                                                                   (swizzle >> 9) & 3);
    }
};
uint32_t bits(uint32_t format) { return format == kRGBA8 ? 32 : format == kR8G8 ? 16 : format == kR8 ? 8 : 0; }
bool readable(const GX2::GX2Texture& tex) {
    const uint32_t f = (uint32_t)tex.surface.format.value(), sel = tex.compSel;
    return tex.surface.dim.value() == Latte::E_DIM::DIM_2D && tex.surface.numLevels == 1 && tex.surface.aa == 0 &&
           tex.surface.tileMode.value() == Latte::E_GX2TILEMODE::TM_2D_TILED_THIN1 &&
           ((f == kRGBA8 && sel == kSelRGBA) || (f == kR8G8 && sel == kSelRRRG) || (f == kR8 && sel == kSelRRRR));
}

prompt_art::Image decode(const GX2::GX2Texture& tex, const uint8_t* image) {
    const uint32_t f = (uint32_t)tex.surface.format.value();
    const Tiling tiling{tex, bits(f)};
    prompt_art::Image img;
    img.w = tex.surface.width, img.h = tex.surface.height;
    img.px.resize((size_t)img.w * img.h);
    for (int y = 0; y < img.h; y++)
        for (int x = 0; x < img.w; x++) {
            const uint8_t* p = image + tiling.at(x, y);
            img.at(x, y) = f == kRGBA8 ? (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]
                         : f == kR8G8  ? (uint32_t)p[0] * 0x01010100u | p[1]
                                       : (uint32_t)p[0] * 0x01010101u;
        }
    return img;
}
void encode(const GX2::GX2Texture& tex, const prompt_art::Image& img, uint8_t* image) {
    const uint32_t f = (uint32_t)tex.surface.format.value();
    const Tiling tiling{tex, bits(f)};
    for (int y = 0; y < img.h; y++)
        for (int x = 0; x < img.w; x++) {
            uint8_t* p = image + tiling.at(x, y);
            const uint32_t c = img.at(x, y);
            const uint8_t r = c >> 24, g = c >> 16, b = c >> 8, a = c;
            if (f == kRGBA8) p[0] = r, p[1] = g, p[2] = b, p[3] = a;
            else if (f == kR8G8) p[0] = (uint8_t)((r * 299 + g * 587 + b * 114) / 1000), p[1] = a;
            else p[0] = a;
        }
}
bool coloured(const prompt_art::Image& img) {
    for (uint32_t c : img.px) {
        const int r = c >> 24, g = c >> 16 & 255, b = c >> 8 & 255;
        if (std::max({r, g, b}) - std::min({r, g, b}) > 4) return true;
    }
    return false;
}

std::optional<std::vector<uint8_t>> restyle_gtx(const std::vector<uint8_t>& g, const prompt_art::Target& target,
                                                const input_map::PromptStyle& style) {
    const auto list = blocks(g);
    const Block *texture = nullptr, *image = nullptr;
    for (const auto& b : list) {
        if (b.type == 0x0B && b.size == sizeof(GX2::GX2Texture)) texture = &b;
        else if (b.type == 0x0C) image = &b;
        else if (b.type == 0x0D) return std::nullopt;  // mipmaps: none of the icons have them
    }
    if (!texture || !image) return std::nullopt;
    GX2::GX2Texture tex;
    memcpy(&tex, &g[texture->data], sizeof tex);
    if (!readable(tex) || image->size < tex.surface.imageSize) return std::nullopt;
    prompt_art::Image img = decode(tex, &g[image->data]);
    if (!prompt_art::restyle(target, style, img)) return std::nullopt;
    std::vector<uint8_t> pixels(&g[image->data], &g[image->data] + image->size);
    if ((uint32_t)tex.surface.format.value() == kR8G8 && coloured(img)) {
        tex.surface.format = (Latte::E_GX2SURFFMT)kRGBA8;
        tex.surface.imageSize = 0, tex.surface.pitch = 0, tex.surface.alignment = 0;
        gx2calc::CalcSurfaceSizeAndAlignment(&tex.surface);
        tex.compSel = kSelRGBA;
        GX2::GX2InitTextureRegs(&tex);
        pixels.assign(tex.surface.imageSize, 0);
    }
    encode(tex, img, pixels.data());
    // the image's padding block is rebuilt for its maybe new alignment
    std::vector<uint8_t> out(g.begin(), g.begin() + be32(g, 4));
    const uint32_t align = std::max<uint32_t>(tex.surface.alignment, 0x100);
    for (const auto& b : list) {
        if (b.type == 0x02) continue;
        if (b.type == 0x0C) {
            const size_t pad = (align - (out.size() + 0x40) % align) % align;
            const size_t at = out.size();
            out.insert(out.end(), g.begin() + b.header, g.begin() + b.header + 0x20);
            put32(out, at + 0x10, 0x02);
            put32(out, at + 0x14, (uint32_t)pad);
            out.resize(out.size() + pad, 0);
        }
        const size_t at = out.size();
        out.insert(out.end(), g.begin() + b.header, g.begin() + b.data);
        if (b.type == 0x0B) out.insert(out.end(), (const uint8_t*)&tex, (const uint8_t*)&tex + sizeof tex);
        else if (b.type == 0x0C) out.insert(out.end(), pixels.begin(), pixels.end()), put32(out, at + 0x14, (uint32_t)pixels.size());
        else out.insert(out.end(), g.begin() + b.data, g.begin() + b.data + b.size);
    }
    return out;
}

// zlib takes a narrow path, which on Windows is the ANSI code page: a user folder with other letters would fail
gzFile gz_open(const std::filesystem::path& p, const char* mode) {
#ifdef _WIN32
    return gzopen_w(p.c_str(), mode);
#else
    return gzopen(p.c_str(), mode);
#endif
}
std::string signature(const input_map::PromptStyle& s) {
    std::string out = s.face == input_map::FaceStyle::kPlayStation ? "ps" : "orig";
    out += s.colours ? "-colour" : "-plain";
    out += s.shoulders == input_map::ShoulderStyle::kNumbered ? "-numbered-" : "-";
    for (int b : s.buttons) out += (char)('0' + b);
    return out;
}
}  // namespace

void enable(const input_map::PromptStyle& style) {
    std::lock_guard lk(g_mu);
    g_style = style;
}
bool enabled() {
    std::lock_guard lk(g_mu);
    return g_style && (g_style->face == input_map::FaceStyle::kPlayStation || g_style->shoulders == input_map::ShoulderStyle::kNumbered);
}

size_t restyle_pack(std::vector<uint8_t>& d, const input_map::PromptStyle& style) {
    if (be32(d, 0) != 0x544D504B) return 0;  // "TMPK"
    const uint32_t files = be32(d, 4), align = std::max<uint32_t>(be32(d, 8), 0x100);
    if (0x10 + (size_t)files * 16 > d.size()) return 0;
    struct Entry {
        uint32_t index, at, size;
        std::optional<std::vector<uint8_t>> data;
    };
    std::vector<Entry> entries;
    size_t changed = 0, first = d.size();
    for (uint32_t i = 0; i < files; i++) {
        const size_t e = 0x10 + 16 * i, name = be32(d, e), at = be32(d, e + 4), size = be32(d, e + 8);
        if (name >= d.size() || at + size > d.size() || !memchr(&d[name], 0, d.size() - name)) return 0;
        Entry entry{i, (uint32_t)at, (uint32_t)size, std::nullopt};
        const char* path = (const char*)&d[name];
        const char* slash = strrchr(path, '/');
        if (const auto* t = prompt_art::find(slash ? slash + 1 : path); t && prompt_art::styled(*t, style)) {
            entry.data = restyle_gtx(std::vector<uint8_t>(d.begin() + at, d.begin() + at + size), *t, style);
            if (entry.data) changed++;
        }
        first = std::min(first, at);
        entries.push_back(std::move(entry));
    }
    if (!changed) return 0;
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.at < b.at; });
    std::vector<uint8_t> out(d.begin(), d.begin() + first);
    for (const auto& entry : entries) {
        out.resize((out.size() + align - 1) / align * align, 0);
        const size_t e = 0x10 + 16 * entry.index;
        put32(out, e + 4, (uint32_t)out.size());
        if (entry.data) {
            put32(out, e + 8, (uint32_t)entry.data->size());
            out.insert(out.end(), entry.data->begin(), entry.data->end());
        } else {
            out.insert(out.end(), d.begin() + entry.at, d.begin() + entry.at + entry.size);
        }
    }
    d = std::move(out);
    return changed;
}

void packs(const std::filesystem::path& game, const std::filesystem::path& cache, std::map<std::string, std::string>& files) {
    namespace fs = std::filesystem;
    input_map::PromptStyle style;
    {
        std::lock_guard lk(g_mu);
        if (!g_style) return;
        style = *g_style;
    }
    std::error_code ec;
    const fs::path dir = cache / "prompt-icons-1" / signature(style);
    for (const char* pack : kPacks) {
        std::string key = pack;
        for (char& ch : key) ch = (char)tolower((unsigned char)ch);
        if (files.count(key)) continue;  // a content mod's own pack wins
        const fs::path src = game / "content" / pack, out = dir / fs::path(pack).filename();
        if (!fs::exists(src, ec)) continue;
        if (!fs::exists(out, ec) || fs::last_write_time(out, ec) < fs::last_write_time(src, ec)) {
            gzFile in = gz_open(src, "rb");
            if (!in) continue;
            std::vector<uint8_t> d;
            for (uint8_t buf[1 << 16];;) {
                const int n = gzread(in, buf, sizeof buf);
                if (n <= 0) break;
                d.insert(d.end(), buf, buf + n);
            }
            gzclose(in);
            const size_t icons = restyle_pack(d, style);
            if (!icons) continue;
            fs::create_directories(dir, ec);
            fs::path tmp = out;
            tmp += ".tmp";
            gzFile o = gz_open(tmp, "wb1");
            const bool ok = o && gzwrite(o, d.data(), (unsigned)d.size()) == (int)d.size();
            if (o) gzclose(o);
            if (!ok || (fs::rename(tmp, out, ec), ec)) {
                fprintf(stderr, "[prompts] could not write %s\n", out.string().c_str());
                continue;
            }
            fprintf(stderr, "[prompts] %s: %zu icons redrawn (%s)\n", pack, icons, signature(style).c_str());
        }
        files.emplace(key, out.string());
    }
}
}  // namespace mods::prompt_textures
