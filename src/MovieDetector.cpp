// SPDX-License-Identifier: GPL-3.0-or-later
#include "MovieDetector.h"
#include "NDS.h"
#include "GPU3D_TextureScaleRegion.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <vector>

namespace melonDS
{
namespace
{
constexpr unsigned Pixels = 256 * 192;
constexpr unsigned ConverterSize = 1472;
inline uint64_t fingerprint(const u8 *p, unsigned n)
{
    uint64_t hash = 14695981039346656037ull;
    while (n--)
        hash = (hash ^ *p++) * 1099511628211ull;
    return hash;
}
// Identify the active writer in currently mapped main RAM, including loaded overlays.
inline u32 identify(GPU &gpu, u32 pc)
{
    const u32 base = 0x02000000, mask = gpu.NDS.MainRAMMask;
    if (pc < base || pc - base > mask)
        return 0;
    const unsigned hi = (pc - base) & ~3u;
    for (unsigned back = 0; back <= ConverterSize && back <= hi; back += 4)
    {
        const u32 i = hi - back;
        if (ConverterSize > mask + 1 - i)
            continue;
        const auto *p = gpu.NDS.MainRAM + i;
        if (*p == 0xf0 && fingerprint(p, 16) == 0xe5727fe963ccd6f9ull &&
            fingerprint(p, ConverterSize) == 0xd8906e2c1c2ec015ull)
            return base + i;
    }
    return 0;
}
struct MovieSurface
{
    std::array<u16, Pixels> pixels{};
    u32 width = 0, height = 0, refresh = 0;
    uint64_t generation = 0;
    bool valid = false;

    void complete(const u8 *src, u32 pitch, u32 w, u32 h, u32 now, MovieSurface *previous = nullptr,
                  bool colorChanged = false)
    {
        bool changed = colorChanged || !valid || w != width || h != height;
        for (u32 y = 0; !changed && y < h; ++y)
            changed = std::memcmp(pixels.data() + y * w, src + y * pitch, 2 * w) != 0;
        if (changed)
        {
            // The guest can prepare the next picture before its previous texture is drawn.
            if (previous && valid)
            {
                previous->width = width;
                previous->height = height;
                previous->generation = generation;
                previous->refresh = refresh;
                previous->valid = true;
                std::copy_n(pixels.begin(), width * height, previous->pixels.begin());
            }
            for (u32 y = 0; y < h; ++y)
                std::memcpy(pixels.data() + y * w, src + y * pitch, 2 * w);
        }
        width = w;
        height = h;
        refresh = now;
        valid = true;
        if (changed)
            ++generation;
    }
};

// Restricted to the primary, contiguous mapping of guest main RAM.
inline const u8 *mainSpan(const GPU &g, u32 address, u32 bytes)
{
    constexpr u32 base = 0x02000000;
    u32 offset = address - base;
    if (offset > g.NDS.MainRAMMask || bytes > g.NDS.MainRAMMask - offset + 1)
        return nullptr;
    return g.NDS.MainRAM + offset;
}

// The fingerprinted MODS writer has pushed r4-r12/lr, six loop constants
// and one row counter when writing pixels. Recover the actual call argument
// from the saved caller registers, including when the JIT inlines the call.
static const u8* movieDescriptor(const GPU& g, u32 writer)
{
    const auto& cpu = g.NDS.ARM9;
    const u32 address = cpu.R[13];
    constexpr unsigned frameBytes = 68;
    const u8* stack = nullptr;
    if ((address & cpu.DTCMMask) == cpu.DTCMBase)
    {
        const u32 offset = address & (DTCMPhysicalSize - 1);
        if (offset <= DTCMPhysicalSize - frameBytes) stack = cpu.DTCM + offset;
    }
    else stack = mainSpan(g, address, frameBytes);
    if (!stack) return nullptr;

    u32 ret;
    std::memcpy(&ret, stack + 64, 4);
    const u8* call = mainSpan(g, ret - 8, 8);
    if (!call || (ret & 3)) return nullptr;
    u32 ops[2];
    std::memcpy(ops, call, 8);
    const u32 reg = (ops[0] >> 16) & 15;
    const u32 disp = (ops[1] & 0xffffff) << 2;
    if ((ops[0] & 0xfff0ff00) != 0xe2800000 || reg < 4 || reg > 11 ||
        ops[1] >> 24 != 0xeb || ret + 4 + (disp ^ 0x02000000u) - 0x02000000u != writer)
        return nullptr;
    u32 callerBase;
    std::memcpy(&callerBase, stack + 28 + 4 * (reg - 4), 4);
    return mainSpan(g, callerBase + (ops[0] & 255), 28);
}

// Resolve the converter's guest destination against the physical bank observed
// at the writes. Every 16 KiB page must have the same unambiguous mapping.
static bool movieDestination(const GPU& g, u32 address, unsigned bank, u32 base, u32 bytes)
{
    if ((address & 0x1ffff) != base || bytes > 0x20000 - base) return false;
    if (address == 0x06800000 + bank * 0x20000 + base)
        return (g.VRAMMap_LCDC & (1u << bank)) != 0;
    for (u32 offset = 0; offset < bytes; )
    {
        const u32 addr = address + offset, page = addr >> 14;
        u32 mask;
        switch (addr >> 21)
        {
        case 0x06000000 >> 21: mask = g.VRAMMap_ABG[page & 31]; break;
        case 0x06200000 >> 21: mask = g.VRAMMap_BBG[page & 7]; break;
        case 0x06400000 >> 21: mask = g.VRAMMap_AOBJ[page & 15]; break;
        case 0x06600000 >> 21: mask = g.VRAMMap_BOBJ[page & 7]; break;
        default: return false;
        }
        if (mask != (1u << bank)) return false;
        offset += 0x4000 - (addr & 0x3fff);
    }
    return true;
}

enum class MovieColor { MODS, VX, Bink };
struct MoviePlanes
{
    u32 y = 0, chroma = 0, cb = 0;
};

// These layouts describe the guest converters, including their padding, integer
// rounding and ordered dither. Reject the entire picture on the first mismatch.
template<MovieColor format>
bool reconstruct(const GPU& g, MoviePlanes planes, u32 width, u32 height,
                 const u8* retail, u32 pitch, std::vector<u32>& rgba)
{
    const u8* luma = mainSpan(g, planes.y, (height - 1) * 256 + width);
    constexpr bool bink = format == MovieColor::Bink;
    const u32 chromaSpan = bink ? (height / 2 - 1) * 128 + width / 2 :
        (height / 2 - 1) * 256 + (format == MovieColor::MODS ? 128 + width / 2 : width);
    const u8* chroma = mainSpan(g, planes.chroma, chromaSpan);
    const u8* cb = bink ? mainSpan(g, planes.cb, chromaSpan) : nullptr;
    if (!luma || !chroma || (bink && !cb)) return false;
    rgba.resize(width * height);
    for (u32 y = 0; y < height; ++y)
    {
        for (u32 x = 0; x < width; ++x)
        {
            const int l = luma[y * 256 + x];
            int r, green, blue, dither;
            if constexpr (bink)
            {
                const u32 i = (y / 2) * 128 + x / 2;
                const int yy = (l * 8 * 0x4a89) >> 16;
                const int cr = (chroma[i] * 0x6810) >> 16;
                const int u = (cb[i] * 0x6810) >> 16;
                // Half-code fixed point. Keep the pre-dither precision.
                r = yy + 8 * cr + 276 - 728;
                green = yy - 2 * (u + 2 * cr) + 276;
                blue = yy + 10 * u + 276 - 836;
                dither = (x & 1) * 8 + (y & 1) * 4;
            }
            else
            {
                const u8* row = chroma + (y / 2) * 256;
                if constexpr (format == MovieColor::VX)
                {
                    const int u = row[x & ~1u] - 128, v = row[x | 1u] - 128;
                    r = l + 2 * v; green = l - v - (u >> 1); blue = l + 2 * u;
                }
                else
                {
                    const int a = row[x / 2] - 128, b = row[128 + x / 2] - 128;
                    r = l + a - b; green = l + b; blue = l - a - b;
                }
                dither = -int(((x ^ y) & 1) * 4);
            }
            constexpr int shift = bink ? 1 : 0;
            const auto q5 = [dither](int v) { return std::clamp((v + dither) >> (3 + shift), 0, 31); };
            u16 packed;
            std::memcpy(&packed, retail + y * pitch + x * 2, sizeof(packed));
            if (packed != (0x8000 | q5(r) | (q5(green) << 5) | (q5(blue) << 10))) return false;
            rgba[y * width + x] = 0xff000000u | std::clamp(r >> shift, 0, 255) |
                (std::clamp(green >> shift, 0, 255) << 8) | (std::clamp(blue >> shift, 0, 255) << 16);
        }
    }
    return true;
}

static bool reconstructMovie(const GPU& g, unsigned bank, u32 base, u32 height, u32 writer,
                             const u16* retail, std::vector<u32>& rgba)
{
    const auto* desc = movieDescriptor(g, writer);
    if (!desc) return false;
    u32 fields[7];
    std::memcpy(fields, desc, sizeof(fields));
    return fields[3] == 512 && fields[4] == 256 && fields[5] == height &&
        movieDestination(g, fields[2], bank, base, height * 512) &&
        reconstruct<MovieColor::MODS>(g, {fields[0], fields[1]}, 256, height,
                                      reinterpret_cast<const u8*>(retail), 512, rgba);
}

struct RamMovieDetector
{
    MovieSurface surface, previous;
    std::vector<u32> rgba, previousRGBA, scratch;
    u32 returnSite = 0;
    void reset()
    {
        surface.valid = previous.valid = false;
    }

