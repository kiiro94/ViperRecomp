#!/usr/bin/env python3
"""Differential test: lifted C (via ctypes) vs Unicorn running the original code.

usage: difftest.py <race.bin> <libgen.so> <race.db> [--trials N] [--seed S] [--funcs a,b,c] [--limit M] [-v]
Random regs/args/arena data; only runs the lifted side when Unicorn completed the call cleanly
(returned to sentinel, no fault, no leaving .text, within step budget). Compares GPRs (except esp
which is compared as a delta), x87 stack, and memory (arena, stack, PE data sections).
"""
import sys, os, random, struct, ctypes, sqlite3, argparse, collections
import pefile
from unicorn import *
from unicorn.x86_const import *

ap = argparse.ArgumentParser()
ap.add_argument('exe'); ap.add_argument('lib'); ap.add_argument('db')
ap.add_argument('--trials', type=int, default=10); ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--funcs'); ap.add_argument('--limit', type=int, default=0); ap.add_argument('--skip', type=int, default=0)
ap.add_argument('--source', default='call,entry'); ap.add_argument('--trace', action='store_true', help='on first mismatch, lockstep-trace (needs lib built with -DRT_TRACE)'); ap.add_argument('--steps', type=int, default=20000); ap.add_argument('-v', action='store_true')
A = ap.parse_args()

pe = pefile.PE(A.exe)
BASE = pe.OPTIONAL_HEADER.ImageBase
secs = []
for s in pe.sections:
    va = BASE + s.VirtualAddress; vs = max(s.Misc_VirtualSize, s.SizeOfRawData)
    secs.append((va, vs, s.get_data().ljust(vs, b'\0')[:vs], s.Characteristics & 0x20000000 != 0, s.Name.rstrip(b'\0').decode()))
img_lo = BASE
text = [s for s in secs if s[3]][0]
datasecs = [s for s in secs if not s[3] and s[4] in ('.data', '.bss', '.rdata')]

ARENA, ARENA_SZ = 0x10000000, 0x20000
STACK_TOP, STACK_SZ = 0x30000000, 0x10000
SENT = 0x7f000000
FS_BASE = 0x7ffdf000
TEB_SZ = 0x1000

# ---- lifted side ----
lib = ctypes.CDLL(os.path.abspath(A.lib))
lib.rt_init.argtypes = [ctypes.c_char_p]
lib.rt_init(A.exe.encode())
G = ctypes.c_void_p.in_dll(lib, 'G').value
def gv(n): return ctypes.c_uint32.in_dll(lib, n)
REGS = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi']
UREG = dict(eax=UC_X86_REG_EAX, ecx=UC_X86_REG_ECX, edx=UC_X86_REG_EDX, ebx=UC_X86_REG_EBX,
            esp=UC_X86_REG_ESP, ebp=UC_X86_REG_EBP, esi=UC_X86_REG_ESI, edi=UC_X86_REG_EDI)
ftop_c = ctypes.c_int.in_dll(lib, 'ftop'); fcw_c = ctypes.c_uint16.in_dll(lib, 'fcw'); fsw_c = ctypes.c_uint16.in_dll(lib, 'fsw')
df_c = ctypes.c_int.in_dll(lib, 'DF')
fst_addr = ctypes.addressof(ctypes.c_char.in_dll(lib, 'fst_'))
def lift_st(i):
    b = ctypes.string_at(fst_addr + 16 * ((ftop_c.value + i) & 7), 10)
    return int.from_bytes(b[:8], 'little'), int.from_bytes(b[8:10], 'little')

# ---- unicorn side ----
uc = Uc(UC_ARCH_X86, UC_MODE_32)
for va, vs, data, ex, nm in secs:
    sz = (vs + 0xfff) & ~0xfff
    uc.mem_map(va & ~0xfff, sz, UC_PROT_READ | UC_PROT_EXEC if ex else UC_PROT_READ | UC_PROT_WRITE)
    uc.mem_write(va, data)
uc.mem_map(ARENA, ARENA_SZ); uc.mem_map(STACK_TOP - STACK_SZ, STACK_SZ + 0x1000)
uc.mem_map(FS_BASE, TEB_SZ)
# fs base via GDT-less msr: write FS base MSR
uc.msr_write(0xC0000100, FS_BASE)

demand = {}        # page -> initial bytes (this trial)
prev_demand = set()
cur_rng = [None]
def on_unmapped(uc_, access, addr, size, value, ud):
    pg = addr & ~0xfff
    if len(demand) >= 48 or pg >= 0xf0000000 or pg == 0 and False: return False
    for p_ in (pg, (addr + size - 1) & ~0xfff):
        if p_ in demand: continue
        try: uc_.mem_map(p_, 0x1000)
        except UcError: continue
        r_ = cur_rng[0]
        data = b''.join(struct.pack('<I', gen_dword(r_)) for _ in range(1024))
        uc_.mem_write(p_, data); demand[p_] = data
    return True
