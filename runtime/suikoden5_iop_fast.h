// The IOP interpreter's common instructions without a call per instruction (DEVLOG "Game thread: the
// IOP interpreter's fast path"). Included by the build copy of PS2Recomp's iop_emulator.cpp
// (tools/cmake/iop-fast.cmake); runs on the game thread inside IopEmulator::Impl::step.
//
// suikodenIopExecute(cpu, memory, core, word) has exactly the effect of core.executeInstruction(cpu)
// for the instruction WORD at cpu.pc: the same register, HI/LO, load delay slot, branch delay slot and
// memory writes, in the same order. Anything that can raise an exception (ADD/ADDI/SUB overflow,
// SYSCALL, BREAK, misaligned addresses, COP0, reserved opcodes) and the rare LWL/LWR/SWL/SWR go to
// core.executeInstruction unchanged, before any state is touched. SUIKODEN_IOP_FAST=0 turns it off.
#pragma once

#include <cstdint>

#if defined(_MSC_VER)
#define SUIKODEN_IOP_FORCEINLINE __forceinline
#else
#define SUIKODEN_IOP_FORCEINLINE inline __attribute__((always_inline))
#endif

namespace ps2x::iop::detail
{
    template <typename Memory, typename Core>
    SUIKODEN_IOP_FORCEINLINE bool suikodenIopExecute(IopCpuState &cpu, Memory &memory, Core &core, uint32_t instruction)
    {
        const uint32_t pc = cpu.pc;
        const uint32_t opcode = instruction >> 26u;
        const uint32_t rs = (instruction >> 21u) & 31u;
        const uint32_t rt = (instruction >> 16u) & 31u;
        const uint32_t rd = (instruction >> 11u) & 31u;
        const uint32_t imm = instruction & 0xFFFFu;
        const uint32_t simm = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(imm)));
        const uint32_t nextPc = pc + 4u;
        const uint32_t s = cpu.gpr[rs];
        const uint32_t t = cpu.gpr[rt];

        // As executeInstruction: these two are cleared before the instruction runs (a fallback below
        // clears them again); the branch state is only read here and set at the end.
        const bool wasDelaySlot = cpu.branchPending;
        cpu.exception = false;
        cpu.yielded = false;

        uint32_t writtenReg = 0u; // register written now (a pending load to it is dropped)
        uint32_t writeValue = 0u;
        bool scheduledLoad = false; // this instruction's load, visible after the next one
        uint32_t scheduledReg = 0u;
        uint32_t scheduledValue = 0u;
        bool newBranch = false;
        uint32_t newBranchTarget = 0u;

        switch (opcode)
        {
        case 0x00:
        {
            const uint32_t sa = (instruction >> 6u) & 31u;
            switch (instruction & 63u)
            {
            case 0x00: writtenReg = rd; writeValue = t << sa; break;
            case 0x02: writtenReg = rd; writeValue = t >> sa; break;
            case 0x03: writtenReg = rd; writeValue = static_cast<uint32_t>(static_cast<int32_t>(t) >> sa); break;
            case 0x04: writtenReg = rd; writeValue = t << (s & 31u); break;
            case 0x06: writtenReg = rd; writeValue = t >> (s & 31u); break;
            case 0x07: writtenReg = rd; writeValue = static_cast<uint32_t>(static_cast<int32_t>(t) >> (s & 31u)); break;
            case 0x08: newBranch = true; newBranchTarget = s; break;
            case 0x09: // JALR: the link register is written before rs is read
                writtenReg = rd ? rd : 31u;
                writeValue = pc + 8u;
                newBranch = true;
                newBranchTarget = rs == writtenReg ? writeValue : s;
                break;
            case 0x10: writtenReg = rd; writeValue = cpu.hi; break;
            case 0x11: cpu.hi = s; break;
            case 0x12: writtenReg = rd; writeValue = cpu.lo; break;
            case 0x13: cpu.lo = s; break;
            case 0x18:
            {
                const int64_t result = static_cast<int64_t>(static_cast<int32_t>(s)) * static_cast<int64_t>(static_cast<int32_t>(t));
                cpu.lo = static_cast<uint32_t>(result);
                cpu.hi = static_cast<uint32_t>(static_cast<uint64_t>(result) >> 32u);
                break;
            }
            case 0x19:
            {
                const uint64_t result = static_cast<uint64_t>(s) * t;
                cpu.lo = static_cast<uint32_t>(result);
                cpu.hi = static_cast<uint32_t>(result >> 32u);
                break;
            }
            case 0x21: writtenReg = rd; writeValue = s + t; break;
            case 0x23: writtenReg = rd; writeValue = s - t; break;
            case 0x24: writtenReg = rd; writeValue = s & t; break;
            case 0x25: writtenReg = rd; writeValue = s | t; break;
            case 0x26: writtenReg = rd; writeValue = s ^ t; break;
            case 0x27: writtenReg = rd; writeValue = ~(s | t); break;
            case 0x2A: writtenReg = rd; writeValue = static_cast<int32_t>(s) < static_cast<int32_t>(t) ? 1u : 0u; break;
            case 0x2B: writtenReg = rd; writeValue = s < t ? 1u : 0u; break;
            default:
                return core.executeInstruction(cpu); // ADD/SUB (overflow), DIV/DIVU, SYSCALL, BREAK, reserved
            }
            break;
        }
        case 0x01:
            switch (rt)
            {
            case 0x00: newBranch = static_cast<int32_t>(s) < 0; break;
            case 0x01: newBranch = static_cast<int32_t>(s) >= 0; break;
            case 0x10: // BLTZAL/BGEZAL: r31 is written before rs is read
                writtenReg = 31u;
                writeValue = pc + 8u;
                newBranch = static_cast<int32_t>(rs == 31u ? writeValue : s) < 0;
                break;
            case 0x11:
                writtenReg = 31u;
                writeValue = pc + 8u;
                newBranch = static_cast<int32_t>(rs == 31u ? writeValue : s) >= 0;
                break;
            default:
                return core.executeInstruction(cpu);
            }
            newBranchTarget = nextPc + (simm << 2u);
            break;
        case 0x02:
            newBranch = true;
            newBranchTarget = (nextPc & 0xF0000000u) | ((instruction & 0x03FFFFFFu) << 2u);
            break;
        case 0x03:
            writtenReg = 31u;
            writeValue = pc + 8u;
            newBranch = true;
            newBranchTarget = (nextPc & 0xF0000000u) | ((instruction & 0x03FFFFFFu) << 2u);
            break;
        case 0x04: newBranch = s == t; newBranchTarget = nextPc + (simm << 2u); break;
        case 0x05: newBranch = s != t; newBranchTarget = nextPc + (simm << 2u); break;
        case 0x06: newBranch = static_cast<int32_t>(s) <= 0; newBranchTarget = nextPc + (simm << 2u); break;
        case 0x07: newBranch = static_cast<int32_t>(s) > 0; newBranchTarget = nextPc + (simm << 2u); break;
        case 0x09: writtenReg = rt; writeValue = s + simm; break;
        case 0x0A: writtenReg = rt; writeValue = static_cast<int32_t>(s) < static_cast<int32_t>(simm) ? 1u : 0u; break;
        case 0x0B: writtenReg = rt; writeValue = s < simm ? 1u : 0u; break;
        case 0x0C: writtenReg = rt; writeValue = s & imm; break;
        case 0x0D: writtenReg = rt; writeValue = s | imm; break;
        case 0x0E: writtenReg = rt; writeValue = s ^ imm; break;
        case 0x0F: writtenReg = rt; writeValue = imm << 16u; break;
        case 0x20:
        case 0x24:
        {
            const uint8_t value = memory.read8(s + simm);
            scheduledLoad = rt != 0u;
            scheduledReg = rt;
            scheduledValue = opcode == 0x20 ? static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(value))) : value;
            break;
        }
        case 0x21:
        case 0x25:
        {
            const uint32_t address = s + simm;
            if (address & 1u)
                return core.executeInstruction(cpu);
            const uint16_t value = memory.read16(address);
            scheduledLoad = rt != 0u;
            scheduledReg = rt;
            scheduledValue = opcode == 0x21 ? static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(value))) : value;
            break;
        }
        case 0x23:
        {
            const uint32_t address = s + simm;
            if (address & 3u)
                return core.executeInstruction(cpu);
            const uint32_t value = memory.read32(address);
            scheduledLoad = rt != 0u;
            scheduledReg = rt;
            scheduledValue = value;
            break;
        }
        case 0x28:
            memory.write8(s + simm, static_cast<uint8_t>(t));
            break;
        case 0x29:
        {
            const uint32_t address = s + simm;
            if (address & 1u)
                return core.executeInstruction(cpu);
            memory.write16(address, static_cast<uint16_t>(t));
            break;
        }
        case 0x2B:
        {
            const uint32_t address = s + simm;
            if (address & 3u)
                return core.executeInstruction(cpu);
            memory.write32(address, t);
            break;
        }
        default:
            return core.executeInstruction(cpu); // ADDI (overflow), COP0, LWL/LWR/SWL/SWR, reserved
        }

        // As the end of IopCpuCore::executeInstruction: the register write (never r0), the previous
        // load unless this instruction wrote the same register, then this load, then the PC.
        if (!newBranch)
            newBranchTarget = 0u; // executeInstruction leaves it 0 for a branch not taken
        if (writtenReg != 0u)
            cpu.gpr[writtenReg] = writeValue;
        if (cpu.pendingLoad)
        {
            if (cpu.pendingLoadReg != 0u && cpu.pendingLoadReg != writtenReg)
                cpu.gpr[cpu.pendingLoadReg] = cpu.pendingLoadValue;
            cpu.pendingLoad = false;
        }
        if (scheduledLoad)
        {
            cpu.pendingLoad = true;
            cpu.pendingLoadReg = scheduledReg;
            cpu.pendingLoadValue = scheduledValue;
        }
        cpu.gpr[0] = 0u;
        if (wasDelaySlot)
        {
            cpu.pc = cpu.branchTarget;
            cpu.branchPending = false;
        }
        else
        {
            cpu.pc = nextPc;
            cpu.branchPending = newBranch;
            cpu.branchTarget = newBranchTarget;
        }
        return !cpu.stopped;
    }
}
