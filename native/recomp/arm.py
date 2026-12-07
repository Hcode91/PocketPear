"""ARMv6 (ARM state) and VFPv2 instruction decoding.

decode(word, address) returns an Insn: its kind and fields, as the encoding defines them.
Only what iOS armv6 game code uses is covered; anything else decodes as kind 'undef'.
"""

CONDS = ['eq', 'ne', 'cs', 'cc', 'mi', 'pl', 'vs', 'vc', 'hi', 'ls', 'ge', 'lt', 'gt', 'le', 'al', 'nv']
DP_OPS = ['and', 'eor', 'sub', 'rsb', 'add', 'adc', 'sbc', 'rsc', 'tst', 'teq', 'cmp', 'cmn', 'orr', 'mov', 'bic', 'mvn']


class Insn:
    __slots__ = ('addr', 'word', 'kind', 'cond', 'f')

    def __init__(self, addr, word, kind, cond, **f):
        self.addr, self.word, self.kind, self.cond, self.f = addr, word, kind, cond, f

    def __getattr__(self, k):
        try:
            return self.f[k]
        except KeyError:
            raise AttributeError(k)

    def __repr__(self):
        return f'<{self.addr:#x} {self.kind}{"" if self.cond == 14 else CONDS[self.cond]} {self.f}>'


def bits(w, hi, lo):
    return (w >> lo) & ((1 << (hi - lo + 1)) - 1)


def ror(v, n):
    n &= 31
    return ((v >> n) | (v << (32 - n))) & 0xffffffff if n else v


def shifter(w):
    """Operand 2 of a data processing instruction."""
    if w & (1 << 25):
        rot = bits(w, 11, 8) * 2
        return {'imm': ror(bits(w, 7, 0), rot), 'imm_rot': rot}
    rm, stype = bits(w, 3, 0), bits(w, 6, 5)
    if w & (1 << 4):
        return {'rm': rm, 'stype': stype, 'rs': bits(w, 11, 8)}
    return {'rm': rm, 'stype': stype, 'sh': bits(w, 11, 7)}


