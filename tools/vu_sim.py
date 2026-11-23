"""Independent, simplified VU1 micro-mode simulator for differential checks.

Usage: vu_sim.py SNAPDIR INDEX [--trace START END] [--max N]

Loads vu1snapINDEX-pre-{code,data,state}.bin written by SUIKODEN_VU1_SNAPSHOT_AT,
runs from the saved PC (startPC is parsed from stderr.log, MSCNT resumes at the
state's pc), prints the GIF packets kicked by XGKICK, and compares the final data
memory with vu1snapINDEX-post-data.bin.

Timing model (documented VU rules, simplified): one instruction pair per cycle;
VF reads stall until in-flight FMAC/load writes of the read fields complete
(4 cycles); MAC/status/clip flags become visible 4 cycles after issue; Q from
DIV/SQRT after 7 cycles, RSQRT after 13 (reads take the current Q; a new divide
waits for the previous); integer results next cycle, ILW/ILWR after 4 (stall);
branches have one delay slot; the E bit stops after the following pair. Float
math uses IEEE single precision without the VU's non-IEEE clamping, except that
results are clamped to +/-FLT_MAX. This is an analysis aid, not an emulator.
"""

import re
import struct
import sys

import numpy as np

F32 = np.float32
FMAX = F32(3.4028234663852886e38)


def f32(x):
    with np.errstate(all="ignore"):
        v = F32(x)
    if np.isnan(v) or np.isinf(v):
        return FMAX if (np.isnan(v) or v > 0) else -FMAX
    return v


def bits(v):
    return struct.unpack("<I", struct.pack("<f", float(v)))[0]


def fromb(b):
    return F32(struct.unpack("<f", struct.pack("<I", b & 0xFFFFFFFF))[0])


def norm(v):
    """VU treats denormals as zero and NaN/Inf bit patterns as max values."""
    b = bits(v)
    e = (b >> 23) & 0xFF
    if e == 0:
        return F32(0.0)
    if e == 0xFF:
        return -FMAX if b >> 31 else FMAX
    return v


class VU:
    def __init__(self, code, data, state):
        self.code = code
        self.mem = bytearray(data)
        self.vf = [[F32(0)] * 4 for _ in range(32)]
        for r in range(32):
            self.vf[r] = [F32(x) for x in struct.unpack_from("<4f", state, r * 16)]
        self.vi = list(struct.unpack_from("<16i", state, 512))
        acc = struct.unpack_from("<4f", state, 576)
        self.acc = [F32(x) for x in acc]
        self.q, self.p, self.i = [F32(x) for x in struct.unpack_from("<3f", state, 592)]
        r, pc, mac, clip, status = struct.unpack_from("<5I", state, 604)
        self.r, self.pc, self.mac, self.clip, self.status = r, pc, mac, clip, status
        self.top = struct.unpack_from("<I", state, 0x268)[0] if len(state) > 0x26C else 0
        self.itop = 0
        self.vf[0] = [F32(0), F32(0), F32(0), F32(1)]
        self.vi[0] = 0
        self.cycle = 0
        self.vfready = [[0] * 4 for _ in range(32)]
        self.viready = [0] * 16
        self.pending = []  # (cycle, kind, payload)
        self.qbusy = 0
        self.kicks = []
        self.trace = None

    # memory helpers
    def ld(self, addr):
        a = (addr & 0x3FF) * 16
        return list(struct.unpack_from("<4I", self.mem, a))

    def st(self, addr, words, mask):
        a = (addr & 0x3FF) * 16
        cur = list(struct.unpack_from("<4I", self.mem, a))
        for c in range(4):
            if mask & (8 >> c):
                cur[c] = words[c] & 0xFFFFFFFF
        struct.pack_into("<4I", self.mem, a, *cur)

    def commit(self):
        keep = []
        for item in self.pending:
            when, kind, payload = item
            if when > self.cycle:
                keep.append(item)
                continue
            if kind == "vf":
                reg, mask, vals = payload
                for c in range(4):
                    if mask & (8 >> c) and reg:
                        self.vf[reg][c] = vals[c]
            elif kind == "acc":
                mask, vals = payload
                for c in range(4):
                    if mask & (8 >> c):
                        self.acc[c] = vals[c]
            elif kind == "vi":
                reg, val = payload
                if reg:
                    self.vi[reg] = ((val + 0x8000) & 0xFFFF) - 0x8000
            elif kind == "mac":
                self.mac = payload
            elif kind == "status":
                self.status = (self.status & ~0xF) | payload | ((payload & 0xF) << 6)
            elif kind == "clip":
                self.clip = payload
            elif kind == "q":
                self.q = payload
            elif kind == "p":
                self.p = payload
        self.pending = keep

    def tick(self):
        self.cycle += 1
        self.commit()


