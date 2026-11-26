"""Disassemble a PS2 VU micro-memory dump (pairs of 32-bit lower/upper words).

Usage: vu_disasm.py CODE.bin [START [END]]   (byte addresses, hex accepted)
Analysis aid only; mnemonics follow the Sony VU user manual.
"""

import struct
import sys

BC = "xyzw"
UPPER_BC = {0x00: "ADD", 0x04: "SUB", 0x08: "MADD", 0x0C: "MSUB", 0x10: "MAX", 0x14: "MINI", 0x18: "MUL"}
UPPER = {0x1C: "MULq", 0x1D: "MAXi", 0x1E: "MULi", 0x1F: "MINIi", 0x20: "ADDq", 0x21: "MADDq", 0x22: "ADDi",
         0x23: "MADDi", 0x24: "SUBq", 0x25: "MSUBq", 0x26: "SUBi", 0x27: "MSUBi", 0x28: "ADD", 0x29: "MADD",
         0x2A: "MUL", 0x2B: "MAX", 0x2C: "SUB", 0x2D: "MSUB", 0x2E: "OPMSUB", 0x2F: "MINI"}
UPPER_SPECIAL_BC = {0x00: "ADDA", 0x04: "SUBA", 0x08: "MADDA", 0x0C: "MSUBA", 0x18: "MULA"}
UPPER_SPECIAL = {0x10: "ITOF0", 0x11: "ITOF4", 0x12: "ITOF12", 0x13: "ITOF15", 0x14: "FTOI0", 0x15: "FTOI4",
                 0x16: "FTOI12", 0x17: "FTOI15", 0x1C: "MULAq", 0x1D: "ABS", 0x1E: "MULAi", 0x1F: "CLIPw",
                 0x20: "ADDAq", 0x21: "MADDAq", 0x22: "ADDAi", 0x23: "MADDAi", 0x24: "SUBAq", 0x25: "MSUBAq",
                 0x26: "SUBAi", 0x27: "MSUBAi", 0x28: "ADDA", 0x29: "MADDA", 0x2A: "MULA", 0x2C: "SUBA",
                 0x2D: "MSUBA", 0x2E: "OPMULA", 0x2F: "NOP"}
LOWER_SPECIAL = {0x30: "MOVE", 0x31: "MR32", 0x34: "LQI", 0x35: "SQI", 0x36: "LQD", 0x37: "SQD", 0x38: "DIV",
                 0x39: "SQRT", 0x3A: "RSQRT", 0x3B: "WAITQ", 0x3C: "MTIR", 0x3D: "MFIR", 0x3E: "ILWR",
                 0x3F: "ISWR", 0x40: "RNEXT", 0x41: "RGET", 0x42: "RINIT", 0x43: "RXOR", 0x64: "MFP",
                 0x68: "XTOP", 0x69: "XITOP", 0x6C: "XGKICK", 0x70: "ESADD", 0x71: "ERSADD", 0x72: "ELENG",
                 0x73: "ERLENG", 0x74: "EATANxy", 0x75: "EATANxz", 0x76: "ESUM", 0x78: "ESQRT", 0x79: "ERSQRT",
                 0x7A: "ERCPR", 0x7B: "WAITP", 0x7C: "ESIN", 0x7D: "EATAN", 0x7E: "EEXP"}
LOWER_MACRO = {0x30: "IADD", 0x31: "ISUB", 0x32: "IADDI", 0x34: "IAND", 0x35: "IOR"}


def dest(word):
    d = (word >> 21) & 0xF
    return "".join(c for c, bit in zip("xyzw", (8, 4, 2, 1)) if d & bit)


def sext(value, bits):
    return value - (1 << bits) if value & (1 << (bits - 1)) else value


def upper(word):
    flags = "".join(f for f, b in (("I", 31), ("E", 30), ("M", 29), ("D", 28), ("T", 27)) if word >> b & 1)
    op = word & 0x3F
    ft, fs, fd = (word >> 16) & 31, (word >> 11) & 31, (word >> 6) & 31
    dx = dest(word)
    if op < 0x1C and (op & ~3) in UPPER_BC:
        text = f"{UPPER_BC[op & ~3]}{BC[op & 3]}.{dx} vf{fd}, vf{fs}, vf{ft}{BC[op & 3]}"
    elif op in UPPER:
        text = f"{UPPER[op]}.{dx} vf{fd}, vf{fs}, vf{ft}"
    elif op >= 0x3C:
        sub = ((word >> 6) & 0x1F) << 2 | (word & 3)
        if sub < 0x1C and (sub & ~3) in UPPER_SPECIAL_BC:
            text = f"{UPPER_SPECIAL_BC[sub & ~3]}{BC[sub & 3]}.{dx} ACC, vf{fs}, vf{ft}{BC[sub & 3]}"
        elif sub == 0x2F:
            text = "NOP"
        elif sub in UPPER_SPECIAL:
            name = UPPER_SPECIAL[sub]
            if name.startswith(("ITOF", "FTOI", "ABS")):
                text = f"{name}.{dx} vf{ft}, vf{fs}"
            elif name == "CLIPw":
                text = f"CLIPw.xyz vf{fs}, vf{ft}w"
            else:
                text = f"{name}.{dx} ACC, vf{fs}, vf{ft}"
        else:
            text = f"upper?{sub:02X}"
    else:
        text = f"upper?{op:02X}"
    return text, flags


