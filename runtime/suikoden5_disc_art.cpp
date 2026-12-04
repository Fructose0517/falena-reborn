// The game's window art read from the player's disc image, for the window-drawn dialogs when the HD
// texture pack is off or missing (DEVLOG "Window-drawn UI without the HD pack: findings", "Window art
// from the disc"). Read once, on the window thread, at the first dialog; nothing per frame.
//
// - The disc holds DATA.PAK, a CRI CVM whose ISO-9660 volume starts 0x1800 bytes in.
// - Three of its files hold the art: COMMON2/GM_WAKU01.ROM (texture "waku01", the window frame,
//   64x128 8-bit), NENTRY/N_ENT.ROM ("n_cursor01", the selection bar, 32x32 8-bit) and
//   COMMON/L_FNT.ROM (a "\0nib" container; its first font is a 16-colour palette at 0x40 and
//   256x256 4-bit pixels at 0x80, low nibble first).
// - A .ROM starts with "\0mor", a compression tag at +8 ("\0epb": Philip Gage's byte pair
//   encoding, as the game's 0x220690; "\0non": stored), the unpacked size at +0x0C, data at +0x40.
// - Textures are RenderWare texture dictionaries ("\0dxt"): pixels in row order, palette in index
//   order with 0-255 alpha. The font's palette is on the PS2's 0-128 scale.
// Every size, name and offset is checked: another disc version keeps the plain panels.
#include "ps2_runtime.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

struct SuikodenDiscImage
{
    int width = 0, height = 0;
    std::vector<uint8_t> rgba; // alpha 0-255
};

namespace
{
    constexpr uint64_t kSector = 2048;
    constexpr uint64_t kCvmVolume = 0x1800;   // the ISO volume inside DATA.PAK
    constexpr uint32_t kMaxRom = 4u << 20;    // the three files are 2 KB to 300 KB

    uint32_t u32(const std::vector<uint8_t> &d, size_t o)
    {
        uint32_t v;
        std::memcpy(&v, d.data() + o, 4);
        return v;
    }

    struct Iso
    {
        std::ifstream in;

        bool read(uint64_t offset, size_t size, std::vector<uint8_t> &out)
        {
            out.resize(size);
            in.clear();
            in.seekg(std::streamoff(offset));
            in.read(reinterpret_cast<char *>(out.data()), std::streamsize(size));
            return size_t(in.gcount()) == size;
        }

        // Byte offset and size of PATH ("A/B.ROM") in the ISO-9660 volume starting at BASE.
        bool find(uint64_t base, const std::string &path, uint64_t &offset, uint32_t &size)
        {
            std::vector<uint8_t> pvd;
            if (!read(base + 16 * kSector, kSector, pvd) || pvd[0] != 1 || std::memcmp(pvd.data() + 1, "CD001", 5) != 0)
                return false;
            uint32_t lba = u32(pvd, 156 + 2), length = u32(pvd, 156 + 10);
            size_t start = 0;
            while (start <= path.size())
            {
                const size_t slash = path.find('/', start);
                const std::string part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
                start = slash == std::string::npos ? path.size() + 1 : slash + 1;
                std::vector<uint8_t> dir;
                if (length == 0 || length > (1u << 20) || !read(base + uint64_t(lba) * kSector, length, dir))
                    return false;
                bool found = false;
                for (size_t i = 0; i + 33 < dir.size();)
                {
                    const uint8_t recordLength = dir[i];
                    if (recordLength == 0) // records do not cross sectors
                    {
                        i = (i / kSector + 1) * kSector;
                        continue;
                    }
                    if (i + recordLength > dir.size() || recordLength < 34)
                        return false;
                    const uint8_t nameLength = dir[i + 32];
                    std::string name(reinterpret_cast<const char *>(dir.data() + i + 33), std::min<size_t>(nameLength, recordLength - 33));
                    if (const size_t semi = name.find(';'); semi != std::string::npos)
                        name.resize(semi);
                    bool same = name.size() == part.size();
                    for (size_t k = 0; same && k < name.size(); ++k)
                        same = std::toupper(static_cast<unsigned char>(name[k])) == std::toupper(static_cast<unsigned char>(part[k]));
                    if (same)
                    {
                        lba = u32(dir, i + 2);
                        length = u32(dir, i + 10);
                        found = true;
                        break;
                    }
                    i += recordLength;
                }
                if (!found)
                    return false;
            }
            offset = base + uint64_t(lba) * kSector;
            size = length;
            return true;
        }
    };