def dest(w):
    return (w >> 21) & 0xF


def comps(mask):
    return [c for c in range(4) if mask & (8 >> c)]


def run(vu, max_pairs=200000, trace=None):
    sys.path.insert(0, __file__.rsplit("/", 1)[0])
    import vu_disasm as dis

    pending_branch = None
    ebit_stop = False
    for _ in range(max_pairs):
        pc = vu.pc
        lo, up = struct.unpack_from("<II", vu.code, pc)
        ibit = up >> 31 & 1
        ebit = up >> 30 & 1
        # decode reads for stall computation
        ureads, uwrite = upper_usage(up)
        lreads, lwrite, vireads, viwrite = ([], None, [], None) if ibit else lower_usage(lo)
        ready = vu.cycle
        for reg, mask in ureads + lreads:
            for c in comps(mask):
                ready = max(ready, vu.vfready[reg][c])
        for reg in vireads:
            ready = max(ready, vu.viready[reg])
        if not ibit and (lo >> 25) == 0x40 and ((lo >> 6 & 0x1F) << 2 | (lo & 3)) in (0x38, 0x39, 0x3A):
            ready = max(ready, vu.qbusy)
        if not ibit and (lo >> 25) == 0x40 and ((lo >> 6 & 0x1F) << 2 | (lo & 3)) == 0x3B:
            ready = max(ready, vu.qbusy)
        while vu.cycle < ready:
            vu.tick()
        if trace and trace[0] <= pc <= trace[1]:
            u, _ = dis.upper(up)
            print(f"c{vu.cycle:6} {pc:04X} {u:36} {dis.lower(lo, pc, ibit):34} "
                  f"vi={vu.vi[1:16]} Q={vu.q:.6g}")
        newpc = (pc + 8) & 0x3FFF
        branch = exec_upper(vu, up)
        if ibit:
            vu.i = fromb(lo)
        else:
            br = exec_lower(vu, lo, pc)
            if br is not None:
                branch = br
        if pending_branch is not None:
            newpc = pending_branch
            pending_branch = None
        if branch is not None:
            pending_branch = branch
        vu.pc = newpc
        vu.tick()
        if ebit_stop:
            break
        if ebit:
            ebit_stop = True
    # drain
    for _ in range(20):
        vu.tick()


