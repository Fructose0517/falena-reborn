"""Minimal R3000A interpreter over a PCSX2 IOP RAM snapshot, to count real-kernel instructions."""
import struct, sys
M32=0xFFFFFFFF
def s32(x): x&=M32; return x-(1<<32) if x&0x80000000 else x
class CPU:
    def __init__(s, ram, hw):
        s.ram=bytearray(ram); s.hw=bytearray(hw); s.r=[0]*32; s.hi=s.lo=0
        s.pc=0; s.npc=4; s.cop0=[0]*32; s.count=0; s.trace=None; s.hwlog=[]
        s.cop0[12]=0x401  # Status: IEc=1, IM bit 10 (interrupt line)
    def phys(s,a):
        a&=0x1FFFFFFF
        return a
    def rd(s,a,n):
        p=s.phys(a)
        if p<0x200000: return int.from_bytes(s.ram[p:p+n],'little')
        if 0x1F800000<=p<0x1F810000:
            o=p-0x1F800000; v=int.from_bytes(s.hw[o:o+n],'little'); s.hwlog.append(('r',hex(p),hex(v),s.count))
            if p==0x1F801078: s.hw[o:o+4]=b'\0\0\0\0'  # I_CTRL read clears
            return v
        raise Exception(f'read {a:08x} pc={s.pc:08x}')
    def wr(s,a,n,v):
        if s.cop0[12]&0x10000: return  # isolated cache
        p=s.phys(a)
        if p<0x200000: s.ram[p:p+n]=(v&((1<<(8*n))-1)).to_bytes(n,'little'); return
        if 0x1F800000<=p<0x1F810000:
            o=p-0x1F800000; s.hw[o:o+n]=(v&((1<<(8*n))-1)).to_bytes(n,'little'); s.hwlog.append(('w',hex(p),hex(v))); return
        if p in (0x1FFE0130,0x1FFE0140,0x1FFE0144): return
        raise Exception(f'write {a:08x} pc={s.pc:08x}')
    def exc(s,code,epc):
        s.cop0[14]=epc; s.cop0[13]=(s.cop0[13]&~0x7C)|(code<<2)
        st=s.cop0[12]; s.cop0[12]=(st&~0x3F)|((st<<2)&0x3C)
        s.pc=0x80000080; s.npc=s.pc+4
    def step(s):
        pc=s.pc; w=s.rd(pc,4); s.count+=1
        if s.trace is not None: s.trace.append(pc)
        s.pc=s.npc; s.npc=(s.npc+4)&M32
        op=w>>26; rs=(w>>21)&31; rt=(w>>16)&31; rd=(w>>11)&31; sh=(w>>6)&31; fn=w&63
        imm=w&0xFFFF; simm=imm-0x10000 if imm&0x8000 else imm
        R=s.r
        def setr(i,v):
            if i: R[i]=v&M32
        def br(c):
            if c: s.npc=(pc+4+(simm<<2))&M32
        if op==0:
            if fn==0: setr(rd,R[rt]<<sh)
            elif fn==2: setr(rd,R[rt]>>sh)
            elif fn==3: setr(rd,s32(R[rt])>>sh)
            elif fn==4: setr(rd,R[rt]<<(R[rs]&31))
            elif fn==6: setr(rd,R[rt]>>(R[rs]&31))
            elif fn==7: setr(rd,s32(R[rt])>>(R[rs]&31))
            elif fn==8: s.npc=R[rs]
            elif fn==9: t=R[rs]; setr(rd,pc+8); s.npc=t
            elif fn==12: s.exc(8,pc); return 'syscall'
            elif fn==13: s.exc(9,pc); return 'break'
            elif fn==16: setr(rd,s.hi)
            elif fn==17: s.hi=R[rs]
            elif fn==18: setr(rd,s.lo)
            elif fn==19: s.lo=R[rs]
            elif fn==24: p=s32(R[rs])*s32(R[rt]); s.lo=p&M32; s.hi=(p>>32)&M32
            elif fn==25: p=R[rs]*R[rt]; s.lo=p&M32; s.hi=(p>>32)&M32
            elif fn==26:
                a,b=s32(R[rs]),s32(R[rt])
                if b: q=abs(a)//abs(b)*(1 if (a<0)==(b<0) else -1); s.lo=q&M32; s.hi=(a-q*b)&M32
            elif fn==27:
                if R[rt]: s.lo=R[rs]//R[rt]; s.hi=R[rs]%R[rt]
            elif fn in (32,33): setr(rd,R[rs]+R[rt])
            elif fn in (34,35): setr(rd,R[rs]-R[rt])
            elif fn==36: setr(rd,R[rs]&R[rt])
            elif fn==37: setr(rd,R[rs]|R[rt])
            elif fn==38: setr(rd,R[rs]^R[rt])
            elif fn==39: setr(rd,~(R[rs]|R[rt]))
            elif fn==42: setr(rd,int(s32(R[rs])<s32(R[rt])))
            elif fn==43: setr(rd,int(R[rs]<R[rt]))
            else: raise Exception(f'special {fn} at {pc:08x}')
        elif op==1:
            if rt&0x10: setr(31,pc+8)
            br(s32(R[rs])>=0 if rt&1 else s32(R[rs])<0)
        elif op==2: s.npc=(pc&0xF0000000)|((w&0x3FFFFFF)<<2)
        elif op==3: setr(31,pc+8); s.npc=(pc&0xF0000000)|((w&0x3FFFFFF)<<2)
        elif op==4: br(R[rs]==R[rt])
        elif op==5: br(R[rs]!=R[rt])
        elif op==6: br(s32(R[rs])<=0)
        elif op==7: br(s32(R[rs])>0)
        elif op in (8,9): setr(rt,R[rs]+simm)
        elif op==10: setr(rt,int(s32(R[rs])<simm))
        elif op==11: setr(rt,int(R[rs]<(simm&M32)))
        elif op==12: setr(rt,R[rs]&imm)
        elif op==13: setr(rt,R[rs]|imm)
        elif op==14: setr(rt,R[rs]^imm)
        elif op==15: setr(rt,imm<<16)
        elif op==16:
            if rs==0: setr(rt,s.cop0[rd])
            elif rs==4: s.cop0[rd]=R[rt]
            elif rs==16 and fn==16:
                st=s.cop0[12]; s.cop0[12]=(st&~0xF)|((st>>2)&0xF); return 'rfe'
            else: raise Exception(f'cop0 {w:08x} at {pc:08x}')
        elif op in (32,33,35,36,37):
            a=(R[rs]+simm)&M32; n={32:1,33:2,35:4,36:1,37:2}[op]; v=s.rd(a,n)
            if op==32 and v&0x80: v-=0x100
            if op==33 and v&0x8000: v-=0x10000
            setr(rt,v)
        elif op in (34,38):  # lwl/lwr
            a=(R[rs]+simm)&M32; al=a&~3; v=s.rd(al,4); k=a&3
            if op==34: sh_=(3-k)*8; R_=(R[rt]&((1<<sh_)-1))|((v<<sh_)&M32)
            else: sh_=k*8; R_=(R[rt]&~(M32>>sh_)&M32)|(v>>sh_)
            setr(rt,R_)
        elif op in (40,41,43):
            a=(R[rs]+simm)&M32; s.wr(a,{40:1,41:2,43:4}[op],R[rt])
        elif op in (42,46):
            a=(R[rs]+simm)&M32; al=a&~3; v=s.rd(al,4); k=a&3
            if op==42: sh_=(3-k)*8; nv=(v&~(M32>>sh_)&M32)|(R[rt]>>sh_)
            else: sh_=k*8; nv=(v&((1<<sh_)-1))|((R[rt]<<sh_)&M32)
            s.wr(al,4,nv)
        else: raise Exception(f'op {op} {w:08x} at {pc:08x}')
