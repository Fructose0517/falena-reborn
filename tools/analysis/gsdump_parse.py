"""Parse a PCSX2 GS dump (.gs, decompressed) and report draws with their GS state.

Usage: gsdump_parse.py DUMP.gs [--tbp HEX] [--max N] [--kicks [--state] [--z]] [--xfers] [--markers] [--vsync]
(--z appends each vertex's Z to --kicks; markers: MSCAL value ~0 = MSCNT, code 7 = bytes an
unmask window released)
Tracks register writes from PATH transfers (PACKED/REGLIST/IMAGE GIF tags) and
prints, for each primitive kick whose TEX0.TBP0 matches --tbp (or all), the
context registers (TEX0, TEX1, CLAMP, ALPHA, TEST, XYOFFSET) and the first
vertices (ST/UV/XYZ). Analysis aid only.
"""
import hashlib
import struct
import sys

REG = {0x00: 'PRIM', 0x01: 'RGBAQ', 0x02: 'ST', 0x03: 'UV', 0x04: 'XYZF2', 0x05: 'XYZ2', 0x06: 'TEX0_1',
       0x07: 'TEX0_2', 0x08: 'CLAMP_1', 0x09: 'CLAMP_2', 0x0A: 'FOG', 0x0C: 'XYZF3', 0x0D: 'XYZ3', 0x14: 'TEX1_1',
       0x15: 'TEX1_2', 0x18: 'XYOFFSET_1', 0x19: 'XYOFFSET_2', 0x1A: 'PRMODECONT', 0x1B: 'PRMODE', 0x3B: 'TEXA',
       0x42: 'ALPHA_1', 0x43: 'ALPHA_2', 0x47: 'TEST_1', 0x48: 'TEST_2', 0x4C: 'FRAME_1', 0x4D: 'FRAME_2',
       0x4E: 'ZBUF_1', 0x4F: 'ZBUF_2', 0x50: 'BITBLTBUF', 0x51: 'TRXPOS', 0x52: 'TRXREG', 0x53: 'TRXDIR'}
NEED = {0: 1, 1: 2, 2: 2, 3: 3, 4: 3, 5: 3, 6: 2, 7: 0}


