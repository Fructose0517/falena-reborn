#include "iop-iso-search.h"
#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_kernel.h"
#include "emulator/iop_emulator.h"
#include "emulator/imports/iop_cdvd.h"

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace
{
    constexpr size_t sectorSize = 2048;

    class TestHost final : public ps2x::iop::IopHost
    {
    public:
        explicit TestHost(std::vector<uint8_t> &disc) : image(disc) {}
        bool readGuest(uint32_t, void *, size_t) const override { return false; }
        bool writeGuest(uint32_t, const void *, size_t) override { return false; }
        bool zeroGuest(uint32_t, size_t) override { return false; }
        bool normalizeGuestAddress(uint32_t, uint32_t &) const override { return false; }
        uint32_t allocateIopHandle(ps2x::iop::IopHandleKind) override { return 1; }
        uint32_t allocateGuest(uint32_t, uint32_t) override { return 0; }
        void freeGuest(uint32_t) override {}
        void audioCommand(uint32_t, uint32_t, ps2x::iop::GuestBuffer, ps2x::iop::GuestBuffer) override {}
        std::string hostPath(ps2x::iop::HostPathKind kind) const override
        {
            if (kind == ps2x::iop::HostPathKind::CdImage && imageAvailable)
                return "fixture.iso";
            if (kind == ps2x::iop::HostPathKind::CdRoot)
                return cdRoot;
            return {};
        }
        std::string translateGuestPath(std::string_view) const override { return {}; }
        uint64_t openHostFile(std::string_view) override { ++opens; return 1; }
        bool hostFileSize(uint64_t, uint64_t &size) const override { size = image.size(); return true; }
        bool readHostFile(uint64_t, uint64_t offset, void *out, size_t size, size_t &bytesRead) override
        {
            bytesRead = 0;
            if (failReads || offset > image.size() || size > image.size() - offset)
                return false;
            std::memcpy(out, image.data() + offset, size);
            bytesRead = size;
            return true;
        }
        void closeHostFile(uint64_t) override { ++closes; }
        int32_t memoryCard(const ps2x::iop::MemoryCardRequest &) override { return 0; }
        bool hasGuestFunction(uint32_t) const override { return false; }
        bool invokeGuestFunction(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *) override { return false; }
        void log(ps2x::iop::LogLevel level, std::string_view) override
        {
            if (level == ps2x::iop::LogLevel::Error)
                ++errors;
        }
        std::vector<uint8_t> &image;
        unsigned opens = 0;
        unsigned closes = 0;
        unsigned errors = 0;
        bool imageAvailable = true;
        bool failReads = false;
        std::string cdRoot;
    };

    void both32(uint8_t *p, uint32_t value)
    {
        suikoden::isoWriteLe32(p, value);
        for (unsigned i = 0; i != 4; ++i)
            p[4 + i] = static_cast<uint8_t>(value >> (24u - 8u * i));
    }

    size_t record(uint8_t *p, uint32_t lsn, uint32_t size, uint8_t flags, std::string_view name)
    {
        const size_t length = 33 + name.size() + (name.size() % 2 == 0 ? 1 : 0);
        p[0] = static_cast<uint8_t>(length);
        both32(p + 2, lsn);
        both32(p + 10, size);
        p[18] = 106; p[19] = 4; p[20] = 25;
        p[21] = 12; p[22] = 34; p[23] = 56;
        p[25] = flags;
        p[32] = static_cast<uint8_t>(name.size());
        std::memcpy(p + 33, name.data(), name.size());
        return length;
    }

    bool runSyntheticTests()
    {
        std::vector<uint8_t> image(25 * sectorSize);
        uint8_t *pvd = image.data() + 16 * sectorSize;
        pvd[0] = 1;
        std::memcpy(pvd + 1, "CD001", 5);
        pvd[6] = 1;
        record(pvd + 156, 20, sectorSize, 2, std::string_view("\0", 1));
        uint8_t *directory = image.data() + 20 * sectorSize;
        size_t pos = record(directory, 20, sectorSize, 2, std::string_view("\0", 1));
        pos += record(directory + pos, 20, sectorSize, 2, std::string_view("\1", 1));
        pos += record(directory + pos, 21, sectorSize, 2, "MODULES");
        pos += record(directory + pos, 22, 4, 0x80, "MULTI.BIN;1");
        record(directory + pos, 23, 7, 0, "DATA.PAK;1");
        record(image.data() + 21 * sectorSize, 24, 4, 0, "TEST.IRX;1");
        std::memcpy(image.data() + 23 * sectorSize, "content", 7);
        auto read = [&](uint64_t offset, void *out, size_t size)
        {
            if (offset > image.size() || size > image.size() - offset)
                return false;
            std::memcpy(out, image.data() + offset, size);
            return true;
        };
        auto search = [&](std::string_view path, uint32_t layer = 0)
        {
            return suikoden::searchIso9660(read, image.size(), path, layer);
        };
        auto result = search("\\data.pak;1");
        if (result.status != suikoden::IsoSearchStatus::Found ||
            suikoden::isoLe32(result.data.data()) != 23 ||
            suikoden::isoLe32(result.data.data() + 4) != 7 ||
            std::memcmp(result.data.data() + 8, "DATA.PAK;1", 10) != 0 ||
            result.data[24] != 0 || result.data[25] != 56 || result.data[26] != 34 ||
            result.data[27] != 12 || result.data[28] != 25 || result.data[29] != 4 ||
            result.data[30] != 0xd6 || result.data[31] != 0x07 ||
            suikoden::isoLe32(result.data.data() + 32) != 0 ||
            std::memcmp(image.data() + suikoden::isoLe32(result.data.data()) * sectorSize, "content", 7) != 0)
            return false;
        result = search("cdrom0:\\MODULES\\test.irx;1");
        if (result.status != suikoden::IsoSearchStatus::Found || suikoden::isoLe32(result.data.data()) != 24)
            return false;
        result = search("MODULES");
        if (result.status != suikoden::IsoSearchStatus::Found || suikoden::isoLe32(result.data.data() + 32) != 2)
            return false;
        if (search("missing").status != suikoden::IsoSearchStatus::NotFound ||
            search("data.pak;2").status != suikoden::IsoSearchStatus::NotFound ||
            search("multi.bin;1").status != suikoden::IsoSearchStatus::UnsupportedLayout ||
            search("data.pak/child").status != suikoden::IsoSearchStatus::NotFound ||
            search("../data.pak").status != suikoden::IsoSearchStatus::InvalidPath ||
            search("data.pak", 1).status != suikoden::IsoSearchStatus::UnsupportedLayer)
            return false;
        auto shortRead = [](uint64_t, void *, size_t) { return false; };
        if (suikoden::searchIso9660(shortRead, image.size(), "data.pak", 0).status !=
            suikoden::IsoSearchStatus::InvalidImage)
            return false;

        TestHost host(image);
        ps2x::iop::detail::IopMemory memory;
        ps2x::iop::detail::IopKernel kernel(memory);
        ps2x::iop::detail::IopCdvd cdvd(host, memory, kernel);
        ps2x::iop::detail::IopCpuState cpu{};
        constexpr char path[] = "\\DATA.PAK;1";
        if (!memory.writeRam(0x1000, path, sizeof(path)))
            return false;
        cpu.gpr[4] = 0x2000;
        cpu.gpr[5] = 0x1000;
        if (!cdvd.dispatchImport(84, cpu) || cpu.gpr[2] != 1 || memory.read32(0x2000) != 23 ||
            memory.read32(0x2004) != 7 || memory.read32(0x2020) != 0 ||
            host.opens != 1 || host.closes != 1)
            return false;
        ps2x::iop::detail::IopEmulator emulator(host);
        std::array<uint8_t, 32> hleFileInfo{};
        if (!emulator.searchCdvdFile(path, 0, hleFileInfo) ||
            suikoden::isoLe32(hleFileInfo.data()) != 23 ||
            suikoden::isoLe32(hleFileInfo.data() + 4) != 7)
            return false;
        memory.write32(0x2020, 0x12345678);
        if (!cdvd.dispatchImport(10, cpu) || cpu.gpr[2] != 1 || memory.read32(0x2000) != 23 ||
            memory.read32(0x2020) != 0x12345678)
            return false;
        cpu.gpr[4] = memory.read32(0x2000);
        cpu.gpr[5] = 1;
        cpu.gpr[6] = 0x3000;
        if (!memory.zeroRam(0x3000, sectorSize) ||
            !cdvd.dispatchImport(6, cpu) || cpu.gpr[2] != 1 ||
            memory.read8(0x3000) != 'c' || memory.read8(0x3006) != 't')
            return false;
        host.cdRoot = std::filesystem::path(__FILE__).parent_path().string();
        host.failReads = true;
        cpu.gpr[4] = 16;
        if (!cdvd.dispatchImport(6, cpu) || cpu.gpr[2] != 0)
            return false;
        host.failReads = false;
        cpu.gpr[4] = 0x2000;
        cpu.gpr[5] = 0x1000;
        cpu.gpr[6] = 1;
        if (!cdvd.dispatchImport(84, cpu) || cpu.gpr[2] != 0 || host.errors != 1 ||
            memory.read32(0x2000) != 23)
            return false;
        constexpr char missing[] = "MISSING";
        if (!memory.writeRam(0x1000, missing, sizeof(missing)))
            return false;
        cpu.gpr[6] = 0;
        if (!cdvd.dispatchImport(84, cpu) || cpu.gpr[2] != 0 || host.errors != 1 ||
            memory.read32(0x2000) != 23)
            return false;
        host.imageAvailable = false;
        if (!cdvd.dispatchImport(84, cpu) || cpu.gpr[2] != 0 || host.errors != 2)
            return false;
        host.imageAvailable = true;
        cpu.gpr[4] = ps2x::iop::detail::IopMemory::RamSize - 16;
        if (!cdvd.dispatchImport(84, cpu) || cpu.gpr[2] != 0 || host.errors != 3)
            return false;
        cpu.gpr[4] = 0x2000;
        std::array<char, 256> unterminated;
        unterminated.fill('A');
        if (!memory.writeRam(0x1000, unterminated.data(), unterminated.size()) ||
            !cdvd.dispatchImport(84, cpu) || cpu.gpr[2] != 0 || host.errors != 4)
            return false;
        constexpr char multi[] = "MULTI.BIN;1";
        if (!memory.writeRam(0x1000, multi, sizeof(multi)) ||
            !cdvd.dispatchImport(84, cpu) || cpu.gpr[2] != 0 || host.errors != 5)
            return false;
        directory[pos + 6] ^= 1;
        if (search("data.pak").status != suikoden::IsoSearchStatus::InvalidImage)
            return false;
        directory[pos + 6] ^= 1;
        both32(directory + pos + 2, 0xffffffffu);
        if (suikoden::searchIso9660(read, uint64_t(0x100000001ull) * sectorSize, "data.pak", 0).status !=
            suikoden::IsoSearchStatus::InvalidImage)
            return false;
        return true;
    }

    bool verifyGameImage(const char *path, const char *extracted)
    {
        std::ifstream image(path, std::ios::binary | std::ios::ate);
        if (!image)
            return false;
        const auto size = image.tellg();
        if (size < 0)
            return false;
        auto read = [&](uint64_t offset, void *out, size_t count)
        {
            image.seekg(static_cast<std::streamoff>(offset));
            return static_cast<bool>(image.read(static_cast<char *>(out), static_cast<std::streamsize>(count)));
        };
        const auto result = suikoden::searchIso9660(read, static_cast<uint64_t>(size), "\\DATA.PAK;1", 0);
        const std::array<uint8_t, 8> expectedDate{0, 19, 16, 1, 9, 2, 0xd6, 0x07};
        if (result.status != suikoden::IsoSearchStatus::Found ||
            suikoden::isoLe32(result.data.data()) != 981267 ||
            suikoden::isoLe32(result.data.data() + 32) != 0 ||
            !std::equal(expectedDate.begin(), expectedDate.end(), result.data.begin() + 24))
            return false;
        if (extracted)
        {
            std::ifstream file(extracted, std::ios::binary | std::ios::ate);
            if (!file || file.tellg() != static_cast<std::streamoff>(suikoden::isoLe32(result.data.data() + 4)))
                return false;
            file.seekg(0);
            std::array<char, sectorSize> isoBytes{}, fileBytes{};
            if (!file.read(fileBytes.data(), fileBytes.size()) ||
                !read(uint64_t(suikoden::isoLe32(result.data.data())) * sectorSize, isoBytes.data(), isoBytes.size()) ||
                isoBytes != fileBytes)
                return false;
        }
        std::cout << "DATA.PAK LSN " << suikoden::isoLe32(result.data.data())
                  << ", size " << suikoden::isoLe32(result.data.data() + 4) << '\n';
        return true;
    }
}

int main(int argc, char **argv)
{
    if (!runSyntheticTests() || (argc > 1 && !verifyGameImage(argv[1], argc > 2 ? argv[2] : nullptr)))
    {
        std::cerr << "ISO search tests failed\n";
        return 1;
    }
    std::cout << "ISO search tests passed\n";
}
