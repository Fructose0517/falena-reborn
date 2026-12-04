# The IOP interpreter's common instructions inline (DEVLOG "Game thread: the IOP interpreter's fast
# path"). The IOP runs on the game thread; in story Lordlake it interprets ~2.7 million instructions
# per emulated second (the sound driver), and IopEmulator::Impl::step plus IopCpuCore::
# executeInstruction (a call per instruction into another unit) were ~4% of that thread.
# runtime/suikoden5_iop_fast.h executes the ordinary ALU, branch, load and store instructions with
# the same effects; everything that can raise an exception goes to executeInstruction as before.
# step() also reuses the word it already fetched for its import-stub check.
# SUIKODEN_IOP_FAST=0 (debug) uses executeInstruction for every instruction, for A/B runs.
# Runs after tools/cmake/spu2.cmake (its copy of iop_emulator.cpp) and before savestate.cmake.
set(SUIKODEN_IOP_FAST_RUNTIME "${CMAKE_CURRENT_LIST_DIR}/../../runtime")

function(suikoden_setup_iop_fast)
    suikoden_spu2_patch(ps2_iop "(^|/)(suikoden_[a-z0-9_]*)?iop_emulator\\.cpp$" "suikoden_fast_iop_emulator.cpp"
        "#include \"iop_emulator_const.h\"\n"
        "#include \"iop_emulator_const.h\"\n#include \"suikoden5_iop_fast.h\"\n"
        "            // Import stubs are 'jr ra' followed by the ordinal; skip the registry for every other instruction.\n            constexpr uint32_t kJrRa = 0x03E00008u;\n            if (memory.read32(cpu.pc) == kJrRa)\n"
        "            // Import stubs are 'jr ra' followed by the ordinal; skip the registry for every other instruction.\n            constexpr uint32_t kJrRa = 0x03E00008u;\n            const uint32_t word = memory.read32(cpu.pc);\n            if (word == kJrRa)\n"
        "            const bool running = cpuCore.executeInstruction(cpu);\n            schedulePendingDma();\n"
        "            // SUIKODEN_IOP_FAST=0: every instruction through executeInstruction (tools/cmake/iop-fast.cmake).\n            static const bool fast = [] { const char *v = suikodenSwitch(suikoden_switch::IOP_FAST); return !v || v[0] != '0'; }();\n            const bool running = fast ? suikodenIopExecute(cpu, memory, cpuCore, word) : cpuCore.executeInstruction(cpu);\n            schedulePendingDma();\n"
        "        bool step(CpuState &cpu)\n        {\n"
        "        SUIKODEN_IOP_FORCEINLINE bool step(CpuState &cpu)\n        {\n")
    target_include_directories(ps2_iop PRIVATE "${SUIKODEN_IOP_FAST_RUNTIME}")
endfunction()
