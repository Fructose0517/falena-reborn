"""VU micro-instruction decoding shared by the VU1 translator tools.

decode_lower(word) / decode_upper(word) return the mnemonic; corpus records are
read with read_corpus(path). Analysis and code-generation aid only.
"""
import struct

LOWER_TOP = {0x00: 'LQ', 0x01: 'SQ', 0x04: 'ILW', 0x05: 'ISW', 0x08: 'IADDIU', 0x09: 'ISUBIU',
             0x10: 'FCEQ', 0x11: 'FCSET', 0x12: 'FCAND', 0x13: 'FCOR', 0x14: 'FSEQ', 0x15: 'FSSET',
             0x16: 'FSAND', 0x17: 'FSOR', 0x18: 'FMEQ', 0x1A: 'FMAND', 0x1B: 'FMOR', 0x1C: 'FCGET',
             0x20: 'B', 0x21: 'BAL', 0x24: 'JR', 0x25: 'JALR', 0x28: 'IBEQ', 0x29: 'IBNE',
             0x2C: 'IBLTZ', 0x2D: 'IBGTZ', 0x2E: 'IBLEZ', 0x2F: 'IBGEZ'}
LOWER_SPECIAL = {0x30: 'IADD', 0x31: 'ISUB', 0x32: 'IADDI', 0x34: 'IAND', 0x35: 'IOR'}
LOWER_EXT = {0x30: 'MOVE', 0x31: 'MR32', 0x34: 'LQI', 0x35: 'SQI', 0x36: 'LQD', 0x37: 'SQD', 0x38: 'DIV',
             0x39: 'SQRT', 0x3A: 'RSQRT', 0x3B: 'WAITQ', 0x3C: 'MTIR', 0x3D: 'MFIR', 0x3E: 'ILWR',
             0x3F: 'ISWR', 0x40: 'RNEXT', 0x41: 'RGET', 0x42: 'RINIT', 0x43: 'RXOR', 0x64: 'MFP',
             0x68: 'XTOP', 0x69: 'XITOP', 0x6C: 'XGKICK', 0x70: 'ESADD', 0x71: 'ERSADD', 0x72: 'ELENG',
             0x73: 'ERLENG', 0x74: 'EATANxy', 0x75: 'EATANxz', 0x76: 'ESUM', 0x78: 'ESQRT', 0x79: 'ERSQRT',
             0x7A: 'ERCPR', 0x7B: 'WAITP', 0x7C: 'ESIN', 0x7D: 'EATAN', 0x7E: 'EEXP'}
UPPER = {0: 'ADDbc', 4: 'SUBbc', 8: 'MADDbc', 12: 'MSUBbc', 16: 'MAXbc', 20: 'MINIbc', 24: 'MULbc'}
UPPER_SINGLE = {0x1C: 'MULq', 0x1D: 'MAXi', 0x1E: 'MULi', 0x1F: 'MINIi', 0x20: 'ADDq', 0x21: 'MADDq',
                0x22: 'ADDi', 0x23: 'MADDi', 0x24: 'SUBq', 0x25: 'MSUBq', 0x26: 'SUBi', 0x27: 'MSUBi',
                0x28: 'ADD', 0x29: 'MADD', 0x2A: 'MUL', 0x2B: 'MAX', 0x2C: 'SUB', 0x2D: 'MSUB',
                0x2E: 'OPMSUB', 0x2F: 'MINI'}
UPPER_EXT = {0x00: 'ADDAbc', 0x04: 'SUBAbc', 0x08: 'MADDAbc', 0x0C: 'MSUBAbc', 0x10: 'ITOF', 0x14: 'FTOI',
             0x18: 'MULAbc', 0x1C: 'MULAq', 0x1D: 'ABS', 0x1E: 'MULAi', 0x1F: 'CLIP', 0x20: 'ADDAq',
             0x21: 'MADDAq', 0x22: 'ADDAi', 0x23: 'MADDAi', 0x24: 'SUBAq', 0x25: 'MSUBAq', 0x26: 'SUBAi',
             0x27: 'MSUBAi', 0x28: 'ADDA', 0x29: 'MADDA', 0x2A: 'MULA', 0x2C: 'SUBA', 0x2D: 'MSUBA',
             0x2E: 'OPMULA', 0x2F: 'NOP'}
BRANCHES = {'B', 'BAL', 'JR', 'JALR', 'IBEQ', 'IBNE', 'IBLTZ', 'IBGTZ', 'IBLEZ', 'IBGEZ'}


def decode_lower(w):
    top = w >> 25
    if top != 0x40:
        return LOWER_TOP.get(top, 'RES%02X' % top)
    low = w & 0x3F
    if low < 0x3C:
        return LOWER_SPECIAL.get(low, 'RESS%02X' % low)
    ext = (((w >> 6) & 0x1F) << 2) | (w & 3)
    return LOWER_EXT.get(ext, 'RESX%02X' % ext)


def decode_upper(w):
    op = w & 0x3F
    if op < 0x1C:
        return UPPER.get(op & ~3, 'RESU%02X' % op)
    if op < 0x3C:
        return UPPER_SINGLE.get(op, 'RESU%02X' % op)
    ext = (((w >> 6) & 0x1F) << 2) | (w & 3)
    if ext < 0x1C:
        return UPPER_EXT.get(ext & ~3, 'RESUX%02X' % ext)
    return UPPER_EXT.get(ext, 'RESUX%02X' % ext)


def imm11(w):
    v = w & 0x7FF
    return v - 0x800 if v & 0x400 else v


def read_corpus(path):
    """Yields (kind, entry_pc, code, pre_data, pre_state, post_data, post_state)."""
    with open(path, 'rb') as f:
        assert f.read(8) == b'SKVU1C01'
        while True:
            h = f.read(32)
            if len(h) < 32:
                return
            _, kind, pc, top, itop, ss, cs, ds = struct.unpack('<8I', h)
            code = f.read(cs); pre_d = f.read(ds); pre_s = f.read(ss); post_d = f.read(ds); post_s = f.read(ss)
            if kind == 1:
                pc = struct.unpack_from('<I', pre_s, 608)[0]
            yield kind, pc, code, pre_d, pre_s, post_d, post_s
