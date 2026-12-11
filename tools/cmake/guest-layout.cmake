# Guest memory the runtime keeps for itself (DEVLOG "'Now Loading' freeze: the game's heap ran out"
# and "Game heap up to its stack"). The game's ELF loads at 0x100000 and the console's kernel keeps
# the memory below 0x80000 (syscall table, thread data), so the runtime's blocks go in between and
# the game's heap runs up to its stack as on the console:
#   upstream fixed pools   0x80000-0xB1000 (RPC packets and servers, TLS, boot mode; State.h,
#                          moved by patches/ps2recomp/0002-fixed-pools-below-elf.patch)
#   runtime private heap   0xB1000-0xC1000 (SIF RPC packets, MPEG callback data, IOP host buffers)
#   callback stacks        0xC1000-0x100000 (16 KB each, 15; kGuestHeapHardLimit is their floor)
#   game's ELF             0x100000-0xAE4080
#   game's sbrk heap       0xAE4080 up to 0x1FC0000 (EndOfHeap, ee-guest-heap.cmake)
#   main thread stack      from 0x1FC0000 (SetupThread at 0x001001C8 on both verified ELFs)
# The build-copy patches write these addresses into the runtime (ee-guest-heap.cmake,
# callback-stack.cmake), and save states store the runtime heap and callback-stack bounds they
# produce, so the save-state layout fingerprint covers them (savestate.cmake): a state made with
# another layout refuses to load instead of placing those blocks inside the game's heap.
set(SUIKODEN_FIXED_POOLS_BASE 0x00080000u)
set(SUIKODEN_RUNTIME_HEAP_BASE 0x000B1000u)
set(SUIKODEN_RUNTIME_HEAP_END 0x000C1000u)
set(SUIKODEN_CALLBACK_STACK_TOP 0x00100000u)
set(SUIKODEN_GAME_HEAP_END 0x01FC0000u)