def decode(w, a):
    cond = w >> 28
    op = bits(w, 27, 25)
    if cond == 0xf:
        if op == 0b101:                                   # blx imm
            off = bits(w, 23, 0)
            off = (off - (1 << 24) if off & (1 << 23) else off) * 4 + (bits(w, 24, 24) << 1)
            return Insn(a, w, 'blx_imm', 14, target=(a + 8 + off) & 0xffffffff)
        if (w & 0x0d70f000) == 0x0550f000:                 # pld
            return Insn(a, w, 'nop', 14)
        return Insn(a, w, 'undef', cond)
    if op == 0b000 or op == 0b001:
        if op == 0b000 and (w & 0x90) == 0x90:
            # multiplies, swap, extra loads/stores
            if bits(w, 6, 5) == 0:
                if bits(w, 27, 22) == 0:                  # mul / mla
                    return Insn(a, w, 'mul', cond, acc=bits(w, 21, 21), s=bits(w, 20, 20),
                                rd=bits(w, 19, 16), rn=bits(w, 15, 12), rs=bits(w, 11, 8), rm=bits(w, 3, 0))
                if bits(w, 27, 23) == 0b00001:            # umull/umlal/smull/smlal
                    return Insn(a, w, 'mull', cond, signed=bits(w, 22, 22), acc=bits(w, 21, 21),
                                s=bits(w, 20, 20), rdhi=bits(w, 19, 16), rdlo=bits(w, 15, 12),
                                rs=bits(w, 11, 8), rm=bits(w, 3, 0))
                if bits(w, 27, 23) == 0b00010 and bits(w, 21, 20) == 0:   # swp / swpb
                    return Insn(a, w, 'swp', cond, byte=bits(w, 22, 22), rn=bits(w, 19, 16),
                                rd=bits(w, 15, 12), rm=bits(w, 3, 0))
                if bits(w, 27, 23) == 0b00011:            # ldrex/strex (armv6)
                    return Insn(a, w, 'ldrex' if bits(w, 20, 20) else 'strex', cond,
                                rn=bits(w, 19, 16), rd=bits(w, 15, 12), rm=bits(w, 3, 0))
                return Insn(a, w, 'undef', cond)
            p, u, i, wb, l = (bits(w, 24, 24), bits(w, 23, 23), bits(w, 22, 22), bits(w, 21, 21), bits(w, 20, 20))
            sh = bits(w, 6, 5)
            if l:
                kind = {1: 'ldrh', 2: 'ldrsb', 3: 'ldrsh'}[sh]
            else:
                kind = {1: 'strh', 2: 'ldrd', 3: 'strd'}[sh]
            f = dict(p=p, u=u, wb=wb, rn=bits(w, 19, 16), rd=bits(w, 15, 12))
            if i:
                f['imm'] = (bits(w, 11, 8) << 4) | bits(w, 3, 0)
            else:
                f['rm'] = bits(w, 3, 0)
            return Insn(a, w, kind, cond, **f)
        opc = bits(w, 24, 21)
        s = bits(w, 20, 20)
        if opc >> 2 == 0b10 and not s:
            # miscellaneous: mrs, msr, bx, blx, clz, smulxy...
            if (w & 0x0ffffff0) == 0x012fff10:
                return Insn(a, w, 'bx', cond, rm=bits(w, 3, 0))
            if (w & 0x0ffffff0) == 0x012fff30:
                return Insn(a, w, 'blx_reg', cond, rm=bits(w, 3, 0))
            if (w & 0x0fff0ff0) == 0x016f0f10:
                return Insn(a, w, 'clz', cond, rd=bits(w, 15, 12), rm=bits(w, 3, 0))
            if (w & 0x0fbf0fff) == 0x010f0000:
                return Insn(a, w, 'mrs', cond, rd=bits(w, 15, 12), spsr=bits(w, 22, 22))
            if (w & 0x0fb0fff0) == 0x0120f000 or (w & 0x0fb0f000) == 0x0320f000:
                if (w & 0x0ffffff0) == 0x0320f000:                     # nop / yield hints
                    return Insn(a, w, 'nop', cond)
                return Insn(a, w, 'msr', cond, mask=bits(w, 19, 16), rm=bits(w, 3, 0),
                            imm=(None if not (w >> 25) & 1 else ror(bits(w, 7, 0), bits(w, 11, 8) * 2)))
            if bits(w, 27, 23) == 0b00010 and bits(w, 20, 20) == 0 and bits(w, 7, 7) == 1 and bits(w, 4, 4) == 0:
                # smulxy / smlaxy / smulwy / smlalxy
                o = bits(w, 22, 21)
                return Insn(a, w, 'smulxy', cond, op=o, x=bits(w, 5, 5), y=bits(w, 6, 6),
                            rd=bits(w, 19, 16), rn=bits(w, 15, 12), rs=bits(w, 11, 8), rm=bits(w, 3, 0))
            if bits(w, 27, 23) == 0b00010 and bits(w, 7, 4) == 0b0101:
                return Insn(a, w, 'qadd', cond, op=bits(w, 22, 21), rd=bits(w, 15, 12), rn=bits(w, 19, 16), rm=bits(w, 3, 0))
            return Insn(a, w, 'undef', cond)
        f = dict(op=DP_OPS[opc], s=s, rn=bits(w, 19, 16), rd=bits(w, 15, 12))
        f.update(shifter(w))
        return Insn(a, w, 'dp', cond, **f)
    if op == 0b010 or (op == 0b011 and not (w & 0x10)):
        f = dict(p=bits(w, 24, 24), u=bits(w, 23, 23), byte=bits(w, 22, 22), wb=bits(w, 21, 21),
                 rn=bits(w, 19, 16), rd=bits(w, 15, 12))
        if op == 0b010:
            f['imm'] = bits(w, 11, 0)
        else:
            f.update(rm=bits(w, 3, 0), stype=bits(w, 6, 5), sh=bits(w, 11, 7))
        return Insn(a, w, 'ldr' if bits(w, 20, 20) else 'str', cond, **f)
    if op == 0b011:
        # media instructions
        if (w & 0x0f8000f0) == 0x06800070 or (w & 0x0f8000f0) == 0x06a00070 or (w & 0x0f8000f0) == 0x06e00070 \
                or (w & 0x0fb000f0) == 0x06b00070 or (w & 0x0ff000f0) == 0x06f00070:
            # sxtb/sxth/uxtb/uxth (+ add forms), sxtb16/uxtb16
            sign = not bits(w, 22, 22)
            size = {0: 'b16', 2: 'b', 3: 'h'}.get(bits(w, 21, 20))
            if size is None:
                return Insn(a, w, 'undef', cond)
            return Insn(a, w, 'ext', cond, sign=sign, size=size, rn=bits(w, 19, 16), rd=bits(w, 15, 12),
                        rot=bits(w, 11, 10) * 8, rm=bits(w, 3, 0))
        if (w & 0x0fff0ff0) == 0x06bf0f30:
            return Insn(a, w, 'rev', cond, rd=bits(w, 15, 12), rm=bits(w, 3, 0))
        if (w & 0x0fff0ff0) == 0x06bf0fb0:
            return Insn(a, w, 'rev16', cond, rd=bits(w, 15, 12), rm=bits(w, 3, 0))
        if (w & 0x0fff0ff0) == 0x06ff0fb0:
            return Insn(a, w, 'revsh', cond, rd=bits(w, 15, 12), rm=bits(w, 3, 0))
        if (w & 0x0fe00030) == 0x06a00010 or (w & 0x0fe00030) == 0x06e00010:
            return Insn(a, w, 'sat', cond, unsigned=bits(w, 22, 22), sat=bits(w, 20, 16), rd=bits(w, 15, 12),
                        sh=bits(w, 11, 7), asr=bits(w, 6, 6), rn=bits(w, 3, 0))
        return Insn(a, w, 'undef', cond)
    if op == 0b100:
        return Insn(a, w, 'ldm' if bits(w, 20, 20) else 'stm', cond, p=bits(w, 24, 24), u=bits(w, 23, 23),
                    user=bits(w, 22, 22), wb=bits(w, 21, 21), rn=bits(w, 19, 16), regs=bits(w, 15, 0))
    if op == 0b101:
        off = bits(w, 23, 0)
        off = (off - (1 << 24) if off & (1 << 23) else off) * 4
        return Insn(a, w, 'bl' if w & (1 << 24) else 'b', cond, target=(a + 8 + off) & 0xffffffff)
    cp = bits(w, 11, 8)
    if op == 0b110:
        if cp not in (10, 11):
            return Insn(a, w, 'undef', cond)
        if bits(w, 24, 21) == 0b0010:                  # mcrr / mrrc: two core registers
            vm = bits(w, 3, 0)
            mbit = bits(w, 5, 5)
            return Insn(a, w, 'vmov2', cond, to_core=bits(w, 20, 20), double=(cp == 11),
                        rt=bits(w, 15, 12), rt2=bits(w, 19, 16),
                        vm=(vm if cp == 11 else (vm << 1) | mbit))
        p, u, d, wb, l = bits(w, 24, 24), bits(w, 23, 23), bits(w, 22, 22), bits(w, 21, 21), bits(w, 20, 20)
        rn, vd, imm8 = bits(w, 19, 16), bits(w, 15, 12), bits(w, 7, 0)
        dbl = cp == 11
        reg = vd if dbl else (vd << 1) | d
        if p and not wb:                                 # vldr / vstr
            return Insn(a, w, 'vldr' if l else 'vstr', cond, double=dbl, vd=reg, rn=rn, u=u, imm=imm8 * 4)
        # vldm / vstm (fldmx / fstmx when double with an odd count)
        count = imm8 // 2 if dbl else imm8
        return Insn(a, w, 'vldm' if l else 'vstm', cond, double=dbl, vd=reg, rn=rn, p=p, u=u, wb=wb,
                    count=count, words=imm8)
    # op == 0b111
    if w & (1 << 24):
        return Insn(a, w, 'svc', cond, imm=bits(w, 23, 0))
    if cp not in (10, 11):
        return Insn(a, w, 'undef', cond)
    dbl = cp == 11
    if w & 0x10:
        # mcr / mrc: core <-> single, fpscr
        opc1, l = bits(w, 23, 21), bits(w, 20, 20)
        vn, rt, nbit = bits(w, 19, 16), bits(w, 15, 12), bits(w, 7, 7)
        if opc1 == 0 and not dbl:
            return Insn(a, w, 'vmov_s', cond, to_core=l, sn=(vn << 1) | nbit, rt=rt)
        if opc1 in (0, 1) and dbl:                      # vmov.32 d[n][x] <-> core
            return Insn(a, w, 'vmov_d32', cond, to_core=l, dn=vn, half=opc1, rt=rt)
        if opc1 == 7:
            return Insn(a, w, 'vmrs' if l else 'vmsr', cond, reg=vn, rt=rt)
        return Insn(a, w, 'undef', cond)
    # cdp: VFP data processing
    p, dbit, q, r, s = bits(w, 23, 23), bits(w, 22, 22), bits(w, 21, 21), bits(w, 20, 20), bits(w, 6, 6)
    vn, vd, nbit, mbit, vm = bits(w, 19, 16), bits(w, 15, 12), bits(w, 7, 7), bits(w, 5, 5), bits(w, 3, 0)
    sreg = lambda v, b: (v << 1) | b
    rd = vd if dbl else sreg(vd, dbit)
    rn = vn if dbl else sreg(vn, nbit)
    rm = vm if dbl else sreg(vm, mbit)
    pqrs = (p << 3) | (q << 2) | (r << 1) | s
    ops = {0: 'vmla', 1: 'vmls', 2: 'vnmls', 3: 'vnmla', 4: 'vmul', 5: 'vnmul', 6: 'vadd', 7: 'vsub', 8: 'vdiv'}
    if pqrs in ops:
        return Insn(a, w, 'vfp3', cond, op=ops[pqrs], double=dbl, d=rd, n=rn, m=rm)
    if pqrs != 15:
        return Insn(a, w, 'undef', cond)
    ext = (vn << 1) | nbit
    names = {0: 'vmov', 1: 'vabs', 2: 'vneg', 3: 'vsqrt', 8: 'vcmp', 9: 'vcmpe', 10: 'vcmpz', 11: 'vcmpez',
             15: 'vcvt_prec', 16: 'vcvt_from_u', 17: 'vcvt_from_s', 24: 'vcvt_to_u', 25: 'vcvt_to_uz',
             26: 'vcvt_to_s', 27: 'vcvt_to_sz'}
    if ext not in names:
        return Insn(a, w, 'undef', cond)
    name = names[ext]
    if name == 'vcvt_prec':
        # double -> single (sz=1) or single -> double
        if dbl:
            return Insn(a, w, 'vfp2', cond, op=name, double=True, d=sreg(vd, dbit), m=vm)
        return Insn(a, w, 'vfp2', cond, op=name, double=False, d=vd, m=sreg(vm, mbit))
    if name in ('vcvt_from_u', 'vcvt_from_s'):
        return Insn(a, w, 'vfp2', cond, op=name, double=dbl, d=rd, m=sreg(vm, mbit))
    if name.startswith('vcvt_to'):
        return Insn(a, w, 'vfp2', cond, op=name, double=dbl, d=sreg(vd, dbit), m=rm)
    return Insn(a, w, 'vfp2', cond, op=name, double=dbl, d=rd, m=rm)