    // The JIT can inline the call into its caller. Observe the return from
    // the last converter block; the caller's callee-saved registers are restored here.
    void dispatch(GPU &g, u32 pc, u32 from, bool color, bool trace)
    {
        const auto &arm = g.NDS.ARM9;
        if (arm.CPSR & 0x20)
            return;
        const auto *call = mainSpan(g, pc - 8, 8);
        if (!call)
            return;
        u32 ops[2];
        std::memcpy(ops, call, sizeof(ops));
        // ADD r0, Rn, #offset; BL converter. Only unrotated offsets and preserved Rn.
        if ((ops[0] & 0xfff0ff00) != 0xe2800000 || (ops[1] >> 24) != 0xeb)
            return;
        const u32 reg = (ops[0] >> 16) & 15;
        if (reg < 4 || reg > 11)
            return;
        const u32 disp = (ops[1] & 0xffffffu) << 2;
        const u32 target = pc + 4 + (disp ^ 0x02000000u) - 0x02000000u;
        if (from - target >= ConverterSize)
            return;
        const auto *code = mainSpan(g, target, ConverterSize);
        if (!code || *code != 0xf0 || fingerprint(code, 16) != 0xe5727fe963ccd6f9ull ||
            fingerprint(code, ConverterSize) != 0xd8906e2c1c2ec015ull)
            return;
        returnSite = pc;
        const auto *descriptor = mainSpan(g, arm.R[reg] + (ops[0] & 255), 28);
        if (!descriptor)
            return;
        u32 fields[7];
        std::memcpy(fields, descriptor, sizeof(fields));
        const u32 dst = fields[2], pitch = fields[3], width = fields[4], height = fields[5];
        if (!width || width > 256 || !height || height > 192 || (width & 3) || (height & 1) || pitch < width * 2 ||
            pitch > 2048 || (pitch & 1) || (dst & 1))
            return;
        if (const auto *src = mainSpan(g, dst, (height - 1) * pitch + 2 * width))
        {
            const bool valid = color && reconstruct<MovieColor::MODS>(g, {fields[0], fields[1]}, width,
                                                                       height, src, pitch, scratch);
            if (!valid) scratch.clear();
            const bool changedColor = rgba != scratch;
            const auto generation = surface.generation;
            surface.complete(src, pitch, width, height, g.NDS.NumFrames, &previous, changedColor);
            if (changedColor)
            {
                previousRGBA.swap(rgba);
                rgba.swap(scratch);
            }
            else if (surface.generation != generation)
                previousRGBA = rgba;
            if (valid && trace)
                std::fprintf(stderr, "movie-rgb888 ram %u %ux%u %016llx %016llx\n", g.NDS.NumFrames, width, height,
                    (unsigned long long)fingerprint(reinterpret_cast<const u8*>(surface.pixels.data()), width * height * 2),
                    (unsigned long long)fingerprint(reinterpret_cast<const u8*>(rgba.data()), width * height * 4));
        }
    }
};
struct MovieTexture
{
    u32 key = 0, width = 0, height = 0, lastSeen = 0;
    uint64_t generation = 0;
    bool confirmed = false;

    static bool matches(const GPU &g, u32 tex, const MovieSurface &image, bool requireOpaque = false)
    {
        const u32 stride = 8u << ((tex >> 20) & 7), height = 8u << ((tex >> 23) & 7);
        if (((tex >> 26) & 7) != 7 || stride < image.width || height < image.height)
            return false;
        const u32 base = (tex & 0xffff) << 3;
        if (base + 2 * ((image.height - 1) * stride + image.width) > 0x80000)
            return false;
        for (u32 y = 0; y < image.height; ++y)
        {
            const auto *row = image.pixels.data() + y * image.width;
            for (u32 x = 0; x < image.width; ++x)
                if ((requireOpaque && !(row[x] & 0x8000)) ||
                    g.ReadVRAM_Texture<u16>(base + 2 * (y * stride + x)) != row[x])
                    return false;
        }
        return true;
    }
};
// DSMD keeps eight packed reference pictures. Newly decoded tiles have 16x16
// signed IDCT samples per component, while a motion copy names a tile in the
// reference ring. Retain those samples' colors across exactly those copies.
struct DSMDColor
{
    static constexpr u32 TileSize = 16, Columns = 16, Tiles = 192;
    struct Frame
    {
        u32 address = 0, serial = 0;
        std::vector<u32> pixels; // tile-major
        std::array<bool, Tiles> valid{};
    };
    std::array<Frame, 8> frames;
    u32 context = 0;
    u32 lastScan = 0;
    bool searched = false;

