#pragma once

#include "ps2x/iop/ps2_path.h"
#include "ps2x/iop/iop_host.h"
#include "core/iop_memory.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>

namespace suikoden
{
    enum class IsoSearchStatus
    {
        Found,
        NotFound,
        InvalidImage,
        InvalidPath,
        UnsupportedLayer,
        UnsupportedLayout,
    };

    struct IsoSearchResult
    {
        IsoSearchStatus status = IsoSearchStatus::InvalidImage;
        std::array<uint8_t, 36> data{};
    };

    inline uint32_t isoLe32(const uint8_t *p)
    {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8u) |
               (uint32_t(p[2]) << 16u) | (uint32_t(p[3]) << 24u);
    }

    inline uint32_t isoBe32(const uint8_t *p)
    {
        return (uint32_t(p[0]) << 24u) | (uint32_t(p[1]) << 16u) |
               (uint32_t(p[2]) << 8u) | uint32_t(p[3]);
    }

    inline void isoWriteLe32(uint8_t *p, uint32_t value)
    {
        for (unsigned i = 0; i != 4; ++i)
            p[i] = static_cast<uint8_t>(value >> (8u * i));
    }

    inline std::string isoNameKey(std::string_view name)
    {
        std::string result(name);
        const auto semicolon = result.rfind(';');
        if (semicolon != std::string::npos && semicolon + 1 < result.size() &&
            std::all_of(result.begin() + semicolon + 1, result.end(),
                        [](unsigned char ch) { return std::isdigit(ch) != 0; }))
            result.resize(semicolon);
        std::transform(result.begin(), result.end(), result.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
        return result;
    }

    // The reader must return true only when the entire requested range was read.
    template <typename Reader>
    IsoSearchResult searchIso9660(Reader read, uint64_t imageSize, std::string_view path, uint32_t layer)
    {
        IsoSearchResult result;
        if (layer != 0)
        {
            result.status = IsoSearchStatus::UnsupportedLayer;
            return result;
        }
        const auto parsed = ps2x::iop::parsePs2Path(path);
        if (!parsed || parsed.device != ps2x::iop::Ps2PathDevice::Cdrom || parsed.path.empty())
        {
            result.status = IsoSearchStatus::InvalidPath;
            return result;
        }
        std::string_view requestedVersion;
        const auto versionStart = path.rfind(';');
        const auto lastSeparator = path.find_last_of("/\\");
        if (versionStart != std::string_view::npos && versionStart + 1 < path.size() &&
            (lastSeparator == std::string_view::npos || versionStart > lastSeparator) &&
            std::all_of(path.begin() + versionStart + 1, path.end(),
                        [](unsigned char ch) { return std::isdigit(ch) != 0; }))
            requestedVersion = path.substr(versionStart);

        constexpr uint64_t sectorSize = 2048;
        std::array<uint8_t, sectorSize> sector{};
        auto readSector = [&](uint64_t lsn)
        {
            const uint64_t offset = lsn * sectorSize;
            return offset <= imageSize && sectorSize <= imageSize - offset &&
                   read(offset, sector.data(), sector.size());
        };
        auto validExtent = [&](const uint8_t *record)
        {
            const uint32_t lsn = isoLe32(record + 2);
            const uint32_t size = isoLe32(record + 10);
            const uint64_t dataLsn = uint64_t(lsn) + record[1];
            const uint64_t offset = dataLsn * sectorSize;
            const uint64_t sectors = (uint64_t(size) + sectorSize - 1) / sectorSize;
            return lsn == isoBe32(record + 6) && size == isoBe32(record + 14) &&
                   dataLsn + sectors <= std::numeric_limits<uint32_t>::max() &&
                   offset <= imageSize && size <= imageSize - offset;
        };
        auto supportedExtent = [](const uint8_t *record)
        {
            return record[26] == 0 && record[27] == 0 && (record[25] & 0x80) == 0;
        };

        bool foundVolume = false;
        for (uint32_t lsn = 16; lsn < 144; ++lsn)
        {
            if (!readSector(lsn) || std::memcmp(sector.data() + 1, "CD001", 5) != 0 || sector[6] != 1)
                return result;
            if (sector[0] == 255)
                break;
            if (sector[0] == 1)
            {
                foundVolume = true;
                break;
            }
        }
        if (!foundVolume || sector[156] < 34 || !validExtent(sector.data() + 156) ||
            (sector[156 + 25] & 2) == 0)
            return result;
        if (!supportedExtent(sector.data() + 156))
        {
            result.status = IsoSearchStatus::UnsupportedLayout;
            return result;
        }

        uint32_t directoryLsn = isoLe32(sector.data() + 158) + sector[157];
        uint32_t directorySize = isoLe32(sector.data() + 166);
        size_t begin = 0;
        while (begin < parsed.path.size())
        {
            const size_t end = parsed.path.find('/', begin);
            const size_t length = (end == std::string::npos ? parsed.path.size() : end) - begin;
            const std::string_view component(parsed.path.data() + begin, length);
            if (component.empty() || component == "." || component == "..")
            {
                result.status = IsoSearchStatus::InvalidPath;
                return result;
            }
            const bool finalComponent = end == std::string::npos;
            const std::string wanted = isoNameKey(component);
            bool found = false;
            for (uint64_t pos = 0; pos < directorySize && !found; pos += sectorSize)
            {
                if (!readSector(uint64_t(directoryLsn) + pos / sectorSize))
                    return result;
                const size_t available = static_cast<size_t>(std::min<uint64_t>(sectorSize, directorySize - pos));
                for (size_t cursor = 0; cursor < available;)
                {
                    const uint8_t *record = sector.data() + cursor;
                    const size_t recordSize = record[0];
                    if (recordSize == 0)
                        break;
                    if (recordSize < 34 || recordSize > available - cursor ||
                        33u + record[32] > recordSize || !validExtent(record))
                        return result;
                    const std::string_view name(reinterpret_cast<const char *>(record + 33), record[32]);
                    const auto nameVersion = name.rfind(';');
                    const bool versionMatches = !finalComponent || requestedVersion.empty() ||
                        (nameVersion != std::string_view::npos && name.substr(nameVersion) == requestedVersion);
                    if (record[32] != 0 && !(record[32] == 1 && record[33] <= 1) &&
                        isoNameKey(name) == wanted && versionMatches)
                    {
                        if (!supportedExtent(record))
                        {
                            result.status = IsoSearchStatus::UnsupportedLayout;
                            return result;
                        }
                        if (!finalComponent && (record[25] & 2) == 0)
                        {
                            result.status = IsoSearchStatus::NotFound;
                            return result;
                        }
                        const uint32_t lsn = isoLe32(record + 2) + record[1];
                        const uint32_t size = isoLe32(record + 10);
                        if (finalComponent)
                        {
                            isoWriteLe32(result.data.data(), lsn);
                            isoWriteLe32(result.data.data() + 4, size);
                            std::memcpy(result.data.data() + 8, name.data(), std::min<size_t>(name.size(), 16));
                            const uint16_t year = static_cast<uint16_t>(1900 + record[18]);
                            result.data[25] = record[23];
                            result.data[26] = record[22];
                            result.data[27] = record[21];
                            result.data[28] = record[20];
                            result.data[29] = record[19];
                            result.data[30] = static_cast<uint8_t>(year);
                            result.data[31] = static_cast<uint8_t>(year >> 8u);
                            isoWriteLe32(result.data.data() + 32, record[25]);
                            result.status = IsoSearchStatus::Found;
                            return result;
                        }
                        directoryLsn = lsn;
                        directorySize = size;
                        found = true;
                        break;
                    }
                    cursor += recordSize;
                }
            }
            if (!found)
            {
                result.status = IsoSearchStatus::NotFound;
                return result;
            }
            begin = end + 1;
            if (begin == parsed.path.size())
            {
                result.status = IsoSearchStatus::InvalidPath;
                return result;
            }
        }
        result.status = IsoSearchStatus::InvalidPath;
        return result;
    }

    inline IsoSearchResult searchDiscFileInfo(ps2x::iop::IopHost &host,
                                              std::string_view path,
                                              uint32_t layer)
    {
        IsoSearchResult result;
        if (layer != 0)
        {
            result.status = IsoSearchStatus::UnsupportedLayer;
            return result;
        }
        const std::string imagePath = host.hostPath(ps2x::iop::HostPathKind::CdImage);
        const uint64_t handle = imagePath.empty() ? 0 : host.openHostFile(imagePath);
        if (handle == 0)
            return result;

        uint64_t imageSize = 0;
        if (host.hostFileSize(handle, imageSize))
        {
            auto read = [&](uint64_t offset, void *destination, size_t size)
            {
                size_t bytesRead = 0;
                return host.readHostFile(handle, offset, destination, size, bytesRead) &&
                       bytesRead == size;
            };
            result = searchIso9660(read, imageSize, path, layer);
        }
        host.closeHostFile(handle);
        return result;
    }

    inline bool searchDiscFile(ps2x::iop::IopHost &host, ps2x::iop::detail::IopMemory &memory,
                               uint32_t output, uint32_t pathAddress, uint32_t layer, size_t outputSize = 36)
    {
        std::array<uint8_t, 36> existing{};
        if ((outputSize != 32 && outputSize != 36) || output == 0 || pathAddress == 0 ||
            !memory.readRam(output, existing.data(), outputSize))
        {
            host.log(ps2x::iop::LogLevel::Error, "[IOP] invalid CD layer search buffer");
            return false;
        }
        std::string path;
        for (uint32_t i = 0; i != 256; ++i)
        {
            uint8_t character = 0;
            if (pathAddress > std::numeric_limits<uint32_t>::max() - i ||
                !memory.readRam(pathAddress + i, &character, 1))
            {
                host.log(ps2x::iop::LogLevel::Error, "[IOP] invalid CD layer search path");
                return false;
            }
            if (character == 0)
                break;
            path.push_back(static_cast<char>(character));
        }
        if (path.size() == 256)
        {
            host.log(ps2x::iop::LogLevel::Error, "[IOP] unterminated CD layer search path");
            return false;
        }
        if (layer != 0)
        {
            host.log(ps2x::iop::LogLevel::Error, "[IOP] CD layer search: nonzero layers are not supported");
            return false;
        }
        const std::string imagePath = host.hostPath(ps2x::iop::HostPathKind::CdImage);
        const uint64_t handle = imagePath.empty() ? 0 : host.openHostFile(imagePath);
        if (handle == 0)
        {
            host.log(ps2x::iop::LogLevel::Error,
                     std::string("[IOP] CD layer search cannot open ISO image: ") + imagePath);
            return false;
        }
        uint64_t imageSize = 0;
        IsoSearchResult result;
        if (host.hostFileSize(handle, imageSize))
        {
            auto read = [&](uint64_t offset, void *destination, size_t size)
            {
                size_t bytesRead = 0;
                return host.readHostFile(handle, offset, destination, size, bytesRead) && bytesRead == size;
            };
            result = searchIso9660(read, imageSize, path, layer);
        }
        host.closeHostFile(handle);
        if (result.status == IsoSearchStatus::NotFound)
            return false;
        if (result.status == IsoSearchStatus::UnsupportedLayout)
        {
            host.log(ps2x::iop::LogLevel::Error, "[IOP] CD layer search: unsupported ISO extent layout");
            return false;
        }
        if (result.status != IsoSearchStatus::Found)
        {
            host.log(ps2x::iop::LogLevel::Error, "[IOP] invalid CD layer search path or ISO image");
            return false;
        }
        if (!memory.writeRam(output, result.data.data(), outputSize))
        {
            host.log(ps2x::iop::LogLevel::Error, "[IOP] unable to write CD layer search result");
            return false;
        }
        return true;
    }
}
