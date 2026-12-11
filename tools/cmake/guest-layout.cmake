# Guest memory above the game's own heap (DEVLOG "'Now Loading' freeze: the game's heap ran out"),
# from the bottom up:
#   game's sbrk heap       up to 0x1F00000 (EndOfHeap, ee-guest-heap.cmake)
#   upstream fixed pools   0x1F00000-0x1F31000 (RPC packets and servers, TLS, boot mode; State.h)
#   runtime private heap   0x1F31000-0x1F41000 (SIF RPC packets, MPEG callback data, IOP host buffers)
#   callback stacks        0x1F41000-0x1FC0000 (16 KB each, about 31; kGuestHeapHardLimit is their floor)
#   main thread stack      from 0x1FC0000 (SetupThread at 0x001001C8 on both verified ELFs)
# The build-copy patches write these addresses into the runtime (ee-guest-heap.cmake,
# callback-stack.cmake), and save states store the runtime heap and callback-stack bounds they
# produce, so the save-state layout fingerprint covers them (savestate.cmake): a state made with
# another layout refuses to load instead of placing those blocks inside the game's heap.
set(SUIKODEN_GAME_HEAP_END 0x01F00000u)
set(SUIKODEN_RUNTIME_HEAP_BASE 0x01F31000u)
set(SUIKODEN_RUNTIME_HEAP_END 0x01F41000u)
set(SUIKODEN_CALLBACK_STACK_TOP 0x01fc0000u)