    static const u8* span(const GPU& g, u32 addr, u32 bytes)
    {
        const auto& cpu = g.NDS.ARM9;
        if ((addr & cpu.DTCMMask) != cpu.DTCMBase) return mainSpan(g, addr, bytes);
        const u32 off = addr & (DTCMPhysicalSize - 1);
        return bytes <= DTCMPhysicalSize - off ? cpu.DTCM + off : nullptr;
    }
    static u32 word(const u8* p)
    {
        u32 v;
        std::memcpy(&v, p, 4);
        return v;
    }
    u32 locate(const GPU& g, u32 site)
    {
        constexpr u32 length = 0x194c;
        const auto& cpu = g.NDS.ARM9;
        const auto valid = [&](u32 off) {
            return off <= sizeof(cpu.ITCM) - length && fingerprint(cpu.ITCM + off, length) == 0x64227291ddfce185ull;
        };
        if (site && valid(site - 0xdc)) return site;
        if (site) *this = {};
        if (searched && g.NDS.NumFrames - lastScan < 60) return 0;
        searched = true;
        lastScan = g.NDS.NumFrames;
        for (u32 i = 0; i + length <= sizeof(cpu.ITCM); i += 4)
            if (word(cpu.ITCM + i) == 0xe58d0000 && valid(i)) return i + 0xdc;
        return 0;
    }
    void tile(const GPU& g, u32 site)
    {
        const auto& cpu = g.NDS.ARM9;
        const auto* player = span(g, cpu.R[10], 0x2f4);
        const auto* stack = span(g, cpu.R[13], 32);
        if (!player || !stack || word(player) != 256 || word(player + 4) != 192 ||
            word(player + 0x10) || word(player + 0x1c) != Columns || word(player + 0x20) != 12)
            return;
        const u32 x = cpu.R[11], y = word(stack);
        if (x >= Columns || y >= 12) return;
        if (context != cpu.R[10])
        {
            for (auto& frame : frames) frame.address = 0;
            context = cpu.R[10];
        }
        const u32 serial = word(player + 0x34);
        const u8* ring = player + 0x2b8;
        const u32 address = word(ring + (serial & 7) * 4);
        if (!mainSpan(g, address, Pixels * 2)) return;
        auto& out = frames[serial & 7];
        if (out.address != address || out.serial != serial || (x == 0 && y == 0))
        {
            out.address = address;
            out.serial = serial;
            out.valid.fill(false);
            out.pixels.resize(Pixels);
        }
        const u32 tile = y * Columns + x;
        auto* dst = out.pixels.data() + tile * 256;
        if (site != 0x2e4)
        {
            const auto* command = span(g, word(stack + 8), 4);
            if (!command) { out.valid[tile] = false; return; }
            const u32 index = (word(command) >> 8) & 255;
            const u32 delta = site == 0 ? (word(command) >> 16) & 255 : word(stack + 0x1c);
            const u32 source = serial - 1 - delta;
            const auto& ref = frames[source & 7];
            out.valid[tile] = index < Tiles && ref.address == word(ring + (source & 7) * 4) &&
                              ref.serial == source && ref.valid[index];
            if (out.valid[tile] && dst != ref.pixels.data() + 256 * index)
                std::copy_n(ref.pixels.data() + 256 * index, 256, dst);
            return;
        }
        const auto* luma = span(g, word(player + 0x2e8), 1024);
        const auto* cb = span(g, word(player + 0x2ec), 1024);
        const auto* cr = span(g, word(player + 0x2f0), 1024);
        out.valid[tile] = luma && cb && cr;
        if (!out.valid[tile]) return;
        for (unsigned i = 0; i < 256; ++i)
        {
            const int64_t l = int64_t(s32(word(luma + 4*i))) + 128;
            const int64_t u = s32(word(cb + 4*i)), v = s32(word(cr + 4*i));
            const auto channel = [](int64_t c) { return u32(std::clamp<int64_t>(c, 0, 255)); };
            dst[i] = 0xff000000u | channel(l + ((5743*v) >> 12)) |
                (channel(l - ((2924*v + 1409*u) >> 12)) << 8) | (channel(l + ((7257*u) >> 12)) << 16);
        }
    }
    u32 picture(u32 address, const u16* packed, std::vector<u32>& color) const
    {
        const auto it = std::find_if(frames.begin(), frames.end(), [address](const Frame& f) { return f.address == address; });
        if (it == frames.end() || it->pixels.empty()) return 0;
        color.resize(Pixels);
        u32 enhanced = 0;
        for (u32 tile = 0; tile < Tiles; ++tile)
        {
            const u32 first = tile / Columns * TileSize * 256 + tile % Columns * TileSize;
            bool valid = it->valid[tile];
            for (u32 y = 0; valid && y < TileSize; ++y)
                for (u32 x = 0; x < TileSize; ++x)
                {
                    const u32 c = it->pixels[tile*256 + y*TileSize + x];
                    const u16 q = ((c >> 3) & 31) | ((c >> 6) & 0x3e0) | ((c >> 9) & 0x7c00);
                    if (packed[first + y*256 + x] != q) { valid = false; break; }
                }
            enhanced += valid;
            for (u32 y = 0; y < TileSize; ++y)
            {
                auto* row = color.data() + first + y*256;
                if (valid) std::copy_n(it->pixels.data() + tile*256 + y*TileSize, TileSize, row);
                else for (u32 x = 0; x < TileSize; ++x)
                {
                    const u32 q = packed[first + y*256 + x];
                    row[x] = 0xff000000u | ((q & 31) << 3) | ((q & 0x3e0) << 6) | ((q & 0x7c00) << 9);
                }
            }
        }
        return enhanced;
    }
};
struct Surface
{
    std::array<uint64_t, Pixels / 64> covered{};
    std::array<u16, Pixels> complete;
    std::vector<u32> rgba;
    u32 writer = 0;
    uint64_t generation = 0;
    bool pending = false, ready = false;
    bool bitmap = false;
    u32 source = 0, lastComplete = 0, decoder = 0;
    bool opaque = false;
    void invalidate()
    {
        bitmap = false;
        source = 0;
        writer = 0;
        pending = ready = false;
    }
};
} // namespace

struct MovieDetector::State
{
    enum Stream { DSMD, VX, MODS, Bink, Kinds };
    struct File { u32 begin, end; Stream kind; };
    std::vector<File> files;
    const u8 *rom = nullptr;
    bool seen[Kinds]{};
    u32 lastRead[Kinds]{};
    bool recent(Stream kind, u32 frame) const { return seen[kind] && frame - lastRead[kind] <= 45; }