def upper_usage(w):
    op = w & 0x3F
    ft, fs, fd = (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    d = dest(w)
    if op >= 0x3C:
        sub = ((w >> 6) & 0x1F) << 2 | (w & 3)
        if sub == 0x2F:
            return [], None
        if sub in range(0x10, 0x18) or sub == 0x1D:
            return [(fs, d)], (ft, d)
        if sub == 0x1F:
            return [(fs, 0xE), (ft, 0x1)], None
        if sub < 0x1C:
            return [(fs, d), (ft, 8 >> (sub & 3))], None
        if sub in (0x1C, 0x1E, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27):
            return [(fs, d)], None
        if sub in (0x28, 0x29, 0x2A, 0x2C, 0x2D):
            return [(fs, d), (ft, d)], None
        if sub == 0x2E:
            return [(fs, 0xE), (ft, 0xE)], None
        return [], None
    if op < 0x1C:
        return [(fs, d), (ft, 8 >> (op & 3))], (fd, d)
    if op in (0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27):
        return [(fs, d)], (fd, d)
    if op == 0x2E:
        return [(fs, 0xE), (ft, 0xE)], (fd, d)
    return [(fs, d), (ft, d)], (fd, d)


def lower_usage(w):
    op = w >> 25
    it, is_ = (w >> 16) & 31, (w >> 11) & 31
    d = dest(w)
    reads, write, vir, viw = [], None, [], None
    if op == 0x40:
        fn = w & 0x3F
        if fn in (0x30, 0x31, 0x34, 0x35):
            return [], None, [is_ & 15, it & 15], (w >> 6) & 15
        if fn == 0x32:
            return [], None, [is_ & 15], it & 15
        sub = ((w >> 6) & 0x1F) << 2 | (w & 3)
        fsf, ftf = (w >> 21) & 3, (w >> 23) & 3
        if sub in (0x30, 0x31):
            return [(is_, d if sub == 0x30 else 0xF)], (it, d), [], None
        if sub in (0x34, 0x36):
            return [], (it, d), [is_ & 15], is_ & 15
        if sub in (0x35, 0x37):
            return [(is_, d)], None, [it & 15], it & 15
        if sub == 0x38 or sub == 0x3A:
            return [(is_, 8 >> fsf), (it, 8 >> ftf)], None, [], None
        if sub == 0x39:
            return [(it, 8 >> ftf)], None, [], None
        if sub == 0x3C:
            return [(is_, 8 >> fsf)], None, [], it & 15
        if sub == 0x3D:
            return [], (it, d), [is_ & 15], None
        if sub == 0x3E:
            return [], None, [is_ & 15], it & 15
        if sub == 0x3F:
            return [], None, [is_ & 15, it & 15], None
        if sub == 0x6C:
            return [], None, [is_ & 15], None
        if sub in (0x68, 0x69):
            return [], None, [], it & 15
        if sub == 0x64:
            return [], (it, d), [], None
        if sub >= 0x70:
            return [(is_, 0xF)], None, [], None
        return [], None, [], None
    if op == 0x00:
        return [], (it, d), [is_ & 15], None
    if op == 0x01:
        return [(is_, d)], None, [it & 15], None
    if op == 0x04:
        return [], None, [is_ & 15], it & 15
    if op == 0x05:
        return [], None, [is_ & 15, it & 15], None
    if op in (0x08, 0x09):
        return [], None, [is_ & 15], it & 15
    if op in (0x10, 0x12, 0x13, 0x1C):
        return [], None, [], 1 if op != 0x1C else it & 15
    if op in (0x14, 0x16, 0x17, 0x18, 0x1A, 0x1B):
        return [], None, [is_ & 15] if op >= 0x18 else [], it & 15
    if op == 0x24:
        return [], None, [is_ & 15], None
    if op == 0x25:
        return [], None, [is_ & 15], it & 15
    if op == 0x21:
        return [], None, [], it & 15
    if op in (0x28, 0x29):
        return [], None, [is_ & 15, it & 15], None
    if op in (0x2C, 0x2D, 0x2E, 0x2F):
        return [], None, [is_ & 15], None
    return [], None, [], None


def flags_for(vals, mask):
    mac = 0
    st = 0
    for c in range(4):
        if not mask & (8 >> c):
            continue
        v = vals[c]
        bitpos = 3 - c
        if v == 0:
            mac |= 1 << bitpos
        if bits(v) >> 31:
            mac |= 1 << (bitpos + 4)
    if mac & 0xF:
        st |= 1
    if mac & 0xF0:
        st |= 2
    return mac, st


def write_fmac(vu, reg, mask, vals, acc=False):
    vals = [f32(v) for v in vals]
    when = vu.cycle + 4
    if acc:
        vu.pending.append((vu.cycle + 1, "acc", (mask, vals)))
    else:
        vu.pending.append((when, "vf", (reg, mask, vals)))
        if reg:
            for c in comps(mask):
                vu.vfready[reg][c] = when
    mac, st = flags_for(vals, mask)
    vu.pending.append((when, "mac", mac))
    vu.pending.append((when, "status", st))


def exec_upper(vu, w):
    op = w & 0x3F
    ft, fs, fd = (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    d = dest(w)
    S = [norm(x) for x in vu.vf[fs]]
    T = [norm(x) for x in vu.vf[ft]]
    A = list(vu.acc)
    q, I = vu.q, vu.i
    with np.errstate(all="ignore"):
        if op >= 0x3C:
            sub = ((w >> 6) & 0x1F) << 2 | (w & 3)
            if sub == 0x2F:
                return None
            if sub in range(0x10, 0x14):
                sh = (0, 4, 12, 15)[sub - 0x10]
                vals = [F32(((bits(x) ^ 0x80000000) - 0x80000000) / (1 << sh)) for x in vu.vf[fs]]
                pend = (vu.cycle + 4, "vf", (ft, d, vals))
                vu.pending.append(pend)
                for c in comps(d):
                    vu.vfready[ft][c] = vu.cycle + 4
                return None
            if sub in range(0x14, 0x18):
                sh = (0, 4, 12, 15)[sub - 0x14]
                vals = []
                for x in vu.vf[fs]:
                    v = float(norm(x)) * (1 << sh)
                    v = max(min(int(v), 0x7FFFFFFF), -0x80000000)
                    vals.append(fromb(v & 0xFFFFFFFF))
                vu.pending.append((vu.cycle + 4, "vf", (ft, d, vals)))
                for c in comps(d):
                    vu.vfready[ft][c] = vu.cycle + 4
                return None
            if sub == 0x1D:
                vals = [F32(abs(float(x))) for x in S]
                vu.pending.append((vu.cycle + 4, "vf", (ft, d, vals)))
                for c in comps(d):
                    vu.vfready[ft][c] = vu.cycle + 4
                return None
            if sub == 0x1F:
                lim = abs(float(T[3]))
                f = 0
                for c, (pb, nb) in enumerate(((1, 2), (4, 8), (16, 32))):
                    if float(S[c]) > lim:
                        f |= pb
                    if float(S[c]) < -lim:
                        f |= nb
                vu.clip_work = ((getattr(vu, "clip_work", vu.clip) << 6) | f) & 0xFFFFFF
                vu.pending.append((vu.cycle + 4, "clip", vu.clip_work))
                return None
            bc = sub & 3
            ops = {0x00: lambda c: S[c] + T[bc], 0x04: lambda c: S[c] - T[bc],
                   0x08: lambda c: A[c] + S[c] * T[bc], 0x0C: lambda c: A[c] - S[c] * T[bc],
                   0x18: lambda c: S[c] * T[bc]}
            if sub < 0x1C and (sub & ~3) in ops:
                fn = ops[sub & ~3]
            else:
                fn = {0x1C: lambda c: S[c] * q, 0x1E: lambda c: S[c] * I, 0x20: lambda c: S[c] + q,
                      0x21: lambda c: A[c] + S[c] * q, 0x22: lambda c: S[c] + I, 0x23: lambda c: A[c] + S[c] * I,
                      0x24: lambda c: S[c] - q, 0x25: lambda c: A[c] - S[c] * q, 0x26: lambda c: S[c] - I,
                      0x27: lambda c: A[c] - S[c] * I, 0x28: lambda c: S[c] + T[c],
                      0x29: lambda c: A[c] + S[c] * T[c], 0x2A: lambda c: S[c] * T[c],
                      0x2C: lambda c: S[c] - T[c], 0x2D: lambda c: A[c] - S[c] * T[c]}.get(sub)
                if sub == 0x2E:  # OPMULA
                    vals = [S[1] * T[2], S[2] * T[0], S[0] * T[1], F32(0)]
                    write_fmac(vu, 0, 0xE, vals, acc=True)
                    return None
                if fn is None:
                    raise RuntimeError(f"upper special {sub:02X}")
            vals = [F32(fn(c)) if (d & (8 >> c)) else F32(0) for c in range(4)]
            write_fmac(vu, 0, d, vals, acc=True)
            return None
        bc = op & 3
        if op < 0x1C:
            base = op & ~3
            fn = {0x00: lambda c: S[c] + T[bc], 0x04: lambda c: S[c] - T[bc],
                  0x08: lambda c: A[c] + S[c] * T[bc], 0x0C: lambda c: A[c] - S[c] * T[bc],
                  0x10: lambda c: max(S[c], T[bc]), 0x14: lambda c: min(S[c], T[bc]),
                  0x18: lambda c: S[c] * T[bc]}[base]
        else:
            fn = {0x1C: lambda c: S[c] * q, 0x1D: lambda c: max(S[c], I), 0x1E: lambda c: S[c] * I,
                  0x1F: lambda c: min(S[c], I), 0x20: lambda c: S[c] + q, 0x21: lambda c: A[c] + S[c] * q,
                  0x22: lambda c: S[c] + I, 0x23: lambda c: A[c] + S[c] * I, 0x24: lambda c: S[c] - q,
                  0x25: lambda c: A[c] - S[c] * q, 0x26: lambda c: S[c] - I, 0x27: lambda c: A[c] - S[c] * I,
                  0x28: lambda c: S[c] + T[c], 0x29: lambda c: A[c] + S[c] * T[c], 0x2A: lambda c: S[c] * T[c],
                  0x2B: lambda c: max(S[c], T[c]), 0x2C: lambda c: S[c] - T[c],
                  0x2D: lambda c: A[c] - S[c] * T[c], 0x2F: lambda c: min(S[c], T[c])}.get(op)
            if op == 0x2E:  # OPMSUB
                vals = [A[0] - S[1] * T[2], A[1] - S[2] * T[0], A[2] - S[0] * T[1], F32(0)]
                write_fmac(vu, fd, d, vals)
                return None
            if fn is None:
                raise RuntimeError(f"upper {op:02X}")
        vals = [F32(fn(c)) if (d & (8 >> c)) else F32(0) for c in range(4)]
        write_fmac(vu, fd, d, vals)
    return None


def exec_lower(vu, w, pc):
    op = w >> 25
    it, is_, id_ = (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    d = dest(w)
    imm11 = w & 0x7FF
    if imm11 & 0x400:
        imm11 -= 0x800
    vi = vu.vi

    def setvi(reg, val, lat=1):
        reg &= 15
        if reg:
            vu.pending.append((vu.cycle + lat, "vi", (reg, val)))
            vu.viready[reg] = vu.cycle + lat

    def setvf(reg, mask, vals, lat=4):
        if reg:
            vu.pending.append((vu.cycle + lat, "vf", (reg, mask, vals)))
            for c in comps(mask):
                vu.vfready[reg][c] = vu.cycle + lat

    target = (pc + 8 + imm11 * 8) & 0x3FFF
    if op == 0x40:
        fn = w & 0x3F
        if fn == 0x30:
            setvi(id_, vi[is_ & 15] + vi[it & 15]); return None
        if fn == 0x31:
            setvi(id_, vi[is_ & 15] - vi[it & 15]); return None
        if fn == 0x32:
            imm5 = (w >> 6) & 0x1F
            setvi(it, vi[is_ & 15] + (imm5 - 32 if imm5 & 16 else imm5)); return None
        if fn == 0x34:
            setvi(id_, vi[is_ & 15] & vi[it & 15]); return None
        if fn == 0x35:
            setvi(id_, vi[is_ & 15] | vi[it & 15]); return None
        sub = ((w >> 6) & 0x1F) << 2 | (w & 3)
        fsf, ftf = (w >> 21) & 3, (w >> 23) & 3
        if sub == 0x30:
            setvf(it, d, list(vu.vf[is_])); return None
        if sub == 0x31:
            s = vu.vf[is_]
            setvf(it, d, [s[1], s[2], s[3], s[0]]); return None
        if sub in (0x34, 0x36):
            addr = vi[is_ & 15] if sub == 0x34 else vi[is_ & 15] - 1
            setvf(it, d, [fromb(x) for x in vu.ld(addr)])
            setvi(is_, vi[is_ & 15] + 1 if sub == 0x34 else addr)
            return None
        if sub in (0x35, 0x37):
            addr = vi[it & 15] if sub == 0x35 else vi[it & 15] - 1
            vu.st(addr, [bits(x) for x in vu.vf[is_]], d)
            setvi(it, vi[it & 15] + 1 if sub == 0x35 else addr)
            return None
        if sub in (0x38, 0x39, 0x3A):
            with np.errstate(all="ignore"):
                if sub == 0x38:
                    num, den = norm(vu.vf[is_][fsf]), norm(vu.vf[it][ftf])
                    val = f32(num / den) if den != 0 else FMAX
                    lat = 7
                elif sub == 0x39:
                    val = f32(np.sqrt(abs(float(norm(vu.vf[it][ftf])))))
                    lat = 7
                else:
                    den = np.sqrt(abs(float(norm(vu.vf[it][ftf]))))
                    val = f32(float(norm(vu.vf[is_][fsf])) / den) if den != 0 else FMAX
                    lat = 13
            vu.pending.append((vu.cycle + lat, "q", F32(val)))
            vu.qbusy = vu.cycle + lat
            return None
        if sub == 0x3B:
            return None
        if sub == 0x3C:
            setvi(it, bits(vu.vf[is_][fsf]) & 0xFFFF); return None
        if sub == 0x3D:
            v = vi[is_ & 15]
            setvf(it, d, [fromb(v & 0xFFFFFFFF)] * 4); return None
        if sub == 0x3E:
            words = vu.ld(vi[is_ & 15])
            c = comps(d)[0]
            setvi(it, words[c] & 0xFFFF, 4); return None
        if sub == 0x3F:
            vu.st(vi[is_ & 15], [vi[it & 15] & 0xFFFF] * 4, d); return None
        if sub == 0x64:
            setvf(it, d, [vu.p] * 4); return None
        if sub == 0x68:
            setvi(it, vu.top); return None
        if sub == 0x69:
            setvi(it, vu.itop); return None
        if sub == 0x6C:
            vu.kicks.append((vi[is_ & 15], bytes(vu.mem))); return None
        if sub == 0x7A:  # ERCPR
            x = float(norm(vu.vf[is_][fsf]))
            vu.pending.append((vu.cycle + 12, "p", f32(1.0 / x) if x else FMAX)); return None
        if sub == 0x7B:
            return None
        raise RuntimeError(f"lower special {sub:02X} at {pc:04X}")
    if op == 0x00:
        setvf(it, d, [fromb(x) for x in vu.ld(vi[is_ & 15] + imm11)]); return None
    if op == 0x01:
        vu.st(vi[it & 15] + imm11, [bits(x) for x in vu.vf[is_]], d); return None
    if op == 0x04:
        words = vu.ld(vi[is_ & 15] + imm11)
        setvi(it, words[comps(d)[0]] & 0xFFFF, 4); return None
    if op == 0x05:
        vu.st(vi[is_ & 15] + imm11, [vi[it & 15] & 0xFFFF] * 4, d); return None
    if op in (0x08, 0x09):
        imm15 = ((w >> 10) & 0x7800) | (w & 0x7FF)
        setvi(it, vi[is_ & 15] + (imm15 if op == 8 else -imm15)); return None
    if op == 0x10:
        setvi(1, 1 if (vu.clip & 0xFFFFFF) == (w & 0xFFFFFF) else 0); return None
    if op == 0x11:
        vu.pending.append((vu.cycle + 4, "clip", w & 0xFFFFFF)); vu.clip_work = w & 0xFFFFFF; return None
    if op == 0x12:
        setvi(1, 1 if vu.clip & w & 0xFFFFFF else 0); return None
    if op == 0x13:
        setvi(1, 1 if ((vu.clip | w) & 0xFFFFFF) == 0xFFFFFF else 0); return None
    if op == 0x1C:
        setvi(it, vu.clip & 0xFFF); return None
    if op == 0x1A:
        setvi(it, vi[is_ & 15] & vu.mac); return None
    if op == 0x1B:
        setvi(it, vi[is_ & 15] | vu.mac); return None
    if op == 0x18:
        setvi(it, 1 if (vi[is_ & 15] & 0xFFFF) == vu.mac else 0); return None
    if op in (0x14, 0x16, 0x17):
        imm12 = ((w >> 21) & 1) << 11 | (w & 0x7FF)
        s = vu.status & 0xFFF
        setvi(it, (1 if s == imm12 else 0) if op == 0x14 else (s & imm12 if op == 0x16 else s | imm12)); return None
    if op == 0x20:
        return target
    if op == 0x21:
        setvi(it, (pc + 16) // 8); return target
    if op == 0x24:
        return (vi[is_ & 15] * 8) & 0x3FFF
    if op == 0x25:
        setvi(it, (pc + 16) // 8); return (vi[is_ & 15] * 8) & 0x3FFF
    s_, t_ = vi[is_ & 15], vi[it & 15]
    cond = {0x28: s_ == t_, 0x29: s_ != t_, 0x2C: s_ < 0, 0x2D: s_ > 0, 0x2E: s_ <= 0, 0x2F: s_ >= 0}.get(op)
    if cond is None:
        raise RuntimeError(f"lower {op:02X} at {pc:04X}")
    return target if cond else None


def gif_vertices(mem, addr):
    out = []
    a = addr
    for _ in range(16):
        lo, hi = struct.unpack_from("<QQ", mem, (a & 0x3FF) * 16)
        nloop, eop, nreg, regs = lo & 0x7FFF, lo >> 15 & 1, (lo >> 60) & 0xF or 16, hi
        a += 1
        for v in range(nloop):
            for r in range(nreg):
                reg = (regs >> (4 * r)) & 0xF
                w = struct.unpack_from("<4I", mem, (a & 0x3FF) * 16)
                if reg in (4, 5):
                    out.append(((w[0] & 0xFFFF) / 16, (w[1] & 0xFFFF) / 16, w[3] >> 15 & 1))
                a += 1
        if eop:
            break
    return out


def main():
    d, k = sys.argv[1], int(sys.argv[2])
    trace = None
    if "--trace" in sys.argv:
        j = sys.argv.index("--trace")
        trace = (int(sys.argv[j + 1], 0), int(sys.argv[j + 2], 0))
    rd = lambda s: open(f"{d}/vu1snap{k}-{s}.bin", "rb").read()
    vu = VU(rd("pre-code"), rd("pre-data"), rd("pre-state"))
    log = open(f"{d}/stderr.log", errors="ignore").read()
    m = re.search(rf"\[VU1SNAP\] {k} (?:startPC=([0-9A-F]+)|MSCNT pc=([0-9A-F]+)) top=([0-9A-F]+) itop=([0-9A-F]+)", log)
    vu.pc = int(m.group(1) or m.group(2), 16)
    vu.top, vu.itop = int(m.group(3), 16), int(m.group(4), 16)
    run(vu, trace=trace)
    for addr, mem in vu.kicks:
        verts = gif_vertices(mem, addr)
        bad = sum(1 for x, y, _ in verts if not (1500 < x < 2600 and 1600 < y < 2500))
        print(f"XGKICK {addr}: {len(verts)} vertices, {bad} off-screen; first {verts[:3]}")
    post = rd("post-data")
    diff = [i for i in range(1024) if post[i * 16:i * 16 + 16] != bytes(vu.mem[i * 16:i * 16 + 16])]
    print(f"data qwords differing from interpreter post-state: {len(diff)} {diff[:12]}")


if __name__ == "__main__":
    main()
