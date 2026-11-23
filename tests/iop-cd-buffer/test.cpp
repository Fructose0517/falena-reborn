#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_kernel.h"
#include "emulator/core/iop_memory.h"
#include "emulator/imports/iop_cdvd.h"
#include "ps2x/iop/iop_host.h"

#include <iostream>
#include <string>
#include <string_view>

using namespace ps2x::iop;
using namespace ps2x::iop::detail;

class TestHost final : public IopHost
{
public:
    bool readGuest(uint32_t, void *, size_t) const override { return false; }
    bool writeGuest(uint32_t, const void *, size_t) override { return false; }
    bool zeroGuest(uint32_t, size_t) override { return false; }
    bool normalizeGuestAddress(uint32_t, uint32_t &) const override { return false; }
    uint32_t allocateIopHandle(IopHandleKind) override { return 1u; }
    uint32_t allocateGuest(uint32_t, uint32_t) override { return 0u; }
    void freeGuest(uint32_t) override {}
    void audioCommand(uint32_t, uint32_t, GuestBuffer, GuestBuffer) override {}
    std::string hostPath(HostPathKind) const override { return {}; }
    std::string translateGuestPath(std::string_view) const override { return {}; }
    uint64_t openHostFile(std::string_view) override { return 0u; }
    bool hostFileSize(uint64_t, uint64_t &) const override { return false; }
    bool readHostFile(uint64_t, uint64_t, void *, size_t, size_t &) override { return false; }
    void closeHostFile(uint64_t) override {}
    int32_t memoryCard(const MemoryCardRequest &) override { return 0; }
    bool hasGuestFunction(uint32_t) const override { return false; }
    bool invokeGuestFunction(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *) override { return false; }
    void log(LogLevel level, std::string_view) override { if (level == LogLevel::Error) ++errors; }

    unsigned errors = 0;
};

int main()
{
    TestHost host;
    IopMemory memory;
    IopKernel kernel(memory);
    uint32_t address = 0;
    {
        IopCdvd cdvd(host, memory, kernel);
        IopCpuState cpu{};
        if (!cdvd.dispatchImport(47, cpu) || cpu.gpr[2] == 0 || cpu.gpr[2] % 16 != 0)
            return 1;
        address = cpu.gpr[2];
        const auto allocation = memory.allocationContaining(address);
        if (!allocation || allocation->size < 42128u || memory.read8(address + 42127u) != 0)
            return 2;
        memory.write8(address + 42127u, 42);
        cpu = {};
        if (!cdvd.dispatchImport(47, cpu) || cpu.gpr[2] != address ||
            memory.read8(address + 42127u) != 42)
            return 3;
        cdvd.reset();
        if (memory.allocationContaining(address))
            return 4;
        cpu = {};
        if (!cdvd.dispatchImport(47, cpu) || cpu.gpr[2] == 0 ||
            memory.read8(cpu.gpr[2] + 42127u) != 0)
            return 5;
        address = cpu.gpr[2];
    }
    if (memory.allocationContaining(address))
        return 6;

    memory.reset();
    if (memory.allocate(IopMemory::HeapLimit - IopMemory::HeapBase) == 0)
        return 7;
    IopCdvd cdvd(host, memory, kernel);
    IopCpuState cpu{};
    if (!cdvd.dispatchImport(47, cpu) || cpu.gpr[2] != 0 || host.errors != 1)
        return 8;
    std::cout << "CD service buffer tests passed\n";
    return 0;
}