    static u32 word(const u8 *p)
    {
        u32 value;
        std::memcpy(&value, p, sizeof(value));
        return value;
    }
    void index(const u8 *image, u32 size)
    {
        rom = image;
        files.clear();
        std::fill_n(seen, Kinds, false);
        if (size < 0x50) return;
        const u32 at = word(image + 0x48), length = word(image + 0x4c);
        if ((length & 7) || length / 8 > 65536 || at > size || length > size - at) return;
        for (u32 i = 0; i < length; i += 8)
        {
            const u32 begin = word(image + at + i), end = word(image + at + i + 4);
            if (end > size || begin >= end || end - begin < 64) continue;
            const u8 *p = image + begin;
            if (!std::memcmp(p, "\xff\xe8" "DSMD\x00\x01\xc0\x00", 10) && word(p + 10) > 1)
                files.push_back({begin, end, DSMD});
            else if (!std::memcmp(p, "MODS", 4))
                files.push_back({begin, end, MODS});
            else if (!std::memcmp(p, "BIKi", 4) && word(p + 8) > 1 &&
                     word(p + 20) == 256 && word(p + 24) == 192 && word(p + 28) && word(p + 32))
                files.push_back({begin, end, Bink});
            else if (!std::memcmp(p, "VXDS", 4) && word(p + 4) > 1 && word(p + 8) == 256 &&
                     word(p + 12) == 192 && word(p + 16) >= 65536 && word(p + 16) <= 60 * 65536 &&
                     word(p + 40) >= 48 && word(p + 40) < end - begin)
                files.push_back({begin, end, VX});
        }
        std::sort(files.begin(), files.end(), [](const File &a, const File &b) { return a.begin < b.begin; });
    }
    // The libVX player keeps the destination, pitch, RGB staging buffer and decoder
    // handle together during an upload. The handle embeds the original 48-byte header.
    // Verify the header against a retail file and later compare every uploaded byte.
    u32 bitmapSource(GPU &g, u32 bank)
    {
        if (g.CaptureEnable) return 0;
        for (unsigned engine = 0; engine < 2; ++engine)
        {
            const auto *pages = engine ? g.VRAMMap_BBG : g.VRAMMap_ABG;
            const auto &e = engine ? g.GPU2D_B : g.GPU2D_A;
            if (pages[0] != (1u << bank) || (e.DispCnt & 0x30f07) != 0x10803 ||
                (e.BGCnt[3] & 0xdfc4) != 0x4084) continue;
            const u32 destination = engine ? 0x06200000 : 0x06000000;
            for (unsigned reg = 4; reg <= 11; ++reg)
            {
                const auto *record = mainSpan(g, g.NDS.ARM9.R[reg], 28);
                if (!record || word(record) != destination || word(record + 4) != 256 ||
                    !(word(record + 8) & 8)) continue;
                const u32 handle = word(record + 24), source = word(record + 20);
                const auto *decoder = mainSpan(g, handle, 52);
                if (!decoder || std::memcmp(decoder + 4, "VXDS", 4) || word(decoder + 12) != 256 ||
                    word(decoder + 16) != 192 || !mainSpan(g, source, 2 * Pixels)) continue;
                const auto *cart = g.NDS.GetNDSCart();
                if (!cart) return 0;
                if (rom != cart->GetROM()) index(cart->GetROM(), cart->GetROMLength());
                for (const auto &file : files)
                    if (file.kind == VX && !std::memcmp(rom + file.begin, decoder + 4, 48))
                    {
                        surfaces[bank].decoder = handle;
                        return source;
                    }
            }
        }
        return 0;
    }
    // The RGB converters store directly into temporarily mapped physical banks.
    // Keep completed pixels across remaps; resolve the consumer separately at draw time.
    struct ConvertedBank
    {
        MovieSurface image;
        std::vector<u32> rgba;
        std::array<u64, Pixels / 64> covered{};
        MoviePlanes planes;
        u32 start = 0, length = 0, base = 0, height = 0;
        bool pending = false;
    };
    std::array<ConvertedBank, 4> converted;
    std::array<MovieSurface, 2> presented;
    std::array<std::vector<u32>, 2> presentedRGBA;
    u32 presentedFrame[2]{};
    uint64_t presentedSourceGeneration[2]{};
    int presentedBank[2]{-1, -1};
    struct Converter { Stream kind; u32 length; u64 prefix, hash; };
    static constexpr Converter converters[] = {
        {VX, 1372, 0xe5727fe963ccd6f9ull, 0x88ab349e4227bb92ull},
        {MODS, 1472, 0xe5727fe963ccd6f9ull, 0xd8906e2c1c2ec015ull},
        {Bink, 580, 0x0266f6dfcbfd2bd2ull, 0xe3650231282e22ceull}
    };
    u32 findConverter(const GPU &g, u32 pc, const Converter &c) const
    {
        const auto &cpu = g.NDS.ARM9;
        const bool itcm = pc < cpu.ITCMSize;
        if (!itcm && (pc >> 24) != 2) return 0;
        const u32 mask = itcm ? sizeof(cpu.ITCM) - 1 : g.NDS.MainRAMMask;
        const u8 *mem = itcm ? cpu.ITCM : g.NDS.MainRAM;
        const u32 end = (pc & mask) & ~3u;
        for (u32 back = 0; back < c.length && back <= end; back += 4)
        {
            const u32 pos = end - back;
            if (c.length > mask + 1 - pos) continue;
            if (mem[pos + 3] == 0xe9 && fingerprint(mem + pos, 16) == c.prefix &&
                fingerprint(mem + pos, c.length) == c.hash) return (pc & ~mask) + pos;
        }
        return 0;
    }
    // Bink leaves unchanged blocks in the destination. Its RGB writer alone
    // cannot tell us that a picture has finished. Observe the verified outer
    // blitter returning to its caller with the restored guest stack pointer.
    MoviePlanes copyPlanes;
    u32 copyReturn = 0, copySP = 0, copyFunction = 0, copyLength = 0, copyWriter = 0;
    int copyBank = -1;
    u32 copyFrame = 0;
    static const u8 *stackSpan(const GPU &g, u32 sp, u32 size)
    {
        const auto &cpu = g.NDS.ARM9;
        if ((sp & cpu.DTCMMask) == cpu.DTCMBase)
        {
            const u32 offset = sp & (DTCMPhysicalSize - 1);
            return size <= DTCMPhysicalSize - offset ? cpu.DTCM + offset : nullptr;
        }
        return (sp >> 24) == 2 ? mainSpan(g, 0x02000000 + (sp & g.NDS.MainRAMMask), size) : nullptr;
    }
    bool armCopy(const GPU &g, unsigned bank)
    {
        const auto &cpu = g.NDS.ARM9;
        const u32 sp = cpu.R[13];
        const u8 *stack = stackSpan(g, sp, 0x434);
        if (!stack) return false;
        struct Blitter { u32 resume, length, descriptor, frameBytes; u64 hash; };
        // The incremental and full-image blitters call the same row converter.
        static constexpr Blitter blitters[] = {
            {0x400, 1340, 0x374, 0x408, 0xe002fb3d62ac4c70ull},
            {0x148, 0x25c, 0x350, 0x3e8, 0xf48f9dbc83ed2bb2ull},
        };
        const u32 resume = word(stack + 8);
        const u8* outer = stack + 44;
        for (const auto& layout : blitters)
        {
            const u32 caller = resume - layout.resume;
            const u8* code = mainSpan(g, caller, layout.length);
            if (!code || word(code) != 0xe92d4ff0 || fingerprint(code, layout.length) != layout.hash) continue;
            const u8* desc = outer + layout.descriptor;
            if (word(desc + 0x24) != 512 || word(desc + 0x2c) != 192 ||
                word(desc + 0x6c) != 0x06000000) return false;
            for (unsigned page = 0; page < 6; ++page)
                if (g.VRAMMap_ABG[page] != (1u << bank)) return false;
            const u32 ret = word(outer + layout.frameBytes - 4);
            if (!mainSpan(g, ret & ~1u, 4)) return false;
            const u32 pixel = (word(desc) - 0x06000000u) / 2;
            copyPlanes = {};
            if (pixel < Pixels && !(pixel & 1) && word(desc + 0x5c) == 256 && word(desc + 0x64) == 128)
            {
                const u32 uv = (pixel / 512) * 128 + (pixel % 256) / 2;
                copyPlanes = {word(desc + 4) - pixel, word(desc + 8) - uv, word(desc + 12) - uv};
            }
            copySP = sp + 44 + layout.frameBytes;
            copyReturn = ret & ~1u;
            copyFunction = caller;
            copyLength = layout.length;
            copyBank = int(bank);
            copyFrame = g.NDS.NumFrames;
            return true;
        }
        return false;
    }
    void retireCopy(GPU &g, u32 pc, u32 from)
    {
        if (copyBank < 0 || pc != copyReturn || g.NDS.ARM9.R[13] != copySP) return;
        const int bank = copyBank;
        copyBank = -1;
        copyReturn = 0;
        if (from - copyFunction >= copyLength || g.CaptureEnable) return;
        for (unsigned page = 0; page < 6; ++page)
            if (g.VRAMMap_ABG[page] != (1u << bank)) return;
        auto &s = converted[bank];

        s.base = 0;
        s.height = 192;
        s.image.complete(g.VRAM[bank], 512, 256, 192, g.NDS.NumFrames);
        const bool valid = colorEnabled && reconstruct<MovieColor::Bink>(
            g, copyPlanes, 256, 192, g.VRAM[bank], 512, colorScratch);
        publishColor(g, valid, s.image.pixels.data(), 192, s.rgba, s.image.generation);
    }
    bool trackConverted(GPU &g, u32 b, u32 offset, u32 bytes)
    {
        if (b >= converted.size()) return false;
        auto &s = converted[b];
        const auto &cpu = g.NDS.ARM9;
        const u32 pc = cpu.R[15], now = g.NDS.NumFrames;
        const bool arm = !g.NDS.CurCPU && !(g.NDS.CPUStop & CPUStop_DMA9) && !(cpu.CPSR & 0x20);
        if (copyBank == int(b))
        {
            if (arm && pc - copyWriter < converters[2].length) return false;
            if (offset < 2 * Pixels)
            {
                copyBank = -1;
                copyReturn = 0;
                s.image.valid = false;
            }
        }
        if (arm && recent(Bink, now) && (pc - copyWriter < converters[2].length || !(offset & 0x1ff)))
        {
            const u32 writer = findConverter(g, pc, converters[2]);
            if (writer && armCopy(g, b)) { copyWriter = writer; return false; }
        }
        if (s.pending && offset == s.base) s.pending = false;
        if (!(arm && s.pending && pc - s.start < s.length))
        {
            // The movie players allocate their source on a graphics block boundary.
            if (arm && !(offset & 0x1fff))
            {
                for (const auto &c : converters)
                {
                    if (c.kind == Bink || !recent(c.kind, now)) continue;
                    const auto *stack = stackSpan(g, cpu.R[13], 28);
                    if (!stack || word(stack + 16) != 512 || word(stack + 20) != 256) continue;
                    const u32 h = word(stack + 24);
                    if (h < 2 || h > 192 || (h & 1) || word(stack) != h || offset + h * 512 > 0x20000) continue;
                    const u32 start = findConverter(g, pc, c);
                    if (!start) continue;
                    if (s.base != offset || s.height != h || s.start != start) s.image.valid = false;
                    // Both identified converters have loaded the first chroma pair
                    // at this store. MODS post-increments r1 by one, VX by two.
                    s.planes = {cpu.R[0] - 256, cpu.R[1] - (c.kind == VX ? 2u : 1u)};
                    s.start = start;
                    s.length = c.length;
                    s.base = offset;
                    s.height = h;
                    s.pending = true;
                    s.covered.fill(0);
                    break;
                }
            }
            if (!arm || !s.pending || pc - s.start >= s.length)
            {
                if (offset < s.base + s.height * 512 && offset + bytes > s.base)
                {
                    s.pending = false;
                    s.image.valid = false;
                }
                return false;
            }
        }
        const u32 pos = offset - s.base, size = s.height * 512;
        if (!bytes || ((pos | bytes) & 1) || pos >= size || bytes > size - pos) return false;
        for (u32 first = pos / 2, end = (pos + bytes) / 2; first < end;)
        {
            const u32 bit = first % 64, count = std::min(end - first, 64 - bit);
            s.covered[first / 64] |= (~u64{} >> (64 - count)) << bit;
            first += count;
        }
        const auto end = s.covered.begin() + size / 128;
        if (*(end - 1) != ~u64{} || !std::all_of(s.covered.begin(), end, [](u64 v){ return v == ~u64{}; })) return false;
        s.image.complete(g.VRAM[b] + s.base, 512, 256, s.height, now);
        // A direct LCDC writer is also observed by write() on this same store.
        const bool vx = s.length == converters[0].length;
        bool valid = false;
        if (colorEnabled)
        {
            const auto* retail = g.VRAM[b] + s.base;
            // The JIT may expose r0 on either side of a post-incremented load.
            auto planes = s.planes;
            for (unsigned i = 0; i < 2 && !valid; ++i, --planes.y)
                valid = vx ? reconstruct<MovieColor::VX>(g, planes, 256, s.height, retail, 512, colorScratch)
                           : reconstruct<MovieColor::MODS>(g, planes, 256, s.height, retail, 512, colorScratch);
            if (!valid && !vx)
                valid = reconstructMovie(g, b, s.base, s.height, s.start, s.image.pixels.data(), colorScratch);
        }
        publishColor(g, valid, s.image.pixels.data(), s.height, s.rgba, s.image.generation);
        s.pending = false;
        return true;
    }
    struct BitmapOutput
    {
        MovieSurface image;
        std::vector<u32> rgba;
        bool latched = false;
        int bank = -1;
        u64 generation = 0;
    };
    std::array<BitmapOutput, 2> bitmaps;
    MovieTexture texture;
    std::array<Surface, 4> surfaces;
    MovieSurface displayed;
    std::vector<u32> displayedRGBA, colorScratch, candidateColor;
    bool colorEnabled = true;
    const bool traceRGB = std::getenv("MELONDS_MOVIE_TRACE") != nullptr;

