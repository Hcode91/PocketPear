"""Checks the C the recompiler emits against Unicorn, instruction by instruction.

Takes every distinct instruction word in the game's code that is not control flow, runs it from many
random states in Unicorn, and through its emitted C, and compares registers, flags, VFP registers and
memory. Usage: fuzz.py <executable> [max distinct words] [states per word]
"""
import ctypes
import os
import random
import struct
import subprocess
import sys

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_MEM_UNMAPPED
from unicorn.arm_const import *

sys.path.insert(0, os.path.dirname(__file__))
from recomp import Recompiler, Function  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
RUNTIME = os.path.join(HERE, '..', 'runtime')
DATA = 0x00800000        # 64 KB the instructions may read and write
DATA_SIZE = 0x10000
WORK = '/tmp/ppn_fuzz'

HARNESS = r'''
#include "cpu.h"
#include <sys/mman.h>
uint8_t *M;
void dispatch(CPU *c, uint32_t t) { (void)c; (void)t; }
void trap(CPU *c, uint32_t at) { (void)c; (void)at; c->r[15] = 0xdead; }
int setup(void) {
    M = mmap(0, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return M != MAP_FAILED;
}
uint8_t *mem(void) { return M; }
typedef void (*T)(CPU *);
extern T tests[];
void run(int k, CPU *c) { tests[k](c); }
'''


def interesting(i, r):
    k = i.kind
    if k in ('b', 'bl', 'blx_imm', 'blx_reg', 'bx', 'svc', 'undef', 'nop', 'swp', 'ldrex', 'strex', 'msr', 'mrs'):
        return False
    if r.writes_pc(i):
        return False
    if k in ('ldm', 'stm') and (i.regs & 0x8000):
        return False
    # loads and stores through pc read the literal pool: fine, the code is mapped in both
    return True