    // Philip Gage's byte pair encoding, block after block, as the game's 0x220690.
    bool bpe(const std::vector<uint8_t> &src, size_t pos, uint32_t outSize, std::vector<uint8_t> &out)
    {
        out.clear();
        out.reserve(outSize);
        uint8_t left[256], right[256], stack[512];
        auto next = [&](uint8_t &v) { if (pos >= src.size()) return false; v = src[pos++]; return true; };
        while (out.size() < outSize && pos < src.size())
        {
            for (int i = 0; i < 256; ++i)
            {
                left[i] = uint8_t(i);
                right[i] = 0;
            }
            int c = 0;
            uint8_t count;
            if (!next(count))
                return false;
            for (;;)
            {
                int n = count;
                if (n > 127)
                {
                    c += n - 127;
                    n = 0;
                }
                if (c == 256)
                    break;
                if (c > 256)
                    return false;
                for (int k = 0; k <= n; ++k, ++c)
                {
                    if (c >= 256 || !next(left[c]))
                        return false;
                    if (left[c] != c && !next(right[c]))
                        return false;
                }
                if (c == 256)
                    break;
                if (!next(count))
                    return false;
            }
            uint8_t hi, lo;
            if (!next(hi) || !next(lo))
                return false;
            for (int size = (hi << 8) | lo; size > 0; --size)
            {
                int top = 0;
                if (!next(stack[top++]))
                    return false;
                while (top > 0)
                {
                    const uint8_t x = stack[--top];
                    if (x == left[x])
                    {
                        if (out.size() >= outSize)
                            return false;
                        out.push_back(x);
                    }
                    else
                    {
                        if (top + 2 > int(sizeof(stack)))
                            return false;
                        stack[top++] = right[x];
                        stack[top++] = left[x];
                    }
                }
            }
        }
        return out.size() == outSize;
    }

    bool loadRom(Iso &iso, uint64_t volume, const char *path, std::vector<uint8_t> &out, std::string &why)
    {
        uint64_t offset = 0;
        uint32_t size = 0;
        std::vector<uint8_t> rom;
        if (!iso.find(volume, path, offset, size))
            return why = std::string(path) + " not found", false;
        if (size < 0x40 || size > kMaxRom || !iso.read(offset, size, rom) || std::memcmp(rom.data(), "\0mor", 4) != 0)
            return why = std::string(path) + ": not a ROM file", false;
        const uint32_t unpacked = u32(rom, 0x0C);
        if (unpacked == 0 || unpacked > kMaxRom)
            return why = std::string(path) + ": bad size", false;
        if (std::memcmp(rom.data() + 8, "\0epb", 4) == 0)
        {
            if (!bpe(rom, 0x40, unpacked, out))
                return why = std::string(path) + ": could not unpack", false;
            return true;
        }
        if (std::memcmp(rom.data() + 8, "\0non", 4) == 0 && size >= 0x40 + uint64_t(unpacked))
        {
            out.assign(rom.begin() + 0x40, rom.begin() + 0x40 + unpacked);
            return true;
        }
        return why = std::string(path) + ": unknown packing", false;
    }