    void updateColor(const GPU& g, unsigned bank, u32 base, u32 height, u32 writer,
                     const u16* retail, std::vector<u32>& rgba, uint64_t& generation)
    {
        const bool valid = writer && colorEnabled && reconstructMovie(g, bank, base, height, writer, retail, colorScratch);
        publishColor(g, valid, retail, height, rgba, generation);
    }

    void publishColor(const GPU& g, bool valid, const u16* retail, u32 height,
                      std::vector<u32>& rgba, uint64_t& generation)
    {
        if (valid)
        {
            if (rgba != colorScratch)
            {
                rgba.swap(colorScratch);
                ++generation;
            }
            if (traceRGB)
                std::fprintf(stderr, "movie-rgb888 verified %u %016llx %016llx\n", g.NDS.NumFrames,
                    (unsigned long long)fingerprint(reinterpret_cast<const u8*>(retail), height * 512),
                    (unsigned long long)fingerprint(reinterpret_cast<const u8*>(rgba.data()), height * 1024));
        }
        else if (!rgba.empty())
        {
            rgba.clear();
            ++generation;
        }
    }
    DSMDColor dsmd;
    RamMovieDetector ram;
    int shownBank = -1, cachedBank = -1;
    uint64_t cachedGeneration = 0;
    static int front(const GPU &g)
    {
        const u32 reg = g.GPU2D_A.DispCnt;
        const int b = (reg >> 18) & 3;
        return ((reg >> 16) & 3) == 2 && !g.CaptureEnable && (g.VRAMMap_LCDC & (1u << b)) ? b : -1;
    }
    void invalidate(unsigned b)
    {
        if (b >= surfaces.size())
            return;
        surfaces[b].invalidate();
        for (auto &output : bitmaps)
            if (output.bank == int(b)) output.bank = -1;
        if (cachedBank == int(b))
            cachedBank = -1;
        if (shownBank == int(b))
            shownBank = -1;
    }
    void reset()
    {
        for (auto &s : surfaces)
            s.invalidate();
        cachedBank = -1;
        shownBank = -1;
    }
    void write(GPU &g, u32 b, u32 offset, u32 bytes, bool convertedThisWrite)
    {
        if (b >= surfaces.size() || offset >= 2 * Pixels)
            return;
        auto &s = surfaces[b];
        const int current = front(g);
        const u32 now = g.NDS.NumFrames;
        if (!offset && current < 0)
            s.source = g.NDS.CurCPU == 0 && !(g.NDS.CPUStop & CPUStop_DMA9) ? bitmapSource(g, b) : 0;
        const bool bitmap = current < 0 && s.source && (!offset || s.pending);
        if (!bitmap && (current < 0 || !(g.VRAMMap_LCDC & (1u << b))))
        {
            s.invalidate();
            return;
        }
        if (g.NDS.CurCPU != 0 || (g.NDS.CPUStop & CPUStop_DMA9))
        {
            s.invalidate();
            return;
        }
        const u32 pc = g.NDS.ARM9.R[15];
        if (!offset)
        {
            const auto found = bitmap ? pc : identify(g, pc);
            if (!found)
            {
                s.invalidate();
                return;
            }
            if (s.writer != found)
                s.ready = false;
            s.bitmap = bitmap;
            s.writer = found;
            s.covered.fill(0);
            s.pending = true;
        }
        if (!s.pending || s.bitmap != bitmap || (!bitmap && (pc < s.writer || pc - s.writer >= ConverterSize)) || !bytes || ((offset | bytes) & 1) ||
            bytes > 2 * Pixels - offset)
        {
            s.invalidate();
            return;
        }
        // Mark a complete write with one mask in the common aligned word case.
        unsigned first = offset / 2, end = (offset + bytes) / 2;
        while (first < end)
        {
            const unsigned word = first / 64, bit = first % 64;
            const unsigned count = std::min(end - first, 64 - bit);
            s.covered[word] |= (~uint64_t{0} >> (64 - count)) << bit;
            first += count;
        }
        if (s.covered.back() != ~uint64_t{0} ||
            !std::all_of(s.covered.begin(), s.covered.end(), [](uint64_t v) { return v == ~uint64_t{0}; }))
            return;
        if (bitmap)
        {
            const auto *source = mainSpan(g, s.source, 2 * Pixels);
            if (!source || std::memcmp(source, g.VRAM[b], 2 * Pixels))
            {
                s.invalidate();
                return;
            }
        }
        // Bitmap consumers keep their last completed surface while the producer writes the next one.
        if (!s.ready || std::memcmp(s.complete.data(), g.VRAM[b], Pixels * 2))
        {
            std::memcpy(s.complete.data(), g.VRAM[b], Pixels * 2);
            s.opaque = bitmap && std::all_of(s.complete.begin(), s.complete.end(), [](u16 px) { return px & 0x8000; });
            ++s.generation;
        }
        const auto& convertedBank = converted[b];
        if (convertedThisWrite && !bitmap && !convertedBank.base && convertedBank.height == 192 &&
            convertedBank.start == s.writer)
        {
            if (s.rgba != convertedBank.rgba) { s.rgba = convertedBank.rgba; ++s.generation; }
        }
        else if (bitmap)
        {
            // The VX player can queue an RGB picture before uploading it.
            // Its decoder owns parallel arrays of five luma/chroma buffers.
            bool valid = false;
            if (const auto* decoder = colorEnabled ? mainSpan(g, s.decoder, 0xc0) : nullptr)
            {
                const auto* ys = mainSpan(g, word(decoder + 0xb8), 20);
                const auto* cs = mainSpan(g, word(decoder + 0xbc), 20);
                for (u32 i = 0; ys && cs && i < 5; ++i)
                {
                    auto& candidate = valid ? candidateColor : colorScratch;
                    if (!reconstruct<MovieColor::VX>(g, {word(ys + 4*i), word(cs + 4*i)}, 256, 192,
                                                     g.VRAM[b], 512, candidate)) continue;
                    if (valid && candidate != colorScratch)
                    {
                        // Distinct source colors quantize to the same queued picture.
                        valid = false;
                        break;
                    }
                    valid = true;
                }
            }
            publishColor(g, valid, s.complete.data(), 192, s.rgba, s.generation);
        }
        else
            updateColor(g, b, 0, 192, s.writer, s.complete.data(), s.rgba, s.generation);
        s.lastComplete = now;
        s.ready = true;
        s.pending = false;
    }
};

MovieDetector::MovieDetector() : Data(std::make_unique<State>())
{
}
MovieDetector::~MovieDetector() = default;
bool MovieDetector::Configure(bool textures)
{
    // Keep the RGB555 reference mode available to the renderer replay harness.
    const char* override = std::getenv("MELONDS_MOVIE_RGB888");
    const bool enabled = !override || std::strcmp(override, "0") != 0;
    if (Data->colorEnabled == enabled && TexturesEnabled == textures) return false;
    TexturesEnabled = textures;
    Data->colorEnabled = enabled;
    return true;
}
void MovieDetector::Reset()
{
    Data->reset();
    Data->copyBank = -1;
    CopyReturn = Data->copyReturn = Data->copyWriter = 0;
    for (auto &b : Data->converted) { b.pending = false; b.image.valid = false; }
    for (auto &p : Data->presented) p.valid = false;
    std::fill_n(Data->presentedBank, 2, -1);
    for (auto &output : Data->bitmaps)
    {
        output.bank = -1;
        output.image.valid = false;
    }
    Data->rom = nullptr;
    std::fill_n(Data->seen, State::Kinds, false);
    Data->displayed.valid = false;
    Data->texture = {};
    Data->dsmd = {};
    DSMDTileSite = 0;
    Data->ram.reset();
    PreviousPC = ReturnSite = Data->ram.returnSite = 0;
    WatchRAM = TexturesEnabled;
}
void MovieDetector::CaptureWrite(unsigned bank)
{
    if (bank >= Data->converted.size()) return;
    auto &s = Data->converted[bank];
    s.pending = false;
    s.image.valid = false;
    if (Data->copyBank == int(bank))
    {
        Data->copyBank = -1;
        CopyReturn = Data->copyReturn = 0;
    }
}

void MovieDetector::BankMapping(u32 bank)
{
    Data->invalidate(bank);
}
void MovieDetector::Write(GPU &g, u32 bank, u32 offset, u32 bytes)
{
    const bool converted = Data->trackConverted(g, bank, offset, bytes);
    CopyReturn = Data->copyReturn;
    Data->write(g, bank, offset, bytes, converted);
}
void MovieDetector::ObserveDSMD(GPU& g, u32 site)
{
    Data->dsmd.tile(g, site);
}
void MovieDetector::ObserveReturn(GPU &g, u32 pc, u32 from)
{
    if (CopyReturn == pc) { Data->retireCopy(g, pc, from); CopyReturn = Data->copyReturn; }
    if (!WatchRAM) return;
    Data->ram.dispatch(g, pc, from, Data->colorEnabled, Data->traceRGB);
    ReturnSite = Data->ram.returnSite;
}
void MovieDetector::CardRead(const u8 *rom, u32 size, u32 address, u32 frame)
{
    auto &d = *Data;
    if (d.rom != rom) d.index(rom, size);
    auto it = std::upper_bound(d.files.begin(), d.files.end(), address,
                               [](u32 addr, const State::File &f) { return addr < f.begin; });
    if (it == d.files.begin()) return;
    --it;
    if (address >= it->end) return;

    d.seen[it->kind] = true;
    d.lastRead[it->kind] = frame;
}
void MovieDetector::CompletedDMA(GPU &g, u32 source, u32 destination, u32 bytes)
{
    auto &d = *Data;
    const int b = State::front(g);
    if (b < 0 || !d.recent(State::DSMD, g.NDS.NumFrames) || bytes != 2 * Pixels ||
        destination != 0x06800000u + u32(b) * 0x20000 || g.VCount < 192) return;
    const auto *src = mainSpan(g, source, bytes);
    if (!src || std::memcmp(src, g.VRAM[b], bytes)) return;
    auto &s = d.surfaces[b];
    if (!s.ready || std::memcmp(s.complete.data(), src, bytes))
    {
        std::memcpy(s.complete.data(), src, bytes);
        ++s.generation;
    }
    const u32 tiles = DSMDTileSite ? d.dsmd.picture(source, s.complete.data(), d.colorScratch) : 0;
    if (d.traceRGB && DSMDTileSite)
        std::fprintf(stderr, "movie-rgb888 dsmd-tiles %u %u/%u\n", g.NDS.NumFrames, tiles, DSMDColor::Tiles);
    d.publishColor(g, tiles != 0, s.complete.data(), 192, s.rgba, s.generation);
    s.bitmap = false;
    s.ready = true;
}
MoviePicture MovieDetector::Converted(const GPU &g, unsigned bank, u32 &base) const
{
    if (bank >= Data->converted.size() || g.CaptureEnable) return {};
    const auto &s = Data->converted[bank];
    if (!s.image.valid || g.NDS.NumFrames - s.image.refresh > 30) return {};
    base = s.base;
    return {s.image.pixels.data(), 256, s.height, s.image.generation, s.rgba.empty() ? nullptr : s.rgba.data()};
}

MoviePicture MovieDetector::Present(const GPU &g, unsigned engine, unsigned bank, bool relatch)
{
    u32 base;
    const auto image = Converted(g, bank, base);
    if (!image.pixels || engine >= 2) return {};
    auto &s = Data->presented[engine];
    if (relatch || Data->presentedBank[engine] != int(bank) || Data->presentedFrame[engine] != g.NDS.NumFrames || !s.valid)
    {
        if (!s.valid || Data->presentedBank[engine] != int(bank) ||
            Data->presentedSourceGeneration[engine] != image.generation)
        {
            s.complete(reinterpret_cast<const u8 *>(image.pixels), 512, image.width, image.height, g.NDS.NumFrames);
            const auto& color = Data->converted[bank].rgba;
            if (Data->presentedRGBA[engine] != color)
            {
                Data->presentedRGBA[engine] = color;
                ++s.generation;
            }
            Data->presentedSourceGeneration[engine] = image.generation;
        }
        Data->presentedFrame[engine] = g.NDS.NumFrames;
        Data->presentedBank[engine] = bank;
    }
    return {s.pixels.data(), s.width, s.height, s.generation,
            Data->presentedRGBA[engine].empty() ? nullptr : Data->presentedRGBA[engine].data()};
}
MoviePicture MovieDetector::Bitmap(const GPU &g, unsigned engine, u32 &bank)
{
    auto &d = *Data;
    auto &output = d.bitmaps[engine];
    // Hybrid may first consume this LCD after a VBlank upload has completed.
    // Latch at that first draw so every later band uses the same guest picture.
    if (!output.latched)
    {
        output.latched = true;
        const u32 mask = engine ? g.VRAMMap_BBG[0] : g.VRAMMap_ABG[0];
        int selected = -1;
        for (unsigned b = 0; b < d.surfaces.size(); ++b)
        {
            const auto &surface = d.surfaces[b];
            if (mask != (1u << b) || !surface.bitmap || !surface.ready || !surface.opaque ||
                g.NDS.NumFrames - surface.lastComplete > 30) continue;
            selected = int(b);
            if (output.bank != selected || output.generation != surface.generation)
            {
                output.image.complete(reinterpret_cast<const u8 *>(surface.complete.data()), 512, 256, 192, g.NDS.NumFrames);
                if (output.rgba != surface.rgba)
                {
                    output.rgba = surface.rgba;
                    ++output.image.generation;
                }
                output.generation = surface.generation;
            }
            break;
        }
        output.bank = selected;
    }
    if (output.bank < 0 || !d.surfaces[output.bank].ready) return {};
    bank = output.bank;
    return {output.image.pixels.data(), 256, 192, output.image.generation,
            output.rgba.empty() ? nullptr : output.rgba.data()};
}
void MovieDetector::BeginFrame(GPU &g)
{
    auto &d = *Data;
    if (d.colorEnabled && d.recent(State::DSMD, g.NDS.NumFrames))
        DSMDTileSite = d.dsmd.locate(g, DSMDTileSite);
    else if (DSMDTileSite)
    {
        DSMDTileSite = 0;
        d.dsmd = {};
    }
    if (d.copyBank >= 0 && g.NDS.NumFrames - d.copyFrame > 5)
    {
        d.converted[d.copyBank].image.valid = false;
        d.copyBank = -1;
        CopyReturn = d.copyReturn = 0;
    }
    const int bank = State::front(g);
    d.shownBank = -1;
    WatchRAM = TexturesEnabled;
    if (d.ram.surface.valid && g.NDS.NumFrames - d.ram.surface.refresh > 30)
        d.ram.surface.valid = d.ram.previous.valid = false;
    for (auto &output : d.bitmaps)
        output.latched = false;
    if (bank < 0)
    {
        for (unsigned b = 0; b < d.surfaces.size(); ++b)
            if (!d.surfaces[b].bitmap) d.invalidate(b);
        d.cachedBank = -1;
        return;
    }
    const auto &s = d.surfaces[bank];
    if (s.ready)
    {
        WatchRAM = TexturesEnabled && g.GPU3D.RenderNumPolygons != 0;
        if (d.cachedBank != bank || d.cachedGeneration != s.generation)
        {
            d.displayed.complete(reinterpret_cast<const u8 *>(s.complete.data()), 512, 256, 192, g.NDS.NumFrames);
            if (d.displayedRGBA != s.rgba)
            {
                d.displayedRGBA = s.rgba;
                ++d.displayed.generation;
            }
            d.cachedBank = bank;
            d.cachedGeneration = s.generation;
        }
        d.shownBank = bank;
    }
}
MoviePicture MovieDetector::Display(const GPU &g, u32 bank) const
{
    const auto &d = *Data;
    if (d.shownBank != int(bank) || State::front(g) != int(bank) || !d.displayed.valid || !d.surfaces[bank].ready)
        return {};
    return {d.displayed.pixels.data(), 256, 192, d.displayed.generation,
            d.displayedRGBA.empty() ? nullptr : d.displayedRGBA.data()};
}
MovieTextureAtlas MovieDetector::TextureAtlas(const GPU &g) const
{
    if (!TexturesEnabled) return {};
    const auto &d = *Data;
    const auto &binding = d.texture;
    const u32 now = g.NDS.NumFrames;
    if (!binding.confirmed || now - binding.lastSeen > 15)
        return {};
    const u32 width = TextureWidth(binding.key), height = TextureHeight(binding.key);
    if (binding.width > width || binding.height >= height)
        return {};
    for (const auto *pic : {&d.ram.surface, &d.ram.previous})
    {
        if (!pic->valid || now - pic->refresh > 15 || pic->width != binding.width ||
            pic->height != binding.height || !MovieTexture::matches(g, binding.key, *pic, true))
            continue;
        // Alpha padding and binary-alpha classification can depend on the entire sheet.
        const u32 base = (binding.key & 0xffff) << 3;
        if (base + width * height * 2 > 0x80000)
            return {};
        for (u32 y = 0; y < height; ++y)
            for (u32 x = y < binding.height ? binding.width : 0; x < width; ++x)
                if (!(g.ReadVRAM_Texture<u16>(base + 2 * (y * width + x)) & 0x8000))
                    return {};
        return {binding.key, binding.height};
    }
    return {};
}

// With equal W, an axis-aligned rectangle with matching opposite UV edges
// has affine texture coordinates. Bound both renderer interpolation rounding
// and the rounded center vertex used by the classic OpenGL triangle fan.
static bool AffineArtworkSteps(const Polygon& poly, TextureRowBandFilter& filter)
{
    if (poly.NumVertices != 4 || poly.Type != 0 || poly.Degenerate)
        return false;
    s32 dx[4], dy[4], du[4], dv[4];
    for (unsigned i = 0; i < 4; ++i)
    {
        const auto& a = *poly.Vertices[i];
        const auto& b = *poly.Vertices[(i + 1) % 4];
        if (poly.FinalW[i] <= 0 || poly.FinalW[i] != poly.FinalW[0])
            return false;
        for (unsigned axis = 0; axis < 2; ++axis)
            if (a.HiresPosition[axis] != a.FinalPosition[axis] * 16)
                return false;
        dx[i] = b.FinalPosition[0] - a.FinalPosition[0];
        dy[i] = b.FinalPosition[1] - a.FinalPosition[1];
        du[i] = b.TexCoords[0] - a.TexCoords[0];
        dv[i] = b.TexCoords[1] - a.TexCoords[1];
        if ((dx[i] == 0) == (dy[i] == 0))
            return false;
    }
    if ((dx[0] == 0) == (dx[1] == 0))
        return false;
    filter.StepUV = filter.StepV = 0;
    for (unsigned i = 0; i < 2; ++i)
    {
        const int pixels = std::abs(dx[i]) + std::abs(dy[i]);
        if (pixels < 4 || dx[i] != -dx[i+2] || dy[i] != -dy[i+2] ||
            du[i] != -du[i+2] || dv[i] != -dv[i+2])
            return false;
        const u32 u = (std::abs(du[i]) + pixels - 1) / pixels;
        const u32 v = (std::abs(dv[i]) + pixels - 1) / pixels;
        filter.StepUV = std::max(filter.StepUV, 2 * (u + v) + 4);
        filter.StepV = std::max(filter.StepV, 2 * v + 2);
    }
    return true;
}

u32 MovieTextureAtlas::ArtworkParam(const Polygon &poly, unsigned filteredScale, unsigned minMipDimension,
                                   Gradients gradients, bool nativeProjection) const
{
    const u32 param = poly.TexParam;
    if (!key || (param & 0x1ff0ffff) != key || !poly.NumVertices)
        return param;
    const u32 height = TextureHeight(param);
    s32 low = height * 16, high = 0;
    for (u32 i = 0; i < poly.NumVertices; ++i)
    {
        const s32 v = poly.Vertices[i]->TexCoords[1];
        low = std::min(low, v);
        high = std::max(high, v);
    }
    if (low < s32(movieHeight * 16) || high >= s32(height * 16))
        return param;

    if (!filteredScale)
        return TextureRowBandParam(param, low, high);
    if (poly.Degenerate || poly.Type != 0 || poly.NumVertices < 3)
        return param;

    TextureRowBandFilter filter {0, 0, filteredScale, minMipDimension};
    if (!nativeProjection || !AffineArtworkSteps(poly, filter))
    {
        // The compute rasterizers take finite differences between covered
        // pixels. Even under perspective, both endpoints lie in the UV range.
        // GL fragment helper invocations can extrapolate beyond the polygon.
        if (gradients == Gradients::FragmentQuad)
            return param;
        s32 lowU = poly.Vertices[0]->TexCoords[0], highU = lowU;
        for (u32 i = 0; i < poly.NumVertices; ++i)
        {
            if (poly.FinalW[i] <= 0) return param;
            lowU = std::min<s32>(lowU, poly.Vertices[i]->TexCoords[0]);
            highU = std::max<s32>(highU, poly.Vertices[i]->TexCoords[0]);
        }
        filter.StepV = high - low + 2;
        filter.StepUV = 2 * (highU - lowU + filter.StepV + 2);
    }
    return TextureRowBandParam(param, low, high, &filter);
}

MoviePicture MovieDetector::Texture(const GPU &g, const Polygon &poly)
{
    if (!TexturesEnabled) return {};
    auto &d = *Data;
    const u32 tex = poly.TexParam & 0x1ff0ffff;
    if (((tex >> 26) & 7) != 7 || !d.ram.surface.valid)
        return {};
    auto &binding = d.texture;
    const u32 now = g.NDS.NumFrames;
    for (const auto *pic : {&d.ram.surface, &d.ram.previous})
    {
        if (!pic->valid || now - pic->refresh > 15)
            continue;
        // Only replace polygons sampling the active rectangle of a padded sheet.
        bool inside = true;
        for (unsigned i = 0; i < poly.NumVertices; ++i)
        {
            const auto *uv = poly.Vertices[i]->TexCoords;
            if (uv[0] < 0 || uv[1] < 0 || uv[0] > int(pic->width * 16) || uv[1] > int(pic->height * 16))
                inside = false;
        }
        if (!inside || !MovieTexture::matches(g, tex, *pic))
            continue;
        if (binding.key != tex || binding.width != pic->width || binding.height != pic->height ||
            now - binding.lastSeen > 15)
            binding.confirmed = false;
        else if (binding.generation != pic->generation)
            binding.confirmed = true;
        binding.key = tex;
        binding.width = pic->width;
        binding.height = pic->height;
        binding.generation = pic->generation;
        binding.lastSeen = now;
        if (binding.confirmed)
        {
            // A packed texture cannot identify which source was uploaded when only
            // low bits differ between two still-eligible decoder buffers.
            const auto& prev = d.ram.previous;
            if (pic == &d.ram.surface && prev.valid && now - prev.refresh <= 15 &&
                prev.width == pic->width && prev.height == pic->height &&
                std::equal(pic->pixels.begin(), pic->pixels.begin() + pic->width * pic->height, prev.pixels.begin()) &&
                d.ram.rgba != d.ram.previousRGBA) return {};
            const auto& color = pic == &d.ram.surface ? d.ram.rgba : d.ram.previousRGBA;
            return {pic->pixels.data(), pic->width, pic->height, pic->generation, color.empty() ? nullptr : color.data()};
        }
        break;
    }
    return {};
}
} // namespace melonDS