def main():
    exe = sys.argv[1]
    limit = int(sys.argv[2]) if len(sys.argv) > 2 else 5000
    states = int(sys.argv[3]) if len(sys.argv) > 3 else 8
    r = Recompiler(exe)
    r.discover()
    words = {}
    for f in r.functions.values():
        for a, i in r.load(f).items():
            if interesting(i, r) and i.word not in words:
                words[i.word] = i
    rnd = random.Random(1)
    picked = list(words.values())
    rnd.shuffle(picked)
    picked = picked[:limit]
    os.makedirs(WORK, exist_ok=True)
    # emit each as its own function
    out = ['#include "cpu.h"', 'void dispatch(CPU *c, uint32_t t);', 'void trap(CPU *c, uint32_t at);']
    COND = __import__('recomp').COND_C
    for k, i in enumerate(picked):
        f = Function(i.addr, 't')
        f.insns[i.addr] = i
        body = r.emit(f, i)
        out.append(f'void T{k}(CPU *c) {{')
        if i.cond == 14:
            out.extend('  ' + s for s in body)
        else:
            out.append(f'  if ({COND[i.cond]}) {{')
            out.extend('    ' + s for s in body)
            out.append('  }')
        out.append('}')
    out.append('typedef void (*T)(CPU *);')
    out.append('T tests[] = {' + ', '.join(f'T{k}' for k in range(len(picked))) + '};')
    open(f'{WORK}/tests.c', 'w').write('\n'.join(out))
    open(f'{WORK}/harness.c', 'w').write(HARNESS)
    subprocess.check_call(['clang', '-O1', '-w', '-shared', '-fPIC', f'-I{HERE}', f'{WORK}/tests.c',
                           f'{WORK}/harness.c', '-o', f'{WORK}/t.so', '-lm'])
    lib = ctypes.CDLL(f'{WORK}/t.so')
    assert lib.setup()
    lib.mem.restype = ctypes.c_void_p
    mbase = lib.mem()

    class CPU(ctypes.Structure):
        _fields_ = [('r', ctypes.c_uint32 * 16), ('n', ctypes.c_uint32), ('z', ctypes.c_uint32),
                    ('cf', ctypes.c_uint32), ('v', ctypes.c_uint32), ('sc', ctypes.c_uint32),
                    ('fpscr', ctypes.c_uint32), ('f', ctypes.c_uint32 * 32)]

    # the whole image is in memory for both (literal pools, pc-relative data)
    text = r.m
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    # VFP on
    uc.reg_write(UC_ARM_REG_C1_C0_2, uc.reg_read(UC_ARM_REG_C1_C0_2) | (0xf << 20))
    uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
    for name, va, vs, fo, fs in text.segments:
        if name in ('__PAGEZERO', '__LINKEDIT'):
            continue
        lo, hi = va & ~0xfff, (va + vs + 0xfff) & ~0xfff
        uc.mem_map(lo, hi - lo)
        uc.mem_write(va, text.data[fo:fo + fs])
        ctypes.memmove(mbase + va, text.data[fo:fo + fs], fs)
    uc.mem_map(DATA, DATA_SIZE)
    faults = []
    uc.hook_add(UC_HOOK_MEM_UNMAPPED, lambda *a: faults.append(1) or False)

    bad = {}
    tested = 0
    for k, i in enumerate(picked):
        for s in range(states):
            regs = []
            for n in range(15):
                choice = rnd.random()
                if choice < 0.5:
                    regs.append(DATA + 0x4000 + rnd.randrange(0, 0x2000) * 4)   # addresses
                elif choice < 0.7:
                    regs.append(rnd.choice([0, 1, 2, 31, 32, 33, 0x7fffffff, 0x80000000, 0xffffffff, 0xfffffffe]))
                elif choice < 0.85:
                    regs.append(rnd.randrange(0, 64))
                else:
                    regs.append(rnd.getrandbits(32))
            flags = rnd.getrandbits(4)
            fregs = [rnd.getrandbits(32) if rnd.random() < 0.3 else struct.unpack('<I', struct.pack('<f', rnd.uniform(-1000, 1000)))[0] for _ in range(32)]
            if rnd.random() < 0.5:
                # doubles that are numbers
                for d in range(16):
                    if rnd.random() < 0.7:
                        lo, hi = struct.unpack('<II', struct.pack('<d', rnd.uniform(-1e5, 1e5)))
                        fregs[2 * d], fregs[2 * d + 1] = lo, hi
            data = bytes(rnd.getrandbits(8) for _ in range(256)) * (DATA_SIZE // 256)
            # unicorn
            uc.mem_write(DATA, data)
            for n in range(13):
                uc.reg_write(UC_ARM_REG_R0 + n, regs[n])
            uc.reg_write(UC_ARM_REG_SP, regs[13]); uc.reg_write(UC_ARM_REG_LR, regs[14])
            uc.reg_write(UC_ARM_REG_CPSR, (flags << 28) | 0x10)
            uc.reg_write(UC_ARM_REG_FPSCR, 0)
            for d in range(16):
                uc.reg_write(UC_ARM_REG_D0 + d, fregs[2 * d] | fregs[2 * d + 1] << 32)
            faults.clear()
            try:
                uc.emu_start(i.addr, i.addr + 4, count=1)
            except Exception:
                faults.append(1)
            if faults:
                continue
            u_regs = [uc.reg_read(UC_ARM_REG_R0 + n) for n in range(13)] + [uc.reg_read(UC_ARM_REG_SP), uc.reg_read(UC_ARM_REG_LR)]
            cpsr = uc.reg_read(UC_ARM_REG_CPSR)
            u_f = []
            for d in range(16):
                v = uc.reg_read(UC_ARM_REG_D0 + d)
                u_f += [v & 0xffffffff, v >> 32]
            u_fpscr = uc.reg_read(UC_ARM_REG_FPSCR) >> 28
            u_mem = bytes(uc.mem_read(DATA, DATA_SIZE))
            # C
            ctypes.memmove(mbase + DATA, data, DATA_SIZE)
            c = CPU()
            for n in range(15):
                c.r[n] = regs[n]
            c.n, c.z, c.cf, c.v = flags >> 3 & 1, flags >> 2 & 1, flags >> 1 & 1, flags & 1
            for n in range(32):
                c.f[n] = fregs[n]
            lib.run(k, ctypes.byref(c))
            c_mem = ctypes.string_at(mbase + DATA, DATA_SIZE)
            diffs = []
            for n in range(15):
                if c.r[n] != u_regs[n]:
                    diffs.append(f'r{n} {c.r[n]:#x} vs {u_regs[n]:#x}')
            cf = (c.n << 3) | (c.z << 2) | (c.cf << 1) | c.v
            if cf != cpsr >> 28:
                diffs.append(f'nzcv {cf:04b} vs {cpsr >> 28:04b}')
            for n in range(32):
                if c.f[n] != u_f[n]:
                    a, b = c.f[n], u_f[n]
                    # NaN payloads may differ
                    fa, fb = struct.unpack('<f', struct.pack('<I', a))[0], struct.unpack('<f', struct.pack('<I', b))[0]
                    if fa != fa and fb != fb:
                        continue
                    diffs.append(f's{n} {a:#x} vs {b:#x}')
            if (c.fpscr >> 28) != u_fpscr and i.kind == 'vfp2' and i.op.startswith('vcmp'):
                diffs.append(f'fpscr {c.fpscr >> 28:04b} vs {u_fpscr:04b}')
            if c_mem != u_mem:
                diffs.append('memory')
            if c.r[15] == 0xdead:
                diffs = ['trapped']
            tested += 1
            if diffs:
                bad.setdefault(i.word, (i, diffs, regs, flags))
                break
    print(f'{len(picked)} instructions, {tested} runs, {len(bad)} differ')
    for w, (i, diffs, regs, flags) in list(bad.items())[:60]:
        print(f'  {i.addr:#x} {w:08x} {i.kind} {i.f}: {"; ".join(diffs[:4])}')


if __name__ == '__main__':
    main()