    // The texture NAME of a "\0dxt" file, which must be WIDTH x HEIGHT with 8-bit pixels.
    bool texture(const std::vector<uint8_t> &d, const char *name, int width, int height, SuikodenDiscImage &out, std::string &why)
    {
        if (d.size() < 0x50 || std::memcmp(d.data(), "\0dxt", 4) != 0 || u32(d, 0x40) != 0x23)
            return why = std::string(name) + ": not a texture dictionary", false;
        const unsigned count = d[0x4C] | (d[0x4D] << 8);
        size_t t = 0x50;
        for (unsigned n = 0; n < count && n < 64; ++n)
        {
            if (t + 0x2C > d.size())
                break;
            const uint32_t size = u32(d, t + 8);
            const uint32_t w = u32(d, t + 0x1C), h = u32(d, t + 0x20), depth = u32(d, t + 0x24), stride = u32(d, t + 0x28);
            const size_t pixels = t + 0x2C;
            const size_t info = t + 0x10 + size;
            if (size > d.size() || info + 0x2C > d.size())
                break;
            const uint32_t infoSize = u32(d, info + 4);
            const uint32_t nameLength = u32(d, info + 0x1C + 4);
            const size_t nameAt = info + 0x1C + 0xC;
            if (nameLength > 64 || nameAt + nameLength > d.size())
                break;
            const std::string found(reinterpret_cast<const char *>(d.data() + nameAt), strnlen(reinterpret_cast<const char *>(d.data() + nameAt), nameLength));
            if (found == name)
            {
                const size_t palette = pixels + size_t(stride) * h;
                if (int(w) != width || int(h) != height || depth != 8 || stride < w || palette + 1024 > info)
                    return why = std::string(name) + ": unexpected format", false;
                out.width = width;
                out.height = height;
                out.rgba.resize(size_t(width) * height * 4);
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                        std::memcpy(&out.rgba[(size_t(y) * width + x) * 4], &d[palette + size_t(d[pixels + size_t(y) * stride + x]) * 4], 4);
                return true;
            }
            t = info + 0xC + infoSize;
        }
        return why = std::string(name) + " not found", false;
    }

    // The first font of L_FNT.ROM: 256x256 4-bit, 25 cells of 10x20 per row from Latin-1 0x20.
    bool font(const std::vector<uint8_t> &d, SuikodenDiscImage &out, std::string &why)
    {
        constexpr size_t kPalette = 0x40, kPixels = 0x80, kBytes = 256 * 256 / 2;
        if (d.size() < kPixels + kBytes || std::memcmp(d.data(), "\0nib", 4) != 0 || u32(d, 8) + 8 != kPalette)
            return why = "font: unexpected format", false;
        out.width = out.height = 256;
        out.rgba.resize(256 * 256 * 4);
        for (size_t i = 0; i < 256 * 256; ++i)
        {
            const uint8_t index = (d[kPixels + i / 2] >> ((i & 1) * 4)) & 15;
            const uint8_t *c = &d[kPalette + index * 4];
            out.rgba[i * 4 + 0] = c[0];
            out.rgba[i * 4 + 1] = c[1];
            out.rgba[i * 4 + 2] = c[2];
            out.rgba[i * 4 + 3] = uint8_t(std::min(255, c[3] * 2)); // PS2 scale (0x80 = opaque)
        }
        return true;
    }
}

// Window thread, once. False (with the reason in the log) when the disc or a file is not as expected.
bool suikodenDiscArt(SuikodenDiscImage &frame, SuikodenDiscImage &bar, SuikodenDiscImage &fontOut)
{
    const std::filesystem::path path = PS2Runtime::getIoPaths().cdImage;
    std::string why;
    Iso iso;
    if (!path.empty())
        iso.in.open(path, std::ios::binary);
    uint64_t pak = 0;
    uint32_t pakSize = 0;
    std::vector<uint8_t> waku, entry, fnt;
    if (!iso.in)
        why = "no disc image";
    else if (!iso.find(0, "DATA.PAK", pak, pakSize))
        why = "DATA.PAK not found";
    else if (loadRom(iso, pak + kCvmVolume, "COMMON2/GM_WAKU01.ROM", waku, why) &&
             loadRom(iso, pak + kCvmVolume, "NENTRY/N_ENT.ROM", entry, why) &&
             loadRom(iso, pak + kCvmVolume, "COMMON/L_FNT.ROM", fnt, why) &&
             texture(waku, "waku01", 64, 128, frame, why) &&
             texture(entry, "n_cursor01", 32, 32, bar, why) &&
             font(fnt, fontOut, why))
        return true;
    std::fprintf(stderr, "[GAMEUI] window art from the disc: %s\n", why.c_str());
    return false;
}