def main():
    path = sys.argv[1]
    want = int(sys.argv[sys.argv.index('--tbp') + 1], 16) if '--tbp' in sys.argv else None
    limit = int(sys.argv[sys.argv.index('--max') + 1]) if '--max' in sys.argv else 40
    d = open(path, 'rb').read()
    if d[:8] == b'SKGSPKT1':  # our runtime's packet log (tools/cmake/gs-packet-record.cmake)
        pos = 8
    else:
        assert struct.unpack_from('<I', d, 0)[0] == 0xFFFFFFFF
        hsize = struct.unpack_from('<I', d, 4)[0]
        state_size = struct.unpack_from('<I', d, 12)[0]
        pos = 8 + hsize + state_size + 8192
    regs = {}
    prim = 0
    verts = []
    shown = 0
    draws = 0
    def fmt(name, v):
        if name == 'ST':
            st = struct.unpack('<fff', struct.pack('<QI', v & (2**64 - 1), v >> 64))
            return 'ST %.4f,%.4f Q %.4f' % st
        if name == 'UV':
            return 'UV %.2f,%.2f' % ((v & 0x3FFF) / 16, ((v >> 16) & 0x3FFF) / 16)
        if name == 'RGBAQ':
            return 'RGBA %08X Q %.4f' % (v & 0xFFFFFFFF, struct.unpack('<f', struct.pack('<I', v >> 32))[0])
        return '%s %.1f,%.1f' % (name, (v & 0xFFFF) / 16, ((v >> 16) & 0xFFFF) / 16)

    def write(reg, val):
        nonlocal prim, verts, shown, draws
        regs[reg] = val
        if reg == 0x00:
            prim = val; verts = []
            if '--verts' in sys.argv:
                print(f'P {val:X}')
        elif reg in (0x02, 0x03, 0x01):
            verts.append((REG[reg], val))
        elif reg in (0x04, 0x05, 0x0C, 0x0D):
            verts.append((REG[reg], val))
            nv = sum(1 for v in verts if v[0] in ('XYZF2', 'XYZ2', 'XYZF3', 'XYZ3'))
            if '--verts' in sys.argv:
                print('  V ' + ' '.join(fmt(n, v) for n, v in verts[-3:] if not n.startswith('XYZ')) + ' ' + fmt(REG[reg], val))
            if nv >= NEED.get(prim & 7, 3) and (nv == NEED.get(prim & 7, 3) or (prim & 7) in (4, 5)):
                draws += 1
                ctx = (prim >> 9) & 1
                tex0 = regs.get(0x06 + ctx, 0)
                xs = [(v & 0xFFFF) / 16 for n, v in verts if n.startswith('XYZ')][-NEED.get(prim & 7, 3):]
                ys = [((v >> 16) & 0xFFFF) / 16 for n, v in verts if n.startswith('XYZ')][-NEED.get(prim & 7, 3):]
                if '--kicks' in sys.argv:
                    last = [n + ' %.0f,%.0f' % ((v & 0xFFFF) / 16, ((v >> 16) & 0xFFFF) / 16)
                            + (',%d' % (((v >> 32) & 0xFFFFFF) if n.startswith('XYZF') else ((v >> 32) & 0xFFFFFFFF)) if '--z' in sys.argv else '')
                            for n, v in verts if n.startswith('XYZ')][-NEED.get(prim & 7, 3):]
                    extra = ''
                    if '--state' in sys.argv:
                        extra = (f"prim={prim:X} tex0={tex0:X} clamp={regs.get(0x08 + ctx, 0):X} tex1={regs.get(0x14 + ctx, 0):X} "
                                 f"test={regs.get(0x47 + ctx, 0):X} frame={regs.get(0x4C + ctx, 0):X} zbuf={regs.get(0x4E + ctx, 0):X} "
                                 f"texa={regs.get(0x3B, 0):X} fba={regs.get(0x4A + ctx, 0):X} pabe={regs.get(0x49, 0):X} "
                                 f"scissor={regs.get(0x40 + ctx, 0):X} xyoff={regs.get(0x18 + ctx, 0):X} ")
                    print(f"K prim={prim & 7} tbp={tex0 & 0x3FFF:04X} a={regs.get(0x42 + ctx, 0):X} abe={(prim >> 6) & 1} "
                          f"tme={(prim >> 4) & 1} rgba={regs.get(0x01, 0) & 0xFFFFFFFF:08X} " + extra + ' | '.join(last))
                if (want is None or (tex0 & 0x3FFF) == want) and (prim >> 4) & 1 and '--bbox' in sys.argv:
                    print(f"bbox tbp={tex0 & 0x3FFF:04X} alpha={regs.get(0x42 + ctx, 0):X} x={min(xs):.0f}..{max(xs):.0f} y={min(ys):.0f}..{max(ys):.0f}")
                if (want is None or (tex0 & 0x3FFF) == want) and (prim >> 4) & 1 and shown < limit and '--bbox' not in sys.argv:
                    shown += 1
                    t0 = tex0
                    print(f"draw#{draws} prim={prim & 7} ctxt={ctx} fst={(prim >> 8) & 1} abe={(prim >> 6) & 1} "
                          f"TEX0 tbp={t0 & 0x3FFF:04X} tbw={(t0 >> 14) & 0x3F} psm={(t0 >> 20) & 0x3F} tw={(t0 >> 26) & 0xF} "
                          f"th={(t0 >> 30) & 0xF} tcc={(t0 >> 34) & 1} tfx={(t0 >> 35) & 3} cbp={(t0 >> 37) & 0x3FFF:04X} | CLAMP={regs.get(0x08 + ctx, 0):016X} "
                          f"TEX1={regs.get(0x14 + ctx, 0):016X} ALPHA={regs.get(0x42 + ctx, 0):X} TEST={regs.get(0x47 + ctx, 0):X}")
                    for name, v in verts[:6]:
                        if name == 'ST':
                            s, t = struct.unpack('<ff', struct.pack('<Q', v & (2**64 - 1)))
                            print(f"     ST s={s:.4f} t={t:.4f}")
                        elif name == 'UV':
                            print(f"     UV u={(v & 0x3FFF) / 16:.2f} v={((v >> 16) & 0x3FFF) / 16:.2f}")
                        elif name == 'RGBAQ':
                            q = struct.unpack('<f', struct.pack('<I', v >> 32))[0]
                            print(f"     RGBA={v & 0xFFFFFFFF:08X} Q={q:.4f}")
                        else:
                            print(f"     {name} x={(v & 0xFFFF) / 16:.1f} y={((v >> 16) & 0xFFFF) / 16:.1f}")
                if (prim & 7) in (3, 6, 1, 0):
                    verts = []
                else:
                    keep = 0
                    # strips/fans keep the vertex history; trimming just bounds memory
                    verts = verts[-12:]
    while pos < len(d):
        kind = d[pos]; pos += 1
        if kind == 0:
            pth = d[pos]; size = struct.unpack_from('<I', d, pos + 1)[0]; pos += 5
            data = d[pos:pos + size]; pos += size
            p = 0
            while p + 16 <= len(data):
                lo, hi = struct.unpack_from('<QQ', data, p); p += 16
                nloop = lo & 0x7FFF; pre = (lo >> 46) & 1; pr = (lo >> 47) & 0x7FF; flg = (lo >> 58) & 3
                nreg = (lo >> 60) & 0xF or 16
                if pre and flg != 2:
                    write(0x00, pr)
                if flg == 0:
                    for _ in range(nloop):
                        for r in range(nreg):
                            if p + 16 > len(data):
                                break
                            reg = (hi >> (4 * r)) & 0xF
                            a, b = struct.unpack_from('<QQ', data, p); p += 16
                            if reg == 0xE:
                                write(b & 0xFF, a)
                            elif reg == 0x0:
                                write(0x00, a & 0x7FF)
                            elif reg == 0x1:
                                write(0x01, (a & 0xFF) | ((a >> 32) & 0xFF) << 8 | (b & 0xFF) << 16 | ((b >> 32) & 0xFF) << 24)
                            elif reg == 0x2:
                                write(0x02, a | (b & 0xFFFFFFFF) << 64)
                            elif reg == 0x3:
                                write(0x03, (a & 0x3FFF) | ((a >> 32) & 0x3FFF) << 16)
                            elif reg in (0x4, 0x5):
                                xyz = (a & 0xFFFF) | ((a >> 32) & 0xFFFF) << 16 | (((b >> 4) & 0xFFFFFF) << 32 if reg == 4 else (b & 0xFFFFFFFF) << 32)
                                adc = (b >> 47) & 1
                                write(0x0C if (reg == 4 and adc) else 0x0D if adc else (0x04 if reg == 4 else 0x05), xyz)
                            elif reg in (0x6, 0x7, 0x8, 0x9):
                                write(reg, a)
                elif flg == 1:
                    n = nloop * nreg
                    for i in range(n):
                        reg = (hi >> (4 * (i % nreg))) & 0xF
                        v = struct.unpack_from('<Q', data, p)[0]; p += 8
                        write(reg, v)
                    if n & 1:
                        p += 8
                else:
                    if '--xfers' in sys.argv:
                        blob = data[p:p + nloop * 16]
                        bb = regs.get(0x50, 0); tp = regs.get(0x51, 0); tr = regs.get(0x52, 0)
                        print(f"X dbp={(bb >> 32) & 0x3FFF:04X} dbw={(bb >> 48) & 0x3F} dpsm={(bb >> 56) & 0x3F:02X} "
                              f"dsa={(tp >> 32) & 0x7FF},{(tp >> 48) & 0x7FF} rr={tr & 0xFFF}x{(tr >> 32) & 0xFFF} "
                              f"qw={nloop} md5={hashlib.md5(blob).hexdigest()[:12]}")
                        if '--xdata' in sys.argv and nloop <= 8:
                            print('   ', ' '.join('%08X' % w for w in struct.unpack('<%dI' % (len(blob) // 4), blob)))
                    p += nloop * 16
        elif kind == 4:  # our recorder's ordering marker
            code = d[pos]; value = struct.unpack_from('<I', d, pos + 1)[0]; pos += 5
            if '--markers' in sys.argv:
                print(f"M {['', 'MSKPATH3', 'FLUSH', 'MSCAL', '', 'P3QUEUE', 'P3FLUSH'][code] if code < 7 else code} {value:X}")
        elif kind == 1:  # vsync
            pos += 1
            if '--vsync' in sys.argv:
                print('VSYNC')
        elif kind == 2:
            pos += 4
        elif kind == 3:
            pos += 8192
        else:
            break
    print('draws', draws)


if __name__ == '__main__':
    main()
