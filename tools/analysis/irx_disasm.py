"""Disassemble an IRX module range (.text-relative addresses) and name import stubs (needs capstone).
usage: tools/analysis/irx_disasm.py FILE START END   (hex, .text-relative)
       tools/analysis/irx_disasm.py FILE --imports
       tools/analysis/irx_disasm.py FILE --calls-to OFFSET
"""
import struct, sys
import capstone

path = sys.argv[1]
raw = open(path, 'rb').read()
phoff, = struct.unpack_from('<I', raw, 0x1C)
phnum, = struct.unpack_from('<H', raw, 0x2C)
seg = None
for i in range(phnum):
    p = struct.unpack_from('<8I', raw, phoff + 32 * i)
    if p[0] == 1:
        seg = p
        break
off, filesz = seg[1], seg[4]
text = raw[off:off + filesz]

imports = {}
for o in range(0, len(text) - 20, 4):
    if struct.unpack_from('<I', text, o)[0] == 0x41E00000:
        name = text[o + 12:o + 20].split(b'\0')[0].decode('latin1')
        p = o + 20
        while p + 8 <= len(text):
            a, b = struct.unpack_from('<II', text, p)
            if a == 0x03E00008 and (b >> 16) == 0x2400:
                imports[p] = f'{name}:{b & 0xFFFF}'
                p += 8
            else:
                break

md = capstone.Cs(capstone.CS_ARCH_MIPS, capstone.CS_MODE_MIPS32 + capstone.CS_MODE_LITTLE_ENDIAN)

def dis(start, end):
    for ins in md.disasm(text[start:end], start):
        extra = ''
        if ins.mnemonic in ('jal', 'j'):
            t = int(ins.op_str, 16)
            if t in imports:
                extra = '  ; ' + imports[t]
        print(f'{ins.address:06X}: {ins.mnemonic:8} {ins.op_str}{extra}')

if sys.argv[2] == '--imports':
    for k, v in sorted(imports.items()):
        print(f'{k:06X} {v}')
elif sys.argv[2] == '--calls-to':
    target = int(sys.argv[3], 16)
    for o in range(0, len(text) - 3, 4):
        w = struct.unpack_from('<I', text, o)[0]
        if w >> 26 == 3 and ((w & 0x3FFFFFF) << 2) == target:
            print(f'{o:06X}')
else:
    dis(int(sys.argv[2], 16), int(sys.argv[3], 16))
