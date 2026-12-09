"""ARMv6 Mach-O executable -> C.

Each guest function becomes `void F_<addr>(CPU *c)`. Registers live in the CPU struct, guest
memory is one flat 4 GB region (M + address). Branches inside a function become gotos, calls
become C calls (so a return is a C return), calls through registers go to dispatch(), and calls
to imported functions go to the native implementations in the runtime (IMP_<name>).

Usage: recomp.py <executable> <output dir>
"""
import array
import bisect
import functools
import collections
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
from arm import decode, decode_thumb, DP_OPS  # noqa: E402
from macho import MachO  # noqa: E402

COND_C = ['c->z', '!c->z', 'c->cf', '!c->cf', 'c->n', '!c->n', 'c->v', '!c->v',
          '(c->cf && !c->z)', '(!c->cf || c->z)', '(c->n == c->v)', '(c->n != c->v)',
          '(!c->z && c->n == c->v)', '(c->z || c->n != c->v)', '1', '0']
LOGICAL = {'and', 'eor', 'tst', 'teq', 'orr', 'mov', 'bic', 'mvn'}
FUNCS_PER_FILE = 250


def cname(sym):
    """A C identifier for an import name."""
    out = ''.join(ch if ch.isalnum() else '_' for ch in sym)
    return out


class Function:
    def __init__(self, entry, name, thumb=False):
        self.entry, self.name, self.thumb = entry, name, thumb
        self.insns = {}             # addr -> Insn, only while the function is walked or written
        self.addrs = None           # the function's instruction addresses, kept between the two
        self.labels = {entry}
        self.tables = {}            # addr of the jump -> list of targets
        self.switches = {}          # addr of a call to a ___switch helper -> its targets (the last: default)
        self.far_jumps = set()      # Thumb bl used as a long branch inside the function