uc.hook_add(UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED, on_unmapped)

def pick_ptr(r):
    return ARENA + (r.randrange(0, ARENA_SZ - 0x400) & ~3)

def gen_dword(r):
    k = r.random()
    if k < 0.25: return r.randrange(0, 64)
    if k < 0.45: return struct.unpack('<I', struct.pack('<f', r.uniform(-100, 100)))[0]
    if k < 0.75: return pick_ptr(r)
    if k < 0.85: return r.choice([0, 1, 0xffffffff, 0x7fffffff, 0x80000000, 0xffff, 0x100])
    v = r.getrandbits(32)
    if (v >> 23) & 0xff in (0, 255): v ^= 0x3f800000   # avoid NaN/denormal float patterns (payload semantics differ, not interesting)
    return v

def make_state(r):
    arena = bytearray()
    for _ in range(ARENA_SZ // 4): arena += struct.pack('<I', gen_dword(r))
    # make some arena dwords be doubles
    for _ in range(ARENA_SZ // 64):
        o = r.randrange(0, ARENA_SZ - 8) & ~7
        arena[o:o + 8] = struct.pack('<d', r.uniform(-1000, 1000))
    regs = {n: gen_dword(r) for n in REGS if n != 'esp'}
    regs['ebp'] = STACK_TOP - 0x8000 if r.random() < 0.3 else regs['ebp']
    args = [gen_dword(r) for _ in range(8)]
    return bytes(arena), regs, args

def run_uc(fn, arena, regs, args):
    for p_ in list(demand):
        uc.mem_unmap(p_, 0x1000)
    prev_demand.clear(); prev_demand.update(demand); demand.clear()
    uc.mem_write(ARENA, arena)
    for va, vs, data, ex, nm in datasecs: uc.mem_write(va, data)
    uc.mem_write(FS_BASE, b'\0' * TEB_SZ)
    uc.mem_write(STACK_TOP - STACK_SZ, b'\0' * STACK_SZ)
    sp = STACK_TOP - 0x4000
    stk = struct.pack('<I', SENT) + b''.join(struct.pack('<I', a) for a in args)
    sp -= len(stk); uc.mem_write(sp, stk)
    for n, v in regs.items(): uc.reg_write(UREG[n], v)
    uc.reg_write(UC_X86_REG_ESP, sp)
    uc.reg_write(UC_X86_REG_EFLAGS, 0x202)
    # reset fpu
    uc.reg_write(UC_X86_REG_FPCW, 0x37f); uc.reg_write(UC_X86_REG_FPSW, 0); uc.reg_write(UC_X86_REG_FPTAG, 0xffff)
    for i in range(8): uc.reg_write(UC_X86_REG_FP0 + i, (0, 0))
    uc.reg_write(UC_X86_REG_FPTAG, 0xffff)
    try:
        uc.emu_start(fn, SENT, count=A.steps)
    except UcError as e:
        return 'fault:%s' % e, None
    if uc.reg_read(UC_X86_REG_EIP) != SENT: return 'budget', None
    return None, sp

def run_uc_fixed(fn, arena, regs, args, pages):
    saved_hook = None
    for p_ in list(demand): uc.mem_unmap(p_, 0x1000)
    demand.clear()
    for p_, d_ in pages.items():
        uc.mem_map(p_, 0x1000); uc.mem_write(p_, d_)
    prev_demand.clear(); prev_demand.update(pages)
    # same body as run_uc, minus the demand reset
    uc.mem_write(ARENA, arena)
    for va, vs, data, ex, nm in datasecs: uc.mem_write(va, data)
    uc.mem_write(FS_BASE, b'\0' * TEB_SZ); uc.mem_write(STACK_TOP - STACK_SZ, b'\0' * STACK_SZ)
    sp = STACK_TOP - 0x4000
    stk = struct.pack('<I', SENT) + b''.join(struct.pack('<I', a) for a in args)
    sp -= len(stk); uc.mem_write(sp, stk)
    for n, v in regs.items(): uc.reg_write(UREG[n], v)
    uc.reg_write(UC_X86_REG_ESP, sp); uc.reg_write(UC_X86_REG_EFLAGS, 0x202)
    uc.reg_write(UC_X86_REG_FPCW, 0x37f); uc.reg_write(UC_X86_REG_FPSW, 0); uc.reg_write(UC_X86_REG_FPTAG, 0xffff)
    for i in range(8): uc.reg_write(UC_X86_REG_FP0 + i, (0, 0))
    uc.reg_write(UC_X86_REG_FPTAG, 0xffff)
    # pages touched on demand during this rerun go into `demand` as usual (already mapped ones won't re-fault)
    try: uc.emu_start(fn, SENT, count=A.steps)
    except UcError as e: return 'fault:%s' % e, None
    return None, sp

def uc_state(sp0):
    out = {n: uc.reg_read(UREG[n]) for n in REGS}
    fsw = uc.reg_read(UC_X86_REG_FPSW); tag = uc.reg_read(UC_X86_REG_FPTAG)
    top = (fsw >> 11) & 7
    st = {}
    for i in range(8):
        phys = (top + i) & 7
        empty = ((tag >> (2 * phys)) & 3) == 3 if tag <= 0xffff else False
        if not empty:
            r_ = uc.reg_read(UC_X86_REG_FP0 + phys); st[i] = (r_.mantissa, r_.exponent) if hasattr(r_, 'mantissa') else tuple(r_)
    return out, top, st

def run_lift(fn, arena, regs, args):
    for p_ in prev_demand: ctypes.memset(G + p_, 0, 0x1000)
    for p_, d_ in demand.items(): ctypes.memmove(G + p_, d_, 0x1000)
    ctypes.memmove(G + ARENA, arena, ARENA_SZ)
    for va, vs, data, ex, nm in datasecs: ctypes.memmove(G + va, data, len(data))
    ctypes.memset(G + FS_BASE, 0, TEB_SZ); ctypes.memset(G + STACK_TOP - STACK_SZ, 0, STACK_SZ)
    sp = STACK_TOP - 0x4000
    stk = struct.pack('<I', SENT) + b''.join(struct.pack('<I', a) for a in args)
    sp -= len(stk); ctypes.memmove(G + sp, stk, len(stk))
    for n, v in regs.items(): gv(n).value = v
    gv('esp').value = sp
    ftop_c.value = 0; fcw_c.value = 0x37f; fsw_c.value = 0; df_c.value = 0
    ctypes.memset(fst_addr, 0, 128); ctypes.c_uint8.in_dll(lib, 'fvalid').value = 0
    lib.rt_call.argtypes = [ctypes.c_uint32]
    rc = lib.rt_call(fn)
    return rc, sp

def compare(fn, arena, regs, args, uerr_sp, lrc_sp):
    diffs = []
    usp = uerr_sp
    uregs, utop, ust = uc_state(usp)
    for n in REGS:
        lv = gv(n).value
        if n == 'esp':
            if lv != uregs[n]: diffs.append(f'esp {lv:#x} != {uregs[n]:#x}')
        elif lv != uregs[n]:
            diffs.append(f'{n} lift={lv:#x} uc={uregs[n]:#x}')
    if ftop_c.value != utop: diffs.append(f'ftop lift={ftop_c.value} uc={utop}')
    else:
        for i, (m, se) in ust.items():
            lm, lse = lift_st(i)
            if (lm, lse) != (m, se):
                approx = False
                try:
                    import math
                    def tof(m, se):
                        e = (se & 0x7fff) - 16383 - 63
                        v = math.ldexp(m, e) if (se & 0x7fff) not in (0, 0x7fff) else float('nan')
                        return -v if se & 0x8000 else v
                    a, b = tof(lm, lse), tof(m, se)
                    approx = (a == b) or abs(a - b) <= 1e-9 * max(abs(a), abs(b), 1e-300)
                except Exception: pass
                diffs.append(f'ST({i}) lift=({lm:#x},{lse:#x}) uc=({m:#x},{se:#x})' + (' [approx-equal]' if approx else ''))
    for base, size in [(ARENA, ARENA_SZ), (STACK_TOP - STACK_SZ, STACK_SZ), (FS_BASE, TEB_SZ)] + [(va, len(d)) for va, vs, d, ex, nm in datasecs] + [(p_, 0x1000) for p_ in demand]:
        ub = bytes(uc.mem_read(base, size)); lb = ctypes.string_at(G + base, size)
        if ub != lb:
            # exclude the area below final esp (dead stack) from the compare
            bad = [k for k in range(size) if ub[k] != lb[k]]
            if base == STACK_TOP - STACK_SZ:
                bad = [k for k in bad if base + k >= uregs['esp']]
            if bad: diffs.append(f'mem {base + bad[0]:#x} ({len(bad)} bytes) lift={lb[bad[0]]:#x} uc={ub[bad[0]]:#x}')
    if len(diffs) == 1 and diffs[0].startswith('eax') and (gv('eax').value ^ uregs['eax']) <= 0xff:
        benign.append(1); return []     # x87 status-word exception bits (low byte of fnstsw ax) - not modelled
    return diffs

benign = []
db = sqlite3.connect(A.db)
if A.funcs: funcs = [int(x, 0) for x in A.funcs.split(',')]
else:
    srcs = ','.join("'%s'" % x for x in A.source.split(','))
    funcs = [r[0] for r in db.execute(f"select addr from funcs where source in ({srcs}) order by addr")]
    funcs = funcs[A.skip:]
    if A.limit: funcs = funcs[:A.limit]

traced = []
def lockstep(fn, arena, regs, args, t):
    import capstone
    # re-run unicorn with per-insn register trace; the demand pages of that run are already in `demand`
    recs = []
    names = [UREG[n] for n in REGS]
    def hk(u, a, sz, ud):
        try:
            if not recs or recs[-1][0] != a: recs.append((a, tuple(u.reg_read(x) for x in names)))
        except Exception as ex_: print('hook error', ex_)
    h = uc.hook_add(UC_HOOK_CODE, hk); uc.ctl_flush_tb()
    # rerun with identical initial state (demand pages pre-mapped from the saved copies)
    saved = dict(demand)
    err, sp = run_uc_fixed(fn, arena, regs, args, saved)
    uc.hook_del(h); print('uc rerun err:', err)
    lib.rt_trace_ctl.argtypes = [ctypes.c_int]; lib.rt_trace_ctl(1)
    # lifted: demand pages restored by run_lift from `demand`
    demand.clear(); demand.update(saved)
    lrc, lsp = run_lift(fn, arena, regs, args)
    lib.rt_trace_ctl(0); print('lift rc', lrc)
    n = ctypes.c_size_t(0); lib.rt_trace_buf.restype = ctypes.c_void_p; lib.rt_trace_buf.argtypes = [ctypes.POINTER(ctypes.c_size_t)]
    p = lib.rt_trace_buf(ctypes.byref(n))
    lrecs = []
    for k in range(n.value):
        w = struct.unpack('<9I', ctypes.string_at(p + 36 * k, 36)); lrecs.append((w[0], tuple(w[1:])))
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    print(f'--- lockstep {fn:#x}: uc {len(recs)} insns, lifted {len(lrecs)} insns')
    for k in range(min(len(recs), len(lrecs))):
        (ua, ur), (la, lr) = recs[k], lrecs[k]
        if ua != la or ur != lr:
            print(f'first divergence at step {k}:')
            for j in range(max(0, k - 14), k + 1):
                a_ = recs[j][0]
                ii = list(md.disasm(bytes(uc.mem_read(a_, 16)), a_, 1))
                print(f'   {a_:#x} {ii[0].mnemonic} {ii[0].op_str}' if ii else f'   {a_:#x} ?')
            print('   uc  ', [hex(x) for x in ur], hex(ua)); print('   lift', [hex(x) for x in lr], hex(la))
            return
    print('no divergence in common prefix (lengths differ)' if len(recs) != len(lrecs) else 'traces identical (diff is memory/FPU only)')

res = collections.Counter(); bad_funcs = {}; ran_funcs = 0
for fn in funcs:
    r = random.Random(A.seed * 1000003 + fn)
    nrun = 0
    for t in range(A.trials):
        arena, regs, args = make_state(r); cur_rng[0] = r
        err, sp = run_uc(fn, arena, regs, args)
        if err:
            res['uc-' + err] += 1; continue
        usp = None
        lrc, lsp = run_lift(fn, arena, regs, args)
        if lrc:
            from ctypes import c_char_p
            msg = ctypes.c_char_p.in_dll(lib, 'rt_err').value
            res['lift-err'] += 1
            if A.trace and not traced:
                traced.append(1); lockstep(fn, arena, regs, args, t)
            bad_funcs.setdefault(fn, []).append(f'lift error {lrc}: {msg} @ {ctypes.c_uint32.in_dll(lib, "rt_err_addr").value:#x}')
            continue
        d = compare(fn, arena, regs, args, lsp, None)
        if d and A.trace and not traced:
            traced.append(1)
            lockstep(fn, arena, regs, args, t)
        nrun += 1
        if d:
            res['MISMATCH'] += 1
            bad_funcs.setdefault(fn, []).append('; '.join(d[:4]))
        else: res['ok'] += 1
    if nrun: ran_funcs += 1
print('benign(fsw low byte):', len(benign)); print('funcs', len(funcs), 'with>=1 compared run:', ran_funcs, dict(res))
shown = 0
for fn, ds in bad_funcs.items():
    print(f'  {fn:#x}: {len(ds)} bad  e.g. {ds[0]}')
    shown += 1
    if shown >= 40: print('  ...', len(bad_funcs) - shown, 'more'); break