def lower(word, pc, ibit):
    if ibit:
        return f"LOI {struct.unpack('<f', struct.pack('<I', word))[0]:g}"
    op = word >> 25
    it, is_, id_ = (word >> 16) & 31, (word >> 11) & 31, (word >> 6) & 31
    dx = dest(word)
    imm11 = sext(word & 0x7FF, 11)
    if op == 0x40:
        fn = word & 0x3F
        if fn in LOWER_MACRO:
            if fn == 0x32:
                return f"IADDI vi{it}, vi{is_}, {sext((word >> 6) & 0x1F, 5)}"
            return f"{LOWER_MACRO[fn]} vi{id_}, vi{is_}, vi{it}"
        if fn >= 0x3C:
            sub = ((word >> 6) & 0x1F) << 2 | (word & 3)
            name = LOWER_SPECIAL.get(sub, f"lower?{sub:02X}")
            fsf = BC[(word >> 21) & 3]
            ftf = BC[(word >> 23) & 3]
            if name in ("NOP",) or sub == 0x7B or sub == 0x3B:
                return name
            if name in ("DIV", "RSQRT"):
                return f"{name} Q, vf{is_}{fsf}, vf{it}{ftf}"
            if name == "SQRT":
                return f"SQRT Q, vf{it}{ftf}"
            if name in ("MOVE", "MR32"):
                return f"{name}.{dx} vf{it}, vf{is_}"
            if name in ("LQI", "LQD"):
                return f"{name}.{dx} vf{it}, (vi{is_}{'++' if name == 'LQI' else '--'})"
            if name in ("SQI", "SQD"):
                return f"{name}.{dx} vf{is_}, (vi{it}{'++' if name == 'SQI' else '--'})"
            if name == "MTIR":
                return f"MTIR vi{it}, vf{is_}{fsf}"
            if name == "MFIR":
                return f"MFIR.{dx} vf{it}, vi{is_}"
            if name in ("ILWR", "ISWR"):
                return f"{name}.{dx} vi{it}, (vi{is_})"
            if name in ("XTOP", "XITOP"):
                return f"{name} vi{it}"
            if name == "XGKICK":
                return f"XGKICK vi{is_}"
            if name == "MFP":
                return f"MFP.{dx} vf{it}, P"
            if name.startswith("E") or name in ("RNEXT", "RGET", "RINIT", "RXOR"):
                return f"{name} vf{is_}{fsf}"
            return name
        return f"lower?40:{fn:02X}"
    if op == 0x00:
        return f"LQ.{dx} vf{it}, {imm11}(vi{is_})"
    if op == 0x01:
        return f"SQ.{dx} vf{is_}, {imm11}(vi{it})"
    if op == 0x04:
        return f"ILW.{dx} vi{it}, {imm11}(vi{is_})"
    if op == 0x05:
        return f"ISW.{dx} vi{it}, {imm11}(vi{is_})"
    if op in (0x08, 0x09):
        imm15 = ((word >> 10) & 0x7800) | (word & 0x7FF)
        return f"{'IADDIU' if op == 8 else 'ISUBIU'} vi{it}, vi{is_}, {imm15}"
    if op in (0x10, 0x11, 0x12, 0x13):
        return f"{('FCEQ', 'FCSET', 'FCAND', 'FCOR')[op - 0x10]} vi1, 0x{word & 0xFFFFFF:06X}"
    if op in (0x14, 0x15, 0x16, 0x17):
        imm12 = ((word >> 21) & 1) << 11 | (word & 0x7FF)
        return f"{('FSEQ', 'FSSET', 'FSAND', 'FSOR')[op - 0x14]} vi{it}, 0x{imm12:03X}"
    if op in (0x18, 0x1A, 0x1B):
        return f"{ {0x18: 'FMEQ', 0x1A: 'FMAND', 0x1B: 'FMOR'}[op]} vi{it}, vi{is_}"
    if op == 0x1C:
        return f"FCGET vi{it}"
    target = (pc + 8 + imm11 * 8) & 0x3FFF
    if op in (0x20, 0x21):
        return f"{'B' if op == 0x20 else 'BAL vi%d,' % it} 0x{target:04X}"
    if op in (0x24, 0x25):
        return f"{'JR' if op == 0x24 else 'JALR vi%d,' % it} vi{is_}"
    names = {0x28: "IBEQ", 0x29: "IBNE", 0x2C: "IBLTZ", 0x2D: "IBGTZ", 0x2E: "IBLEZ", 0x2F: "IBGEZ"}
    if op in names:
        if op in (0x28, 0x29):
            return f"{names[op]} vi{it}, vi{is_}, 0x{target:04X}"
        return f"{names[op]} vi{is_}, 0x{target:04X}"
    return f"lower?{op:02X} {word:08X}"


def main():
    data = open(sys.argv[1], "rb").read()
    start = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0
    end = int(sys.argv[3], 0) if len(sys.argv) > 3 else len(data)
    for pc in range(start & ~7, min(end, len(data)), 8):
        lo, up = struct.unpack_from("<II", data, pc)
        utext, flags = upper(up)
        ltext = lower(lo, pc, up >> 31 & 1)
        print(f"{pc:04X} {flags:3} {utext:38} {ltext}")


if __name__ == "__main__":
    main()