# ---------------------------------------------------------------------- Thumb (ARMv6, 16-bit)
THUMB_ALU = ['and', 'eor', 'lsl', 'lsr', 'asr', 'adc', 'sbc', 'ror', 'tst', 'neg', 'cmp', 'cmn', 'orr', 'mul',
             'bic', 'mvn']


def decode_thumb(h, h2, a):
    """Decodes the Thumb instruction at a (h: its halfword, h2: the next one, for bl/blx) into the same
    Insn kinds as decode() uses for ARM, so the emitter needs no Thumb cases. Every Insn carries
    ilen (its length, 2 or 4) and thumb=True; reads of pc give a + 4 (the emitter knows it from the function)."""
    T = dict(ilen=2, thumb=True)

    def I(kind, cond=14, **f):
        return Insn(a, h, kind, cond, **T, **f)

    def dp(op, rd, rn, s, **f):
        return I('dp', op=op, rd=rd, rn=rn, s=s, **f)
    top = h >> 11
    if top <= 2:                                            # lsl/lsr/asr #imm
        return dp('mov', bits(h, 2, 0), 0, 1, rm=bits(h, 5, 3), stype=top, sh=bits(h, 10, 6))
    if top == 3:                                            # add/sub reg or imm3
        op = 'sub' if h & 0x200 else 'add'
        if h & 0x400:
            return dp(op, bits(h, 2, 0), bits(h, 5, 3), 1, imm=bits(h, 8, 6), imm_rot=0)
        return dp(op, bits(h, 2, 0), bits(h, 5, 3), 1, rm=bits(h, 8, 6), stype=0, sh=0)
    if top <= 7:                                            # mov/cmp/add/sub #imm8
        op = ['mov', 'cmp', 'add', 'sub'][top - 4]
        rd = bits(h, 10, 8)
        return dp(op, rd, rd, 1, imm=bits(h, 7, 0), imm_rot=0)
    if h >> 10 == 0b010000:                                 # alu
        op = THUMB_ALU[bits(h, 9, 6)]
        rd, rm = bits(h, 2, 0), bits(h, 5, 3)
        if op in ('lsl', 'lsr', 'asr', 'ror'):
            return dp('mov', rd, 0, 1, rm=rd, stype=['lsl', 'lsr', 'asr', 'ror'].index(op), rs=rm)
        if op == 'neg':
            return dp('rsb', rd, rm, 1, imm=0, imm_rot=0)
        if op == 'mul':
            return I('mul', acc=0, s=1, rd=rd, rn=0, rs=rd, rm=rm)
        return dp(op, rd, rd, 1, rm=rm, stype=0, sh=0)
    if h >> 10 == 0b010001:                                 # hi registers, bx/blx
        op = bits(h, 9, 8)
        rd = (bits(h, 7, 7) << 3) | bits(h, 2, 0)
        rm = bits(h, 6, 3)
        if op == 3:
            return I('blx_reg' if h & 0x80 else 'bx', rm=rm)
        name = ['add', 'cmp', 'mov'][op]
        return dp(name, rd, rd, int(op == 1), rm=rm, stype=0, sh=0)
    if top == 9:                                            # ldr rd, [pc, #imm8*4]
        return I('ldr', p=1, u=1, byte=0, wb=0, rn=15, rd=bits(h, 10, 8), imm=bits(h, 7, 0) * 4)
    if h >> 12 == 0b0101:                                   # load/store, register offset
        o = bits(h, 11, 9)
        f = dict(p=1, u=1, wb=0, rn=bits(h, 5, 3), rd=bits(h, 2, 0), rm=bits(h, 8, 6))
        if o in (0, 2, 4, 6):
            return I('str' if o < 4 else 'ldr', byte=int(o in (2, 6)), stype=0, sh=0, **f)
        return I({1: 'strh', 3: 'ldrsb', 5: 'ldrh', 7: 'ldrsh'}[o], **f)
    if h >> 13 == 0b011:                                    # ldr/str(b) #imm5
        byte = bits(h, 12, 12)
        imm = bits(h, 10, 6) * (1 if byte else 4)
        return I('ldr' if h & 0x800 else 'str', p=1, u=1, byte=byte, wb=0, rn=bits(h, 5, 3), rd=bits(h, 2, 0), imm=imm)
    if h >> 12 == 0b1000:                                   # ldrh/strh #imm5*2
        return I('ldrh' if h & 0x800 else 'strh', p=1, u=1, wb=0, rn=bits(h, 5, 3), rd=bits(h, 2, 0),
                 imm=bits(h, 10, 6) * 2)
    if h >> 12 == 0b1001:                                   # ldr/str [sp, #imm8*4]
        return I('ldr' if h & 0x800 else 'str', p=1, u=1, byte=0, wb=0, rn=13, rd=bits(h, 10, 8), imm=bits(h, 7, 0) * 4)
    if h >> 12 == 0b1010:                                   # add rd, pc/sp, #imm8*4
        rd, imm = bits(h, 10, 8), bits(h, 7, 0) * 4
        if h & 0x800:
            return dp('add', rd, 13, 0, imm=imm, imm_rot=0)
        return dp('mov', rd, 0, 0, imm=((a + 4) & ~3) + imm, imm_rot=0)
    if h >> 12 == 0b1011:                                   # miscellaneous
        if h >> 8 == 0b10110000:                            # add/sub sp, #imm7*4
            return dp('sub' if h & 0x80 else 'add', 13, 13, 0, imm=bits(h, 6, 0) * 4, imm_rot=0)
        if bits(h, 10, 9) == 0b10:                          # push / pop
            regs = bits(h, 7, 0)
            if h & 0x800:
                return I('ldm', p=0, u=1, user=0, wb=1, rn=13, regs=regs | (bits(h, 8, 8) << 15))
            return I('stm', p=1, u=0, user=0, wb=1, rn=13, regs=regs | (bits(h, 8, 8) << 14))
        if h >> 8 == 0b10110010:                            # sxth/sxtb/uxth/uxtb
            o = bits(h, 7, 6)
            return I('ext', sign=o < 2, size='h' if o in (0, 2) else 'b', rn=15, rd=bits(h, 2, 0), rot=0, rm=bits(h, 5, 3))
        if h >> 8 == 0b10111010:                            # rev/rev16/revsh
            o = bits(h, 7, 6)
            kind = {0: 'rev', 1: 'rev16', 3: 'revsh'}.get(o)
            if kind:
                return I(kind, rd=bits(h, 2, 0), rm=bits(h, 5, 3))
        if h >> 5 == 0b10110110011 or (h & 0xfff7) == 0xb650:   # cps, setend
            return I('nop')
        if h == 0xbf00:
            return I('nop')
        return I('undef')
    if h >> 12 == 0b1100:                                   # stmia/ldmia rn!
        rn, regs = bits(h, 10, 8), bits(h, 7, 0)
        if h & 0x800:
            return I('ldm', p=0, u=1, user=0, wb=int(not regs >> rn & 1), rn=rn, regs=regs)
        return I('stm', p=0, u=1, user=0, wb=1, rn=rn, regs=regs)
    if h >> 12 == 0b1101:                                   # b<cond>, swi
        cond = bits(h, 11, 8)
        if cond == 15:
            return I('svc', imm=bits(h, 7, 0))
        if cond == 14:
            return I('undef')
        off = bits(h, 7, 0)
        off = (off - 256 if off & 0x80 else off) * 2
        return I('b', cond, target=(a + 4 + off) & 0xffffffff)
    if top == 0b11100:                                      # b
        off = bits(h, 10, 0)
        off = (off - 2048 if off & 0x400 else off) * 2
        return I('b', target=(a + 4 + off) & 0xffffffff)
    if top == 0b11110 and h2 is not None and h2 >> 11 in (0b11111, 0b11101):   # bl / blx pair
        hi = bits(h, 10, 0)
        hi = hi - 2048 if hi & 0x400 else hi
        t = (a + 4 + (hi << 12) + bits(h2, 10, 0) * 2) & 0xffffffff
        T['ilen'] = 4
        if h2 >> 11 == 0b11101:
            return I('blx_imm', target=t & ~3)
        return I('bl', target=t)
    return I('undef')