class Recompiler:
    def __init__(self, path):
        self.m = MachO(open(path, 'rb').read())
        text = self.m.sections['__text']
        self.text_lo, self.text_hi = text.addr, text.addr + text.size
        self.imports = self.m.imports()
        self.stubs = {a: n for a, (k, n) in self.imports.items() if k == 'stub'}
        # Imports the game defines itself (C++ weak definitions: template code, typeinfo, guard variables)
        # bind to the game's own copy, as dyld does; Battlefield has 20,000 of them.
        self.own = self.m.own_definitions()
        self.funcs = dict(self.m.functions())
        # where each symbol's function ends: the next symbol (for Thumb far jumps, below)
        self.symbol_starts = sorted(self.funcs)
        self.thumb = self.m.thumb_functions()   # entries that are Thumb code
        self.pc_off = 8                         # what a read of pc adds to the instruction's address
        # Thumb switch statements call a helper that reads a table placed right after the call and
        # jumps into the caller: ___switch8 (signed byte offsets), ___switchu8, ___switch16, ___switch32
        # (a big game reaches them through linker branch islands, "___switch16.island")
        self.switch_helpers = {a: n[len('___switch'):].replace('.island', '') for a, n in self.funcs.items()
                               if n.replace('.island', '') in ('___switch8', '___switchu8', '___switch16', '___switch32')}
        self.problems = collections.Counter()
        if self.m.bind_addends:
            self.problems['bound pointer with an addend (left unbound)'] += len(self.m.bind_addends)

    def word(self, a):
        return self.m.u32(a)

    def insn(self, a, thumb=False):
        if thumb:
            h = self.m.u16(a)
            return None if h is None else decode_thumb(h, self.m.u16(a + 2), a)
        w = self.word(a)
        return None if w is None else decode(w, a)

    # ------------------------------------------------------------------ discovery
    def discover(self):
        """Finds every function's instructions, adding functions only reached by bl."""
        todo = sorted(self.funcs)
        self.functions = {}
        self.funcs_seen_arm = set()
        seen = set()
        while todo:
            e = todo.pop()
            if e in seen or not (self.text_lo <= e < self.text_hi):
                continue
            seen.add(e)
            f = Function(e, self.funcs.get(e, f'sub_{e:x}'), e in self.thumb)
            self.functions[e] = f
            for t, thumb in self.walk(f):
                if t not in seen and self.text_lo <= t < self.text_hi:
                    self.funcs.setdefault(t, f'sub_{t:x}')
                    if thumb and t not in self.funcs_seen_arm:
                        self.thumb.add(t)
                    elif not thumb and t not in self.thumb:
                        self.funcs_seen_arm.add(t)
                    todo.append(t)
            # Decoded instructions are large; a big game (Battlefield: 4 million of them) would not fit
            # in memory at once, so only the addresses are kept, and load() decodes them again.
            f.addrs = array.array('I', sorted(f.insns))
            f.insns = {}

    def load(self, f):
        """Decodes f's instructions again (discover() keeps only their addresses)."""
        if not f.insns and f.addrs is not None:
            f.insns = {a: self.insn(a, f.thumb) for a in f.addrs}
        return f.insns

    @staticmethod
    def unload(f):
        f.insns = {}

    def walk(self, f):
        """Follows f's control flow from its entry; returns the call targets it found, as (address, thumb)."""
        calls = set()
        th = f.thumb
        work = [f.entry]
        while work:
            a = work.pop()
            while a not in f.insns and self.text_lo <= a < self.text_hi:
                if a != f.entry and a in self.funcs and a in f.labels and False:
                    break
                i = self.insn(a, th)
                if i is None:
                    break
                f.insns[a] = i
                nxt = a + i.f.get('ilen', 4)
                end = False
                k = i.kind
                if k in ('b', 'bl', 'blx_imm'):
                    t = i.target
                    if k == 'b':
                        if t in self.funcs and t != f.entry or not (self.text_lo <= t < self.text_hi):
                            calls.add((t, th))              # tail call
                        else:
                            f.labels.add(t)
                            work.append(t)
                        end = i.cond == 14
                    elif k == 'bl' and th and self.inside(f.entry, t):
                        # Thumb-1's b reaches only 2 KB, so the compiler jumps further inside a function
                        # with bl (the return address it leaves in lr is never used)
                        f.far_jumps.add(a)
                        f.labels.add(t)
                        work.append(t)
                        break
                    elif t in self.switch_helpers and th:
                        targets = self.switch_table(nxt, self.switch_helpers[t])
                        if targets is None:
                            self.problems['Thumb switch table not read'] += 1
                            break
                        f.switches[a] = targets
                        for x in targets:
                            f.labels.add(x)
                            work.append(x)
                        break
                    else:
                        calls.add((t, th != (k == 'blx_imm')))
                        f.labels.add(nxt)
                elif self.writes_pc(i):
                    table = self.jump_table(f, i)
                    if table is not None:
                        f.tables[a] = table
                        for t in table:
                            f.labels.add(t)
                            work.append(t)
                    elif self.prev_is_mov_lr_pc(f, a):
                        f.labels.add(nxt)                   # mov lr, pc; <jump>: a call
                        work.append(nxt)
                    end = i.cond == 14
                elif k == 'blx_reg':
                    f.labels.add(nxt)
                elif k in ('undef', 'svc'):
                    end = i.cond == 14
                if end:
                    break
                a = nxt
        return calls

    def prev_is_mov_lr_pc(self, f, a):
        if f.thumb:
            return False
        p = f.insns.get(a - 4) or self.insn(a - 4)
        i = f.insns.get(a) or self.insn(a)
        return (p is not None and p.kind == 'dp' and p.op == 'mov' and p.rd == 14 and
                p.f.get('rm') == 15 and p.f.get('sh', 0) == 0 and p.f.get('stype', 0) == 0 and
                'rs' not in p.f and not p.s and (p.cond == 14 or p.cond == i.cond))

    @staticmethod
    def writes_pc(i):
        k = i.kind
        if k == 'dp':
            return i.rd == 15 and i.op not in ('tst', 'teq', 'cmp', 'cmn')
        if k == 'ldr':
            return i.rd == 15
        if k == 'ldm':
            return bool(i.regs & 0x8000)
        if k == 'bx':
            return True
        return False

    def jump_table(self, f, i):
        """Targets of a switch jump: `ldr pc, [pc, rX, lsl #2]` (a table of addresses) or
        `add pc, pc, rX, lsl #2` (a table of branches), sized by the cmp before it."""
        if f.thumb:
            if i.kind != 'bx' and not (i.kind == 'ldm' and i.rn == 13):
                self.problems['Thumb computed jump'] += 1
            return None
        if i.kind == 'ldr' and i.rn == 15 and 'rm' in i.f and i.stype == 0 and i.sh == 2 and i.p and i.u:
            kind = 'ldr'
        elif i.kind == 'dp' and i.op == 'add' and i.rn == 15 and i.f.get('rm') is not None \
                and i.f.get('stype') == 0 and i.f.get('sh') == 2 and 'rs' not in i.f:
            kind = 'add'
        else:
            return None
        rx = i.rm
        n = None
        for back in range(1, 8):
            p = self.insn(i.addr - 4 * back)
            if p is None:
                break
            if p.kind == 'dp' and p.op == 'cmp' and p.rn == rx and 'imm' in p.f:
                n = p.imm + 1
                break
        if n is None or n > 4096:
            self.problems['jump table without a bound'] += 1
            return None
        base = i.addr + 8
        if kind == 'ldr':
            return [self.word(base + 4 * k) for k in range(n)]
        return [base + 4 * k for k in range(n)]

    # ------------------------------------------------------------------ C
    def reg(self, r, a):
        return f'{(a + self.pc_off) & 0xffffffff:#x}u' if r == 15 else f'c->r[{r}]'

    def op2(self, i, need_carry):
        """C expressions for operand 2 and (when asked) its shifter carry-out."""
        a = i.addr
        if 'imm' in i.f:
            v = f'{i.imm:#x}u'
            carry = f'{i.imm >> 31}' if i.imm_rot else 'c->cf'
            return v, carry
        rm = self.reg(i.rm, a)
        if 'rs' in i.f:
            amt = f'(c->r[{i.rs}] & 0xff)'
            fn = ['lsl', 'lsr', 'asr', 'ror'][i.stype]
            return f'sh_{fn}(c, {rm}, {amt}, {int(need_carry)})', 'c->sc'
        sh, st = i.sh, i.stype
        if st == 0:
            if sh == 0:
                return rm, 'c->cf'
            return f'({rm} << {sh})', f'(({rm} >> {32 - sh}) & 1)'
        if st == 1:
            if sh == 0:
                return '0u', f'({rm} >> 31)'
            return f'({rm} >> {sh})', f'(({rm} >> {sh - 1}) & 1)'
        if st == 2:
            if sh == 0:
                return f'(uint32_t)((int32_t){rm} >> 31)', f'({rm} >> 31)'
            return f'(uint32_t)((int32_t){rm} >> {sh})', f'(({rm} >> {sh - 1}) & 1)'
        if sh == 0:
            return f'((c->cf << 31) | ({rm} >> 1))', f'({rm} & 1)'
        return f'ROR({rm}, {sh})', f'(({rm} >> {sh - 1}) & 1)'

    def target_call(self, t):
        """C statement calling address t (a function, an import, or anything else)."""
        if t in self.stubs:
            own = self.own.get(self.stubs[t])
            if own is None:
                return f'IMP_{cname(self.stubs[t])}(c);'
            t = own & ~1
        if t in self.functions:
            return f'F_{t:x}(c);'
        return f'dispatch(c, {t:#x}u);'

    def emit_function(self, f, out):
        out.append(f'void F_{f.entry:x}(CPU *c) {{  /* {f.name} */')
        out.append(f'  TRACE_ENTER(c, {f.entry:#x}u);')
        self.pc_off = 4 if f.thumb else 8
        for a in sorted(f.insns):
            i = f.insns[a]
            if a in f.labels:
                out.append(f'L_{a:x}:;')
            body = self.emit(f, i)
            if i.cond == 14 or i.kind in ('nop',):
                out.extend('  ' + s for s in body)
            else:
                out.append(f'  if ({COND_C[i.cond]}) {{')
                out.extend('    ' + s for s in body)
                out.append('  }')
            nxt = a + i.f.get('ilen', 4)
            if nxt not in f.insns and not self.ends_flow(i) and a not in f.switches and a not in f.far_jumps:
                # flow runs past what we decoded (into another function, usually a shared tail)
                out.append(f'  {self.target_call(nxt)} return;')
        out.append('}')
        out.append('')

    def inside(self, entry, t):
        """Whether t lies inside the function at entry (after its entry, before the next symbol)."""
        if t <= entry or t in self.funcs and t in self.symbol_set:
            return False
        k = bisect.bisect_right(self.symbol_starts, entry)
        end = self.symbol_starts[k] if k < len(self.symbol_starts) else self.text_hi
        if t >= end:
            return False
        first = self.insn(t, True)          # a function (without a symbol) starts by saving lr
        return not (first is not None and first.kind == 'stm' and first.rn == 13 and first.regs >> 14 & 1)

    @functools.cached_property
    def symbol_set(self):
        return set(self.symbol_starts)

    def switch_table(self, ret, kind):
        """Targets of a ___switch helper called with return address ret (the table follows the call):
        one per case, then the default."""
        def byte(x):
            w = self.word(x & ~3)
            return None if w is None else (w >> 8 * (x & 3)) & 0xff
        def half(x):
            lo, hi = byte(x), byte(x + 1)
            return None if lo is None or hi is None else lo | hi << 8
        def sx(v, bits):
            return v - (1 << bits) if v & (1 << (bits - 1)) else v
        if kind in ('8', 'u8'):
            n = byte(ret)
            if n is None:
                return None
            offs = [byte(ret + 1 + k) for k in range(n + 1)]
            if None in offs:
                return None
            return [ret + 2 * (sx(o, 8) if kind == '8' else o) for o in offs]
        if kind == '16':
            n = half(ret)
            if n is None or n > 4096:
                return None
            offs = [half(ret + 2 + 2 * k) for k in range(n + 1)]
            if None in offs:
                return None
            return [ret + 2 * sx(o, 16) for o in offs]
        if kind == '32':
            n = self.word(ret) if ret % 4 == 0 else None
            if n is None or n > 4096:
                return None
            offs = [self.word(ret + 4 + 4 * k) for k in range(n + 1)]
            if None in offs:
                return None
            return [(ret + 1 + sx(o, 32)) & ~1 & 0xffffffff for o in offs]
        return None

    def ends_flow(self, i):
        if i.cond != 14:
            return False
        return i.kind in ('b', 'undef', 'svc') or self.writes_pc(i)

    def goto_or_call(self, f, t):
        if t in f.insns and (t not in self.functions or t == f.entry) or (t in f.labels and t in f.insns):
            return [f'goto L_{t:x};']
        return [self.target_call(t), 'return;']

    def pc_write(self, f, i, value):
        """What a write of `value` to pc does: return, jump in this function, call or tail call."""
        a = i.addr
        if value == 'c->r[14]' and not self.prev_is_mov_lr_pc(f, a):
            return ['return;']
        if self.prev_is_mov_lr_pc(f, a):
            return [f'{{ SP_SAVE(c); dispatch(c, {value}); SP_CHECK(c, {a:#x}u); }}', f'goto L_{a + 4:x};']
        return [f'dispatch(c, {value});', 'return;']

    @staticmethod
    def return_address(f, i):
        """What a call leaves in lr: the next instruction, with bit 0 set in Thumb code."""
        return i.addr + i.f.get('ilen', 4) + (1 if f.thumb else 0)

    def emit(self, f, i):
        k = i.kind
        a = i.addr
        R = lambda r: self.reg(r, a)
        if a in f.far_jumps:
            return [f'c->r[14] = {a + 5:#x}u;', f'goto L_{i.target:x};']
        if a in f.switches:
            t = f.switches[a]
            out = [f'switch (c->r[0] < {len(t) - 1}u ? c->r[0] : {len(t) - 1}u) {{']
            out += [f'  case {n}: goto L_{x:x};' for n, x in enumerate(t)]
            return out + ['}']
        if k == 'nop':
            return []
        if k == 'dp':
            return self.emit_dp(f, i)
        if k in ('b',):
            return self.goto_or_call(f, i.target)
        if k in ('bl', 'blx_imm'):
            return [f'c->r[14] = {self.return_address(f, i):#x}u;', f'{{ SP_SAVE(c); {self.target_call(i.target)} SP_CHECK(c, {a:#x}u); }}']
        if k == 'bx':
            if i.rm == 14:
                return ['return;']
            if f.thumb:
                # Thumb-1 functions that can't pop straight into pc (varargs ones) return with
                # `pop {rX}; bx rX`: the popped word is the return address
                # (an `add sp, #n` may come between, dropping the extra arguments)
                for back in range(2, 10, 2):
                    p = f.insns.get(a - back)
                    if p is None:
                        break
                    if p.kind == 'ldm' and p.rn == 13 and p.wb and p.regs >> i.rm & 1:
                        return ['return;']
                    if p.f.get('rd') == i.rm or a - back in f.labels:
                        break
            return self.pc_write(f, i, f'c->r[{i.rm}]')
        if k == 'blx_reg':
            return [f'{{ uint32_t t = c->r[{i.rm}]; c->r[14] = {self.return_address(f, i):#x}u; SP_SAVE(c); dispatch(c, t); SP_CHECK(c, {a:#x}u); }}']
        if k in ('ldr', 'str'):
            return self.emit_ldst(f, i)
        if k in ('ldrh', 'strh', 'ldrsb', 'ldrsh', 'ldrd', 'strd'):
            return self.emit_ldst_extra(f, i)
        if k in ('ldm', 'stm'):
            return self.emit_ldm(f, i)
        if k == 'mul':
            s = f'c->r[{i.rd}] = c->r[{i.rm}] * c->r[{i.rs}]' + (f' + c->r[{i.rn}];' if i.acc else ';')
            out = [s]
            if i.s:
                out.append(f'NZ(c, c->r[{i.rd}]);')
            return out
        if k == 'mull':
            t = 'int64_t' if i.signed else 'uint64_t'
            st = 'int32_t' if i.signed else 'uint32_t'
            out = [f'{{ uint64_t p = (uint64_t)(({t})({st})c->r[{i.rm}] * ({t})({st})c->r[{i.rs}]);']
            if i.acc:
                out.append(f'  p += ((uint64_t)c->r[{i.rdhi}] << 32) | c->r[{i.rdlo}];')
            out.append(f'  c->r[{i.rdlo}] = (uint32_t)p; c->r[{i.rdhi}] = (uint32_t)(p >> 32);')
            if i.s:
                out.append('  c->n = p >> 63; c->z = p == 0;')
            out.append('}')
            return out
        if k == 'smulxy':
            x = f'(int32_t)(int16_t)(c->r[{i.rm}] >> {16 if i.x else 0})'
            y = f'(int32_t)(int16_t)(c->r[{i.rs}] >> {16 if i.y else 0})'
            if i.op == 3:
                return [f'c->r[{i.rd}] = (uint32_t)({x} * {y});']
            if i.op == 0:
                return [f'c->r[{i.rd}] = (uint32_t)({x} * {y} + (int32_t)c->r[{i.rn}]);']
            self.problems['smulw/smlal xy'] += 1
            return [f'trap(c, {a:#x}u);']
        if k == 'swp':
            if i.byte:
                return [f'{{ uint32_t t = LD8(c->r[{i.rn}]); ST8(c->r[{i.rn}], c->r[{i.rm}]); c->r[{i.rd}] = t; }}']
            return [f'{{ uint32_t t = LD32(c->r[{i.rn}]); ST32(c->r[{i.rn}], c->r[{i.rm}]); c->r[{i.rd}] = t; }}']
        if k == 'ldrex':
            return [f'c->r[{i.rd}] = LD32(c->r[{i.rn}]);']
        if k == 'strex':
            return [f'ST32(c->r[{i.rn}], c->r[{i.rm}]); c->r[{i.rd}] = 0;']
        if k == 'clz':
            return [f'c->r[{i.rd}] = c->r[{i.rm}] ? __builtin_clz(c->r[{i.rm}]) : 32;']
        if k == 'ext':
            v = f'ROR(c->r[{i.rm}], {i.rot})' if i.rot else f'c->r[{i.rm}]'
            if i.size == 'b':
                e = f'(uint32_t)(int32_t)(int8_t){v}' if i.sign else f'({v} & 0xff)'
            elif i.size == 'h':
                e = f'(uint32_t)(int32_t)(int16_t){v}' if i.sign else f'({v} & 0xffff)'
            else:   # sxtb16 / uxtb16 (and the add forms): bytes 0 and 2, each widened into a halfword
                lo = f'(uint16_t)(int16_t)(int8_t)(v & 0xff)' if i.sign else '(v & 0xff)'
                hi = f'(uint16_t)(int16_t)(int8_t)((v >> 16) & 0xff)' if i.sign else '((v >> 16) & 0xff)'
                if i.rn != 15:
                    return [f'{{ uint32_t v = {v}, n = c->r[{i.rn}]; '
                            f'c->r[{i.rd}] = ((uint32_t)(uint16_t)(n + {lo})) | ((uint32_t)(uint16_t)((n >> 16) + {hi}) << 16); }}']
                return [f'{{ uint32_t v = {v}; c->r[{i.rd}] = (uint32_t){lo} | ((uint32_t){hi} << 16); }}']
            if i.rn != 15:
                e = f'c->r[{i.rn}] + {e}'
            return [f'c->r[{i.rd}] = {e};']
        if k == 'rev':
            return [f'c->r[{i.rd}] = __builtin_bswap32(c->r[{i.rm}]);']
        if k == 'rev16':
            return [f'{{ uint32_t v = c->r[{i.rm}]; c->r[{i.rd}] = ((v & 0xff00ff00u) >> 8) | ((v & 0x00ff00ffu) << 8); }}']
        if k == 'revsh':
            return [f'c->r[{i.rd}] = (uint32_t)(int32_t)(int16_t)__builtin_bswap16((uint16_t)c->r[{i.rm}]);']
        if k == 'sat':
            v = f'c->r[{i.rn}]'
            if i.sh:
                v = f'(uint32_t)((int32_t){v} >> {i.sh})' if i.asr else f'({v} << {i.sh})'
            if i.unsigned:
                return [f'c->r[{i.rd}] = usat(c, (int32_t){v}, {i.sat});']
            return [f'c->r[{i.rd}] = ssat(c, (int32_t){v}, {i.sat + 1});']
        if k == 'qadd':
            fn = ['qadd', 'qsub', 'qdadd', 'qdsub'][i.op]
            return [f'c->r[{i.rd}] = {fn}(c, c->r[{i.rm}], c->r[{i.rn}]);']
        if k == 'mrs':
            return [f'c->r[{i.rd}] = GET_CPSR(c);']
        if k == 'msr':
            if i.mask & 8:
                v = f'{i.imm:#x}u' if i.imm is not None else f'c->r[{i.rm}]'
                return [f'SET_FLAGS(c, {v});']
            return []
        if k in ('vldr', 'vstr', 'vldm', 'vstm'):
            return self.emit_vldst(i)
        if k == 'vfp3':
            return self.emit_vfp3(i)
        if k == 'vfp2':
            return self.emit_vfp2(i)
        if k == 'vmov_s':
            if i.to_core:
                return [f'c->r[{i.rt}] = c->f.sw[{i.sn}];']
            return [f'c->f.sw[{i.sn}] = c->r[{i.rt}];']
        if k == 'vmov_d32':
            idx = i.dn * 2 + i.half
            if i.to_core:
                return [f'c->r[{i.rt}] = c->f.sw[{idx}];']
            return [f'c->f.sw[{idx}] = c->r[{i.rt}];']
        if k == 'vmov2':
            lo = i.vm * 2 if i.double else i.vm
            if i.to_core:
                return [f'c->r[{i.rt}] = c->f.sw[{lo}]; c->r[{i.rt2}] = c->f.sw[{lo + 1}];']
            return [f'c->f.sw[{lo}] = c->r[{i.rt}]; c->f.sw[{lo + 1}] = c->r[{i.rt2}];']
        if k == 'vmrs':
            if i.rt == 15:
                return ['SET_FLAGS(c, c->fpscr);']
            if i.reg == 1:
                return [f'c->r[{i.rt}] = c->fpscr;']
            return [f'c->r[{i.rt}] = 0;']
        if k == 'vmsr':
            if i.reg == 1:
                return [f'c->fpscr = c->r[{i.rt}];']
            return []
        self.problems[f'{k} reached'] += 1
        return [f'trap(c, {a:#x}u);']

    def emit_dp(self, f, i):
        op = i.op
        a = i.addr
        logical = op in LOGICAL
        v, carry = self.op2(i, bool(i.s) and logical)
        rn = self.reg(i.rn, a)
        out = []
        if logical:
            expr = {'and': f'{rn} & {v}', 'eor': f'{rn} ^ {v}', 'tst': f'{rn} & {v}', 'teq': f'{rn} ^ {v}',
                    'orr': f'{rn} | {v}', 'mov': v, 'bic': f'{rn} & ~({v})', 'mvn': f'~({v})'}[op]
            if op in ('tst', 'teq'):
                out.append(f'{{ uint32_t res = {expr}; NZ(c, res); c->cf = {carry}; }}')
                return out
            if i.s:
                out.append(f'{{ uint32_t res = {expr}; uint32_t cy = {carry}; c->r[{i.rd}] = res; NZ(c, res); c->cf = cy; }}')
            else:
                out.append(f'c->r[{i.rd}] = {expr};')
        else:
            fn = {'sub': 'SUBS', 'rsb': 'RSBS', 'add': 'ADDS', 'adc': 'ADCS', 'sbc': 'SBCS', 'rsc': 'RSCS',
                  'cmp': 'SUBS', 'cmn': 'ADDS'}[op]
            if op in ('cmp', 'cmn'):
                out.append(f'{fn}(c, {rn}, {v});')
                return out
            if i.s:
                out.append(f'c->r[{i.rd}] = {fn}(c, {rn}, {v});')
            else:
                expr = {'sub': f'{rn} - {v}', 'rsb': f'{v} - {rn}', 'add': f'{rn} + {v}',
                        'adc': f'{rn} + {v} + c->cf', 'sbc': f'{rn} - {v} - !c->cf',
                        'rsc': f'{v} - {rn} - !c->cf'}[op]
                out.append(f'c->r[{i.rd}] = {expr};')
        if i.rd == 15:
            # a write to pc: the value was put in r15 above
            if f.tables.get(a) is not None:
                return out[:-1] + self.emit_switch(f, i)
            if op == 'mov' and i.f.get('rm') == 14 and i.f.get('sh', 0) == 0 and 'rs' not in i.f and 'imm' not in i.f:
                return ['return;']
            return out + self.pc_write(f, i, 'c->r[15]')
        return out

    def emit_switch(self, f, i):
        table = f.tables[i.addr]
        out = [f'switch (c->r[{i.rm}]) {{']
        for n, t in enumerate(table):
            out.append(f'  case {n}: goto L_{t:x};')
        out.append(f'  default: trap(c, {i.addr:#x}u); return;')
        out.append('}')
        return out

    def addr_expr(self, i, imm_off):
        """(address C expr, writeback C statement or '') for a load/store."""
        a = i.addr
        base = f'{((a + self.pc_off) & ~3) if i.rn == 15 else 0:#x}u' if i.rn == 15 else f'c->r[{i.rn}]'
        if imm_off is not None:
            off = f'{imm_off:#x}u'
        else:
            v, _ = self.op2(i, False)
            off = v
        sign = '+' if i.u else '-'
        if i.p:
            ea = f'({base} {sign} {off})'
            wb = f'c->r[{i.rn}] = ea;' if i.wb else ''
            return ea, wb
        return base, f'c->r[{i.rn}] = {base} {sign} {off};'

    def emit_ldst(self, f, i):
        imm = i.f.get('imm')
        ea, wb = self.addr_expr(i, imm)
        a = i.addr
        if i.kind == 'ldr':
            if i.rn == 15 and i.p and imm is not None and not i.wb and i.rd != 15:
                # literal pool: the value is constant
                val = self.word(eval_const(ea)) if not i.byte else None
                if val is not None:
                    return [f'c->r[{i.rd}] = {val:#x}u;']
            load = f'LD8(ea)' if i.byte else f'LD32(ea)'
            out = [f'{{ uint32_t ea = {ea}; uint32_t v = {load};']
            if wb:
                out.append(f'  {wb}')
            if i.rd == 15:
                if f.tables.get(a) is not None:
                    out.append('}')
                    return self.emit_switch(f, i)
                out.append('  c->r[15] = v; }')
                pop = i.rn == 13 and not i.p and i.u and imm == 4
                if pop and not self.prev_is_mov_lr_pc(f, a):
                    return out + ['return;']
                return out + self.pc_write(f, i, 'c->r[15]')
            out.append(f'  c->r[{i.rd}] = v; }}')
            return out
        val = self.reg(i.rd, a) if i.rd != 15 else f'{a + 12:#x}u'
        store = 'ST8' if i.byte else 'ST32'
        out = [f'{{ uint32_t ea = {ea}; {store}(ea, {val});']
        if wb:
            out.append(f'  {wb}')
        out.append('}')
        return out

    def emit_ldst_extra(self, f, i):
        imm = i.f.get('imm')
        a = i.addr
        base = f'{(a + self.pc_off):#x}u' if i.rn == 15 else f'c->r[{i.rn}]'
        off = f'{imm:#x}u' if imm is not None else f'c->r[{i.rm}]'
        sign = '+' if i.u else '-'
        if i.p:
            ea = f'({base} {sign} {off})'
            wb = f'c->r[{i.rn}] = ea;' if i.wb else ''
        else:
            ea = base
            wb = f'c->r[{i.rn}] = {base} {sign} {off};'
        k = i.kind
        out = [f'{{ uint32_t ea = {ea};']
        if k == 'ldrh':
            out.append(f'  uint32_t v = LD16(ea);')
        elif k == 'ldrsb':
            out.append(f'  uint32_t v = (uint32_t)(int32_t)(int8_t)LD8(ea);')
        elif k == 'ldrsh':
            out.append(f'  uint32_t v = (uint32_t)(int32_t)(int16_t)LD16(ea);')
        elif k == 'ldrd':
            out.append(f'  uint32_t v = LD32(ea), v2 = LD32(ea + 4);')
        elif k == 'strh':
            out.append(f'  ST16(ea, {self.reg(i.rd, a)});')
        elif k == 'strd':
            out.append(f'  ST32(ea, c->r[{i.rd}]); ST32(ea + 4, c->r[{i.rd + 1}]);')
        if wb:
            out.append(f'  {wb}')
        if k in ('ldrh', 'ldrsb', 'ldrsh'):
            out.append(f'  c->r[{i.rd}] = v;')
        elif k == 'ldrd':
            out.append(f'  c->r[{i.rd}] = v; c->r[{i.rd + 1}] = v2;')
        out.append('}')
        return out

    def emit_ldm(self, f, i):
        regs = [r for r in range(16) if i.regs >> r & 1]
        n = len(regs)
        a = i.addr
        rn = i.rn
        if i.u:
            start = f'base + {4 if i.p else 0}u'
            new = f'base + {4 * n}u'
        else:
            start = f'base - {4 * n - (0 if i.p else 4)}u'
            new = f'base - {4 * n}u'
        out = [f'{{ uint32_t base = c->r[{rn}]; uint32_t p = {start};']
        if i.kind == 'stm':
            for r in regs:
                v = f'{a + 12:#x}u' if r == 15 else f'c->r[{r}]'
                out.append(f'  ST32(p, {v}); p += 4;')
            if i.wb:
                out.append(f'  c->r[{rn}] = {new};')
            out.append('}')
            return out
        loads = [r for r in regs if r != 15]
        for r in regs:
            if r == rn and i.wb:
                out.append('  (void)LD32(p); p += 4;')
            elif r == 15:
                out.append('  uint32_t pc = LD32(p); p += 4;')
            else:
                out.append(f'  c->r[{r}] = LD32(p); p += 4;')
        if i.wb and rn not in loads:
            out.append(f'  c->r[{rn}] = {new};')
        if 15 in regs:
            out.append('  c->r[15] = pc; }')
            if rn == 13 and i.wb and i.u and not i.p and not self.prev_is_mov_lr_pc(f, a):
                return out + ['return;']
            return out + self.pc_write(f, i, 'c->r[15]')
        out.append('}')
        return out

    def emit_vldst(self, i):
        a = i.addr
        k = i.kind
        if k in ('vldr', 'vstr'):
            base = f'{((a + self.pc_off) & ~3):#x}u' if i.rn == 15 else f'c->r[{i.rn}]'
            ea = f'({base} {"+" if i.u else "-"} {i.imm:#x}u)'
            if i.double:
                if k == 'vldr':
                    return [f'{{ uint32_t ea = {ea}; c->f.sw[{2 * i.vd}] = LD32(ea); c->f.sw[{2 * i.vd + 1}] = LD32(ea + 4); }}']
                return [f'{{ uint32_t ea = {ea}; ST32(ea, c->f.sw[{2 * i.vd}]); ST32(ea + 4, c->f.sw[{2 * i.vd + 1}]); }}']
            if k == 'vldr':
                return [f'c->f.sw[{i.vd}] = LD32({ea});']
            return [f'ST32({ea}, c->f.sw[{i.vd}]);']
        words = i.words
        first = i.vd * 2 if i.double else i.vd
        nwords = i.count * 2 if i.double else i.count
        out = [f'{{ uint32_t base = c->r[{i.rn}];']
        if i.u:
            out.append('  uint32_t p = base;')
            new = f'base + {4 * words}u'
        else:
            out.append(f'  uint32_t p = base - {4 * words}u;')
            new = f'base - {4 * words}u'
        for w in range(nwords):
            if k == 'vldm':
                out.append(f'  c->f.sw[{first + w}] = LD32(p); p += 4;')
            else:
                out.append(f'  ST32(p, c->f.sw[{first + w}]); p += 4;')
        if i.wb:
            out.append(f'  c->r[{i.rn}] = {new};')
        out.append('}')
        return out

    def emit_vfp3(self, i):
        t = 'd' if i.double else 's'
        D, N, Mm = f'c->f.{t}[{i.d}]', f'c->f.{t}[{i.n}]', f'c->f.{t}[{i.m}]'
        op = i.op
        e = {'vmla': f'{D} + {N} * {Mm}', 'vmls': f'{D} - {N} * {Mm}', 'vnmls': f'-{D} + {N} * {Mm}',
             'vnmla': f'-{D} - {N} * {Mm}', 'vmul': f'{N} * {Mm}', 'vnmul': f'-({N} * {Mm})',
             'vadd': f'{N} + {Mm}', 'vsub': f'{N} - {Mm}', 'vdiv': f'{N} / {Mm}'}[op]
        return [f'{D} = {e};']

    def emit_vfp2(self, i):
        op = i.op
        t = 'd' if i.double else 's'
        if op == 'vcvt_prec':
            if i.double:            # double -> single
                return [f'c->f.s[{i.d}] = (float)c->f.d[{i.m}];']
            return [f'c->f.d[{i.d}] = (double)c->f.s[{i.m}];']
        if op == 'vcvt_from_u':
            return [f'c->f.{t}[{i.d}] = c->f.sw[{i.m}];']
        if op == 'vcvt_from_s':
            return [f'c->f.{t}[{i.d}] = (int32_t)c->f.sw[{i.m}];']
        if op.startswith('vcvt_to'):
            src = f'c->f.{t}[{i.m}]'
            fn = {'vcvt_to_u': 'f2u_round', 'vcvt_to_uz': 'f2u_trunc', 'vcvt_to_s': 'f2s_round',
                  'vcvt_to_sz': 'f2s_trunc'}[op]
            return [f'c->f.sw[{i.d}] = {fn}((double){src});']
        D, Mm = f'c->f.{t}[{i.d}]', f'c->f.{t}[{i.m}]'
        if op == 'vmov':
            return [f'{D} = {Mm};'] if not i.double else [f'c->f.dw[{i.d}] = c->f.dw[{i.m}];']
        if op == 'vabs':
            return [f'{D} = {"fabs" if i.double else "fabsf"}({Mm});']
        if op == 'vneg':
            return [f'{D} = -{Mm};']
        if op == 'vsqrt':
            return [f'{D} = {"sqrt" if i.double else "sqrtf"}({Mm});']
        if op in ('vcmp', 'vcmpe'):
            return [f'FCMP(c, (double){D}, (double){Mm});']
        if op in ('vcmpz', 'vcmpez'):
            return [f'FCMP(c, (double){D}, 0.0);']
        self.problems[op] += 1
        return [f'trap(c, {i.addr:#x}u);']

    # ------------------------------------------------------------------ output
    def import_names(self):
        """Every symbol the image imports: stubs, pointer slots and external relocations."""
        d = self.m.dysymtab
        extrel = {self.m.symbols[struct.unpack_from('<I', self.m.data, d[14] + 8 * k + 4)[0] & 0xffffff][0]
                  for k in range(d[15])}
        return sorted((set(self.stubs.values()) | {n for (k, n) in self.imports.values()} | extrel) - set(self.own))

    def extrels(self):
        d = self.m.dysymtab
        for k in range(d[15]):
            a, info = struct.unpack_from('<II', self.m.data, d[14] + 8 * k)
            yield a, self.m.symbols[info & 0xffffff][0]

    def write(self, outdir):
        """Writes the game as C. The runtime is a separate library: imports are reached through ppn_imp[],
        which the runtime fills when it loads the game, and the tables are handed over in ppn_game."""
        os.makedirs(outdir, exist_ok=True)
        funcs = [self.functions[e] for e in sorted(self.functions)]
        names = self.import_names()
        self.imp_index = {n: k for k, n in enumerate(names)}
        with open(os.path.join(outdir, 'game.h'), 'w') as h:
            h.write('#pragma once\n#include "cpu.h"\nextern GuestFn ppn_imp[];\n')
            for n, k in self.imp_index.items():
                h.write(f'#define IMP_{cname(n)} (ppn_imp[{k}])\n')
            for f in funcs:
                h.write(f'void F_{f.entry:x}(CPU *c);\n')
        files = 0
        for k in range(0, len(funcs), FUNCS_PER_FILE):
            out = ['#include "game.h"', '']
            for f in funcs[k:k + FUNCS_PER_FILE]:
                self.load(f)
                self.emit_function(f, out)
                self.unload(f)
            with open(os.path.join(outdir, f'game_{files:03d}.c'), 'w') as fh:
                fh.write('\n'.join(out))
            files += 1
        with open(os.path.join(outdir, 'tables.c'), 'w') as t:
            t.write('#include "game.h"\nvoid missing_import(CPU *c, const char *name);\n\n')
            t.write('static const FuncEntry functions[] = {\n')
            for f in funcs:
                t.write(f'  {{{f.entry:#x}u, F_{f.entry:x}}},\n')
            t.write('};\nstatic const char *const function_names[] = {\n')
            for f in funcs:
                t.write(f'  "{f.name}",\n')
            t.write('};\nstatic const char *const imp_names[] = {\n')
            for n in names:
                t.write(f'  "{n}",\n')
            t.write('};\n')
            # until the runtime binds them, every import says which one it is
            for n, k in self.imp_index.items():
                t.write(f'static void miss_{k}(CPU *c) {{ missing_import(c, "{n}"); }}\n')
            t.write('GuestFn ppn_imp[] = {' + ', '.join(f'miss_{k}' for k in range(len(names))) + '};\n')
            t.write('static const ImportSlot imports[] = {\n')
            for addr in sorted(self.imports):
                kind, name = self.imports[addr]
                if name in self.own:
                    continue
                t.write(f'  {{{addr:#x}u, {int(kind == "stub")}, "{name}"}},\n')
            t.write('};\n')
            self.write_image(t)
            main = next(v for n, v, *_ in self.m.symbols if n == '_main')
            t.write(f"""
const GameTables ppn_game = {{
  PPN_ABI,
  functions, sizeof functions / sizeof *functions, function_names,
  imports, sizeof imports / sizeof *imports,
  segments, sizeof segments / sizeof *segments,
  extrels, sizeof extrels / sizeof *extrels,
  sections, sizeof sections / sizeof *sections,
  {main:#x}u,
  ppn_imp, imp_names, sizeof imp_names / sizeof *imp_names,
  own, sizeof own / sizeof *own - 1,
  {self.m.slice_offset:#x}u,
}};
""")
        return files

    def write_image(self, t):
        m = self.m
        t.write('static const ImageSegment segments[] = {\n')
        for name, va, vs, fo, fs in m.segments:
            if name in ('__PAGEZERO', '__LINKEDIT'):
                continue
            t.write(f'  {{"{name}", {va:#x}u, {vs:#x}u, {fo:#x}u, {fs:#x}u}},\n')
        t.write('};\n')
        # external relocations: a word in data that holds the address of an imported symbol
        t.write('static const ImportRef extrels[] = {\n')
        for a, name in self.extrels():
            if name not in self.own:
                t.write(f'  {{{a:#x}u, "{name}"}},\n')
        # imports the game defines itself: pointer slots get the address, relocations have it added
        t.write('};\nstatic const OwnBinding own[] = {\n')
        for addr in sorted(self.imports):
            kind, name = self.imports[addr]
            if kind != 'stub' and name in self.own:
                t.write(f'  {{{addr:#x}u, {self.own[name]:#x}u, 0}},\n')
        for a, name in self.extrels():
            if name in self.own:
                t.write(f'  {{{a:#x}u, {self.own[name]:#x}u, 1}},\n')
        t.write('  {0, 0, 0}\n};\nstatic const ImageSection sections[] = {\n')
        for sec in m.all_sections:
            t.write(f'  {{"{sec.seg}", "{sec.name}", {sec.addr:#x}u, {sec.size:#x}u}},\n')
        t.write('};\n')


def eval_const(expr):
    # "(0x1234u + 0x10u)" -> 0x1244
    e = expr.replace('u', '').strip('()')
    for sep in (' + ', ' - '):
        if sep in e:
            x, y = e.split(sep)
            return int(x, 16) + int(y, 16) if sep == ' + ' else int(x, 16) - int(y, 16)
    return int(e, 16)


def main():
    r = Recompiler(sys.argv[1])
    r.discover()
    n = r.write(sys.argv[2])
    total = sum(len(f.addrs) for f in r.functions.values())
    print(f'{len(r.functions)} functions, {total} instructions, {n} C files')
    for k, v in r.problems.most_common():
        print(f'  {k}: {v}')


if __name__ == '__main__':
    main()
