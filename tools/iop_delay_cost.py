"""Counts the real IOP kernel's instructions for one DelayThread (README "Sound:
DelayThread latency"), on the IOP RAM of an extracted PCSX2 save state (iopMemory.bin,
iopHwRegs.bin), with the interpreter in tools/iop_r3k.py.

usage: iop_delay_cost.py P2S_DIR [USEC]

The addresses are those of the kernel in private/reference/p2s and p2s-lordlake
(thbase DelayThread at 0xE5FC, current-thread pointer 0x12AB0, alarm list 0x12F10,
system clock 0x12ED4). Thread 0x3D940 is made the running thread so that the kernel
switches to the idle thread; then timer 5 interrupts are raised with the counter at
the thread's alarm time until the thread runs again.
Prints: instructions until the clock read that sets the alarm, until the switch to
idle, and from the alarm interrupt back into the caller.
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from iop_r3k import CPU  # noqa: E402

d = Path(sys.argv[1])
usec = int(sys.argv[2]) if len(sys.argv) > 2 else 16666
c = CPU((d / 'iopMemory.bin').read_bytes(), (d / 'iopHwRegs.bin').read_bytes())


def w32(a, v): c.ram[a:a + 4] = struct.pack('<I', v)
def r32(a): return struct.unpack_from('<I', c.ram, a)[0]
def hw32(a, v): c.hw[a - 0x1F800000:a - 0x1F800000 + 4] = struct.pack('<I', v)
def hwr32(a): return struct.unpack_from('<I', c.hw, a - 0x1F800000)[0]


RETURN = 0xDEAD0000
T, IDLE = 0x3D940, 0x13790
w32(0x12AB0, T); w32(0x12AB4, T)                      # running thread
c.ram[T + 0xC] = 1; c.ram[IDLE + 0xC] = 2             # RUN / READY
w32(0x12EC4, IDLE); w32(0x12EC8, IDLE)                # ready queue of priority 127
w32(IDLE, 0x12EC4); w32(IDLE + 4, 0x12EC4)
w32(0x12AC4, r32(0x12AC4) | 0x80000000)               # its ready bit
c.r[29] = 0x1F7200; c.r[31] = RETURN; c.r[4] = usec   # stack inside thread T's stack
c.pc = 0xE5FC; c.npc = c.pc + 4
hw32(0x1F8014A0, r32(0x12ED8) + 100)                  # timer 5 just after the last clock read

while True:  # to the thread switch
    pc = c.pc
    if c.step() == 'syscall' and pc == 0x1208C:
        break
while c.step() != 'rfe':
    pass
c.step()
reads = [x[3] for x in c.hwlog if x[0] == 'r' and x[1] == '0x1f8014a0']
print(f'clock reads at instructions {reads}; switched to idle after {c.count} (pc {c.pc:#x})')
for _ in range(50):
    c.step()

mine, p = None, r32(0x12F10)
while p != 0x12F10:
    if r32(p + 0x18) == 0xE5BC and r32(p + 0x1C) == T:
        mine = p
    p = r32(p)
print(f'alarm in {r32(mine + 0x10) - (r32(0x12ED8) + 100):#x} cycles')

for k in range(10):
    hw32(0x1F8014A0, (r32(mine + 0x10) + 2) & 0xFFFFFFFF)
    hw32(0x1F8014A4, hwr32(0x1F8014A4) | 0x800)       # compare reached
    hw32(0x1F801070, 1 << 16)                         # I_STAT: timer 5
    c.cop0[13] |= 0x400
    start, epc = c.count, c.pc
    c.exc(0, epc)
    woke = False
    while c.count - start < 20000:
        if c.pc == RETURN:
            woke = True
            break
        if c.step() == 'rfe' and c.pc == epc:
            break
    hw32(0x1F801070, 0); c.cop0[13] &= ~0x400
    print(f'interrupt {k}: {c.count - start} instructions, thread resumed: {woke}')
    if woke:
        break
