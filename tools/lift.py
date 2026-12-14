#!/usr/bin/env python3
"""x86-32 -> C lifter.

usage:
  lift.py <race.bin> <race.db> --func 0x401000         # print one function
  lift.py <race.bin> <race.db> --all <outdir>          # generate gen_*.c + gen.h + gen_tab.c, print UNIMPL stats
"""
import sys, os, sqlite3, collections, argparse
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capstone
from capstone import x86_const as X
from disasm import Image

REG32 = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi']
R16 = {'ax': 'eax', 'cx': 'ecx', 'dx': 'edx', 'bx': 'ebx', 'sp': 'esp', 'bp': 'ebp', 'si': 'esi', 'di': 'edi'}
R8L = {'al': 'eax', 'cl': 'ecx', 'dl': 'edx', 'bl': 'ebx'}
R8H = {'ah': 'eax', 'ch': 'ecx', 'dh': 'edx', 'bh': 'ebx'}
T = {1: 'u8', 2: 'u16', 4: 'u32'}
S = {1: 's8', 2: 's16', 4: 's32'}
CC = {'e': 'ZF', 'z': 'ZF', 'ne': '!ZF', 'nz': '!ZF', 'l': 'SF!=OF', 'nge': 'SF!=OF', 'ge': 'SF==OF', 'nl': 'SF==OF',
      'le': '(ZF||SF!=OF)', 'ng': '(ZF||SF!=OF)', 'g': '(!ZF&&SF==OF)', 'nle': '(!ZF&&SF==OF)',
      'b': 'CF', 'c': 'CF', 'nae': 'CF', 'ae': '!CF', 'nb': '!CF', 'nc': '!CF', 'be': '(CF||ZF)', 'na': '(CF||ZF)',
      'a': '(!CF&&!ZF)', 'nbe': '(!CF&&!ZF)', 's': 'SF', 'ns': '!SF', 'o': 'OF', 'no': '!OF', 'p': 'PF', 'pe': 'PF',
      'np': '!PF', 'po': '!PF'}
JCC = {'j' + k for k in CC}
# Per game version (keyed by race.bin's PE timestamp, see runtime/ver.c):
#  hooked: direct calls to these go through dispatch() so the runtime can hook them (rt_hook): video mode available?,
#          set video mode, save the graphics options, camera controller, physics steps due, one physics step, input
#          mapping, controller poll, analog binding reader (runtime/gfxopts.c, camera.c, input.c).
#  push:   push-immediate operands read from guest memory instead (so the runtime can change them): insn -> address;
#          the physics pushes its 16 ms step (0.016f) as an argument, the address holds the same constant (camera.c).
VERSIONS = {
    0x362dfdc2: dict(name='v10', hooked={0x44e3e0, 0x447b10, 0x47d9d0, 0x421120, 0x422740, 0x421050, 0x43b290, 0x444e10, 0x446980}| {0x4487a0, 0x44c260, 0x427b10, 0x472f00, 0x46ae70, 0x467ad0, 0x467af0, 0x472b30, 0x465e20, 0x429240, 0x42b570, 0x455bd0},
                     push={0x440403: 0x4c864c}),
    0x36acae44: dict(name='v11', hooked={0x44e720, 0x447e50, 0x47dfe0, 0x4211d0, 0x422900, 0x421100, 0x43b5c0, 0x445170, 0x446ce0, 0x427d10, 0x4734e0, 0x46b3d0, 0x467590, 0x4675b0, 0x473110, 0x466380, 0x429440, 0x42b780, 0x455f10},
                     push={0x440743: 0x4c9674}),
    0x40e074ad: dict(name='v11c', hooked={0x44f4c0, 0x448c10, 0x47e550, 0x421370, 0x422ab0, 0x4212a0, 0x43b720, 0x4452c0, 0x447390, 0x427db0, 0x473d60, 0x46bdf0, 0x468020, 0x468040, 0x473990, 0x466e70, 0x429720, 0x42ba50, 0x456c60},
                     push={0x4408e3: 0x4c99cc}),
}
HOOKED_CALLS = set(); PUSH_FROM_MEM = {}; PFX = 'f_'
FPSRC = {0: 'add', 1: 'mul', 4: 'sub', 5: 'subr', 6: 'div', 7: 'divr'}


class Unimpl(Exception):
    pass


class Lifter:
    def __init__(self, img, db):
        self.img = img
        self.db = db
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.md.detail = True
        self.funcs = {r[0] for r in db.execute('select addr from funcs')}
        self.jt = {}
        for ja, tbl, n in db.execute('select jmp_addr,tbl,count from jtables where jmp_addr!=0'):
            self.jt[ja] = [img.u32(tbl + 4 * k) for k in range(n)]
        self.thunk = {a: iat for a, iat in db.execute('select addr,iat from thunks')}
        self.stats = collections.Counter()

    # ---- operand helpers ----
    def regname(self, r):
        return self.md.reg_name(r)

    def addr(self, op):
        m = op.mem
        parts = []
        if m.base:
            parts.append(self.regname(m.base))
        if m.index:
            parts.append(f'{self.regname(m.index)}*{m.scale}' if m.scale != 1 else self.regname(m.index))
        d = m.disp & 0xffffffff
        if d or not parts:
            parts.append(f'0x{d:x}u')
        if m.segment == X.X86_REG_FS:
            parts.append('FS_BASE')
        elif m.segment not in (0, X.X86_REG_DS, X.X86_REG_ES, X.X86_REG_SS, X.X86_REG_CS):
            raise Unimpl('segment')
        return '(u32)(' + ' + '.join(parts) + ')'

    def rd(self, op, size=None):
        size = size or op.size
        if op.type == X.X86_OP_IMM:
            return f'(({T[size]})0x{op.imm & ((1 << (8 * size)) - 1):x}u)'
        if op.type == X.X86_OP_REG:
            n = self.regname(op.reg)
            if n in REG32: return n
            if n in R16: return f'((u16){R16[n]})'
            if n in R8L: return f'((u8){R8L[n]})'
            if n in R8H: return f'((u8)({R8H[n]}>>8))'
            raise Unimpl('reg ' + n)
        if op.type == X.X86_OP_MEM:
            return f'R{8 * size}({self.addr(op)})'
        raise Unimpl('operand')

    def wr(self, op, v, size=None):
        size = size or op.size
        if op.type == X.X86_OP_REG:
            n = self.regname(op.reg)
            if n in REG32: return f'{n} = {v};'
            if n in R16: return f'{R16[n]} = ({R16[n]} & 0xffff0000u) | (u16)({v});'
            if n in R8L: return f'{R8L[n]} = ({R8L[n]} & 0xffffff00u) | (u8)({v});'
            if n in R8H: return f'{R8H[n]} = ({R8H[n]} & 0xffff00ffu) | ((u32)(u8)({v}) << 8);'
            raise Unimpl('reg ' + n)
        if op.type == X.X86_OP_MEM:
            return f'W{8 * size}({self.addr(op)}, {v});'
        raise Unimpl('wr operand')

    def lab(self, a):
        return f'L_{a:x}'

    def branch(self, t, fins, cond=None):
        """goto if target in this function, else tail-call."""
        if t in fins:
            s = f'goto {self.lab(t)};'
        elif t in self.funcs:
            s = f'{{ {PFX}{t:x}(); goto UNWIND; }}'
        else:
            raise Unimpl('branch to non-entry')
        return f'if ({cond}) {s}' if cond else s

    # ---- one instruction ----
    def insn(self, i, fins):
        m = i.mnemonic
        a = i.address
        nxt = a + i.size
        ops = i.operands
        pfx = ''
        if ' ' in m and m.split()[0] in ('rep', 'repe', 'repne', 'lock', 'repz', 'repnz'):
            pfx, m = m.split(' ', 1)
        L = []
        e = L.append

        if m == 'nop' or m == 'wait' or m == 'fnop' or m == 'int3' and False:
            return L
        if m == 'mov' or (m == 'movnti' and False):
            e(self.wr(ops[0], self.rd(ops[1])))
        elif m in ('movzx', 'movsx'):
            sz = ops[1].size
            v = self.rd(ops[1])
            if m == 'movsx': v = f'(u32)({S[sz]})({v})'
            else: v = f'(u32){v}'
            e(self.wr(ops[0], v if ops[0].size == 4 else f'(u16){v}'))
        elif m == 'lea':
            e(self.wr(ops[0], self.addr(ops[1])))
        elif m == 'push' and i.address in PUSH_FROM_MEM:
            e(f'{{ u32 v = R32(0x{PUSH_FROM_MEM[i.address]:x}u); esp -= 4; W32(esp, v); }}')
        elif m == 'push':
            e(f'{{ u32 v = {self.rd(ops[0], 4) if ops[0].type != X.X86_OP_IMM else "0x%xu" % (ops[0].imm & 0xffffffff)}; esp -= 4; W32(esp, v); }}')
        elif m == 'pop':
            # pop [esp-relative] semantics: value read first, esp incremented before address calc
            e(f'{{ u32 v = R32(esp); esp += 4; {self.wr(ops[0], "v", 4)} }}')
        elif m in ('add', 'sub', 'adc', 'sbb', 'cmp'):
            sz = ops[0].size
            t = T[sz]
            b = self.rd(ops[1], sz)
            s = f'{{ {t} a = {self.rd(ops[0])}, b = {b}, r;'
            if m == 'add': s += ' r = a + b; F_ADD(a, b, r);'
            elif m == 'sub' or m == 'cmp': s += ' r = a - b; F_SUB(a, b, r);'
            elif m == 'adc': s += ' u8 c = CF; r = a + b + c; F_ADC(a, b, r, c);'
            elif m == 'sbb': s += ' u8 c = CF; r = a - b - c; F_SBB(a, b, r, c);'
            if m != 'cmp': s += ' ' + self.wr(ops[0], 'r')
            e(s + ' }')
        elif m in ('and', 'or', 'xor', 'test'):
            sz = ops[0].size
            t = T[sz]
            c = {'and': '&', 'test': '&', 'or': '|', 'xor': '^'}[m]
            s = f'{{ {t} r = {self.rd(ops[0])} {c} {self.rd(ops[1], sz)}; F_LOG(r);'
            if m != 'test': s += ' ' + self.wr(ops[0], 'r')
            e(s + ' }')
        elif m in ('inc', 'dec'):
            t = T[ops[0].size]
            if m == 'inc': e(f'{{ {t} a = {self.rd(ops[0])}, r = a + 1; F_INC(a, r); {self.wr(ops[0], "r")} }}')
            else: e(f'{{ {t} a = {self.rd(ops[0])}, r = a - 1; F_DEC(a, r); {self.wr(ops[0], "r")} }}')
        elif m == 'neg':
            t = T[ops[0].size]
            e(f'{{ {t} a = 0, b = {self.rd(ops[0])}, r = a - b; F_SUB(a, b, r); {self.wr(ops[0], "r")} }}')
        elif m == 'not':
            e(self.wr(ops[0], f'~{self.rd(ops[0])}'))
        elif m in ('shl', 'sal', 'shr', 'sar'):
            sz = ops[0].size
            t = T[sz]
            n = 8 * sz
            cnt = self.rd(ops[1], 1) if len(ops) > 1 else '1'
            s = f'{{ u32 c = (u32)({cnt}) & 31; if (c) {{ {t} a = {self.rd(ops[0])}, r;'
            if m in ('shl', 'sal'):
                s += f' r = (u64)a << c; CF = c <= {n} ? (((u64)a >> ({n} - c)) & 1) : 0; OF = MSB(r) ^ CF;'
            elif m == 'shr':
                s += f' r = c < {n} ? a >> c : 0; CF = (((u64)a >> (c - 1)) & 1); OF = MSB(a);'
            else:
                s += f' r = ({t})(({S[sz]})a >> (c < {n} ? c : {n - 1})); CF = ((({S[sz]})a >> (c - 1 < {n} ? c - 1 : {n - 1})) & 1); OF = 0;'
            s += f' ZSP(r); {self.wr(ops[0], "r")} }} }}'
            e(s)
        elif m in ('rol', 'ror'):
            sz = ops[0].size
            t = T[sz]
            n = 8 * sz
            cnt = self.rd(ops[1], 1) if len(ops) > 1 else '1'
            if m == 'rol':
                body = f'r = ({t})((a << k) | (a >> ({n} - k))); CF = r & 1; OF = MSB(r) ^ CF;'
            else:
                body = f'r = ({t})((a >> k) | (a << ({n} - k))); CF = MSB(r); OF = MSB(r) ^ ((r >> ({n} - 2)) & 1);'
            e(f'{{ u32 c = (u32)({cnt}) & 31; u32 k = c % {n}; if (c) {{ {t} a = {self.rd(ops[0])}, r = a; if (k) {{ {body} }} {self.wr(ops[0], "r")} }} }}')
        elif m == 'imul':
            if len(ops) == 1:
                sz = ops[0].size
                if sz == 4: e(f'{{ s64 p = (s64)(s32)eax * (s32){self.rd(ops[0])}; eax = (u32)p; edx = (u32)(p >> 32); CF = OF = (p != (s64)(s32)p); }}')
                elif sz == 2: e(f'{{ s32 p = (s32)(s16)eax * (s16){self.rd(ops[0])}; eax = (eax & 0xffff0000u) | (u16)p; edx = (edx & 0xffff0000u) | (u16)(p >> 16); CF = OF = (p != (s32)(s16)p); }}')
                else: e(f'{{ s32 p = (s32)(s8)eax * (s8){self.rd(ops[0])}; eax = (eax & 0xffff0000u) | (u16)p; CF = OF = (p != (s32)(s8)p); }}')
            else:
                x, y = (ops[0], ops[1]) if len(ops) == 2 else (ops[1], ops[2])
                sz = ops[0].size
                if sz == 4:
                    ys = f'(s32)0x{y.imm & 0xffffffff:x}' if y.type == X.X86_OP_IMM else f'(s32){self.rd(y, 4)}'
                    e(f'{{ s64 p = (s64)(s32){self.rd(x, 4)} * {ys}; CF = OF = (p != (s64)(s32)p); {self.wr(ops[0], "(u32)p")} }}')
                else:
                    ys = f'(s16)0x{y.imm & 0xffff:x}' if y.type == X.X86_OP_IMM else f'(s16){self.rd(y, 2)}'
                    e(f'{{ s32 p = (s32)(s16){self.rd(x, 2)} * {ys}; CF = OF = (p != (s32)(s16)p); {self.wr(ops[0], "(u16)p")} }}')
        elif m == 'mul':
            sz = ops[0].size
            if sz == 4: e(f'{{ u64 p = (u64)eax * {self.rd(ops[0])}; eax = (u32)p; edx = (u32)(p >> 32); CF = OF = (edx != 0); }}')
            elif sz == 2: e(f'{{ u32 p = (u32)(u16)eax * {self.rd(ops[0])}; eax = (eax & 0xffff0000u) | (u16)p; edx = (edx & 0xffff0000u) | (u16)(p >> 16); CF = OF = ((p >> 16) != 0); }}')
            else: e(f'{{ u32 p = (u32)(u8)eax * {self.rd(ops[0])}; eax = (eax & 0xffff0000u) | (u16)p; CF = OF = ((p >> 8) != 0); }}')
        elif m in ('div', 'idiv'):
            if ops[0].size == 1:
                if m == 'div': e(f'{{ u16 n_ = (u16)eax; u8 d_ = {self.rd(ops[0])}; if (!d_ || n_ / d_ > 0xff) UNIMPL(0x{a:x}, "div fault"); eax = (eax & 0xffff0000u) | (u8)(n_ / d_) | ((u32)(u8)(n_ % d_) << 8); }}')
                else: e(f'{{ s16 n_ = (s16)eax; s8 d_ = (s8){self.rd(ops[0])}; if (!d_ || n_ / d_ > 127 || n_ / d_ < -128) UNIMPL(0x{a:x}, "idiv fault"); eax = (eax & 0xffff0000u) | (u8)(n_ / d_) | ((u32)(u8)(n_ % d_) << 8); }}')
                return L
            if ops[0].size == 2:
                if m == 'div': e(f'{{ u32 n_ = ((u32)(u16)edx << 16) | (u16)eax; u16 d_ = {self.rd(ops[0])}; if (!d_ || n_ / d_ > 0xffff) UNIMPL(0x{a:x}, "div fault"); eax = (eax & 0xffff0000u) | (u16)(n_ / d_); edx = (edx & 0xffff0000u) | (u16)(n_ % d_); }}')
                else: e(f'{{ s32 n_ = (s32)(((u32)(u16)edx << 16) | (u16)eax); s16 d_ = (s16){self.rd(ops[0])}; if (!d_ || n_ / d_ > 32767 || n_ / d_ < -32768) UNIMPL(0x{a:x}, "idiv fault"); eax = (eax & 0xffff0000u) | (u16)(n_ / d_); edx = (edx & 0xffff0000u) | (u16)(n_ % d_); }}')
                return L
            if m == 'div': e(f'{{ u32 q, r; div32(((u64)edx << 32) | eax, {self.rd(ops[0])}, &q, &r, 0x{a:x}); eax = q; edx = r; }}')
            else: e(f'{{ u32 q, r; idiv32((s64)(((u64)edx << 32) | eax), (s32){self.rd(ops[0])}, &q, &r, 0x{a:x}); eax = q; edx = r; }}')
        elif m == 'cdq': e('edx = (s32)eax < 0 ? 0xffffffffu : 0;')
        elif m == 'cwde': e('eax = (u32)(s32)(s16)eax;')
        elif m == 'cwd': e('edx = (edx & 0xffff0000u) | ((s16)eax < 0 ? 0xffffu : 0);')
        elif m == 'xchg':
            sz = ops[0].size
            e(f'{{ {T[sz]} x = {self.rd(ops[0])}, y = {self.rd(ops[1])}; {self.wr(ops[0], "y")} {self.wr(ops[1], "x")} }}')
        elif m.startswith('set') and m[3:] in CC:
            e(self.wr(ops[0], f'({CC[m[3:]]}) ? 1 : 0'))
        elif m in ('clc',): e('CF = 0;')
        elif m in ('stc',): e('CF = 1;')
        elif m == 'cmc': e('CF = !CF;')
        elif m == 'cld': e('DF = 0;')
        elif m == 'std': e('DF = 1;')
        elif m == 'sahf': e('{ u8 h = eax >> 8; CF = h & 1; PF = (h >> 2) & 1; ZF = (h >> 6) & 1; SF = (h >> 7) & 1; }')
        elif m == 'lahf': e('eax = (eax & 0xffff00ffu) | ((u32)(CF | 2 | (PF << 2) | (ZF << 6) | (SF << 7)) << 8);')
        elif m == 'leave': e('esp = ebp; ebp = R32(esp); esp += 4;')
        elif m == 'pushal': e('{ u32 t = esp; esp -= 32; W32(esp+28, eax); W32(esp+24, ecx); W32(esp+20, edx); W32(esp+16, ebx); W32(esp+12, t); W32(esp+8, ebp); W32(esp+4, esi); W32(esp, edi); }')
        elif m == 'popal': e('edi = R32(esp); esi = R32(esp+4); ebp = R32(esp+8); ebx = R32(esp+16); edx = R32(esp+20); ecx = R32(esp+24); eax = R32(esp+28); esp += 32;')
        elif m == 'pushfd': e('esp -= 4; W32(esp, CF | 2 | (PF << 2) | (ZF << 6) | (SF << 7) | 0x200 | (DF << 10) | (OF << 11));')
        elif m == 'popfd': e('{ u32 v = R32(esp); esp += 4; CF = v & 1; PF = (v >> 2) & 1; ZF = (v >> 6) & 1; SF = (v >> 7) & 1; DF = (v >> 10) & 1; OF = (v >> 11) & 1; }')
        elif m == 'rdtsc': e('{ u64 t_ = __builtin_ia32_rdtsc(); eax = (u32)t_; edx = (u32)(t_ >> 32); }')
        elif m == 'cpuid': e('{ u32 a_, b_, c_, d_; __asm__ volatile("cpuid" : "=a"(a_), "=b"(b_), "=c"(c_), "=d"(d_) : "a"(eax), "c"(ecx)); eax = a_; ebx = b_; ecx = c_; edx = d_; }')
        elif m in ('rcl', 'rcr'):
            sz = ops[0].size; t = T[sz]; n = 8 * sz
            cnt = self.rd(ops[1], 1) if len(ops) > 1 else '1'
            if m == 'rcl': step = f'{{ u8 t_ = MSB(r); r = ({t})((r << 1) | CF); CF = t_; }}'; of = 'OF = MSB(r) ^ CF;'
            else: step = f'{{ u8 t_ = r & 1; r = ({t})((r >> 1) | ((u32)CF << {n - 1})); CF = t_; }}'; of = f'OF = MSB(r) ^ ((r >> {n - 2}) & 1);'
            e(f'{{ u32 c = ((u32)({cnt}) & 31) % {n + 1}; {t} r = {self.rd(ops[0])}; u32 c0 = (u32)({cnt}) & 31; for (u32 k_ = 0; k_ < c; k_++) {step} if (c0) {{ {of} }} {self.wr(ops[0], "r")} }}')
        elif m in ('shld', 'shrd'):
            sz = ops[0].size; t = T[sz]; n = 8 * sz
            cnt = self.rd(ops[2], 1) if ops[2].type != X.X86_OP_REG else '(u8)ecx'
            if m == 'shld': body = f'r = ({t})(((u64)a << c) | ((u64)b >> ({n} - c))); CF = (((u64)a >> ({n} - c)) & 1); OF = MSB(r) ^ MSB(a);'
            else: body = f'r = ({t})(((u64)a >> c) | ((u64)b << ({n} - c))); CF = (((u64)a >> (c - 1)) & 1); OF = MSB(r) ^ MSB(a);'
            e(f'{{ u32 c = (u32)({cnt}) & 31; if (c && c < {n}) {{ {t} a = {self.rd(ops[0])}, b = {self.rd(ops[1])}, r; {body} ZSP(r); {self.wr(ops[0], "r")} }} }}')
        elif m == 'xlatb': e('eax = (eax & 0xffffff00u) | R8(ebx + (u8)eax);')
        elif m == 'bswap': e(self.wr(ops[0], f'__builtin_bswap32({self.rd(ops[0])})'))
        elif m in ('movsb', 'movsw', 'movsd', 'stosb', 'stosw', 'stosd', 'lodsb', 'lodsw', 'lodsd',
                   'scasb', 'scasw', 'scasd', 'cmpsb', 'cmpsw', 'cmpsd') and not any(o.type == X.X86_OP_REG and self.regname(o.reg).startswith('xmm') for o in ops):
            self.string(m, pfx, e, a)
        elif m == 'loop' or m == 'loope' or m == 'loopne':
            t = ops[0].imm
            c = {'loop': '', 'loope': ' && ZF', 'loopne': ' && !ZF'}[m]
            e(self.branch(t, fins, f'(--ecx != 0{c})'))
        elif m == 'jecxz' or m == 'jcxz':
            e(self.branch(ops[0].imm, fins, 'ecx == 0'))
        elif m in JCC:
            e(self.branch(ops[0].imm, fins, CC[m[1:]]))
        elif m == 'jmp':
            if ops[0].type == X.X86_OP_IMM:
                e(self.branch(ops[0].imm, fins))
            elif a in self.jt:
                tg = sorted(set(self.jt[a]))
                cs = ' '.join(f'case 0x{t:x}: {self.branch(t, fins)}' for t in tg)
                e(f'switch ({self.rd(ops[0], 4)}) {{ {cs} default: UNIMPL(0x{a:x}, "jtab miss"); }}')
            else:
                e(f'dispatch({self.rd(ops[0], 4)}); goto UNWIND;')
        elif m == 'call':
            if ops[0].type == X.X86_OP_IMM:
                t = ops[0].imm
                e(f'esp -= 4; W32(esp, 0x{nxt:x}u);')
                if t in HOOKED_CALLS: e(f'dispatch(0x{t:x}u); if (RA != 0x{nxt:x}u) goto UNWIND;')
                elif t in self.funcs: e(f'{PFX}{t:x}(); if (RA != 0x{nxt:x}u) goto UNWIND;')
                else: raise Unimpl('call to non-function')
            else:
                e(f'{{ u32 t_ = {self.rd(ops[0], 4)}; esp -= 4; W32(esp, 0x{nxt:x}u); dispatch(t_); if (RA != 0x{nxt:x}u) goto UNWIND; }}')
        elif m in ('ret', 'retn'):
            n = 4 + (ops[0].imm if ops else 0)
            e(f'RA = R32(esp); esp += {n}; return;')
        elif m.startswith('f') or m == 'wait':
            self.fpu(i, e)
        else:
            raise Unimpl(m)
        return L

    def string(self, m, pfx, e, a):
        sz = {'b': 1, 'w': 2, 'd': 4}[m[-1]]
        base = m[:-1]
        t = T[sz]
        st = f'(DF ? -{sz} : {sz})'
        if base == 'movs': body = f'W{8*sz}(edi, R{8*sz}(esi)); esi += {st}; edi += {st};'
        elif base == 'stos': body = f'W{8*sz}(edi, ({t})eax); edi += {st};'
        elif base == 'lods':
            body = {1: 'eax = (eax & ~0xffu) | R8(esi);', 2: 'eax = (eax & ~0xffffu) | R16(esi);', 4: 'eax = R32(esi);'}[sz] + f' esi += {st};'
        elif base == 'scas': body = f'{{ {t} a_ = ({t})eax, b_ = R{8*sz}(edi), r_ = a_ - b_; F_SUB(a_, b_, r_); }} edi += {st};'
        else: body = f'{{ {t} a_ = R{8*sz}(esi), b_ = R{8*sz}(edi), r_ = a_ - b_; F_SUB(a_, b_, r_); }} esi += {st}; edi += {st};'
        if not pfx:
            e(body)
        elif base in ('scas', 'cmps'):
            cont = 'ZF' if pfx in ('repe', 'repz') else '!ZF'
            e(f'while (ecx) {{ {body} ecx--; if (!({cont})) break; }}')
        else:
            if base == 'movs':
                e(f'if (!DF && ((u64)edi >= (u64)esi + (u64)ecx * {sz} || (u64)edi + (u64)ecx * {sz} <= esi)) {{ memmove(G + edi, G + esi, (size_t)ecx * {sz}); esi += ecx * {sz}; edi += ecx * {sz}; ecx = 0; }} else while (ecx) {{ {body} ecx--; }}')
            else:
                e(f'while (ecx) {{ {body} ecx--; }}')

    # ---- x87, decoded from raw bytes ----
    def fpu(self, i, e):
        b = bytes(i.bytes)
        k = 0
        while b[k] in (0x9b, 0x66, 0xf2, 0xf3, 0x2e, 0x3e, 0x26, 0x36, 0x64, 0x65): k += 1
        if b[k] == 0x9b - 0 and False: pass
        op = b[k]
        if op == 0x9b: return
        if not (0xd8 <= op <= 0xdf): raise Unimpl(i.mnemonic)
        modrm = b[k + 1]
        mod, reg, rm = modrm >> 6, (modrm >> 3) & 7, modrm & 7
        mem = None
        if mod != 3:
            mem = self.addr([o for o in i.operands if o.type == X.X86_OP_MEM][0])
        a = f'ST(0)'
        sti = f'ST({rm})'

        def arith(kind, dst, x, y):
            """dst = x <kind> y where x,y are C exprs."""
            ex = {'add': f'{x} + {y}', 'mul': f'{x} * {y}', 'sub': f'{x} - {y}', 'subr': f'{y} - {x}',
                  'div': f'{x} / {y}', 'divr': f'{y} / {x}'}[kind]
            return f'{dst} = fprc({ex});'

        if op in (0xd8, 0xdc, 0xde):
            if mod != 3:  # memory
                if op == 0xd8: src, kinds = f'(long double)(*(af32 *)(G + {mem}))', None
                elif op == 0xdc: src = f'(long double)(*(af64 *)(G + {mem}))'
                else: src = f'(long double)(s16)R16({mem})'
                if op == 0xde: src = f'(long double)(s16)R16({mem})'
                if reg in (2, 3):
                    e(f'fcom_(ST(0), {src});')
                    if reg == 3: e('fpop();')
                else:
                    e(arith(FPSRC[reg], 'ST(0)', 'ST(0)', src))
            else:
                if op == 0xd8:
                    if reg in (2, 3):
                        e(f'fcom_(ST(0), {sti});')
                        if reg == 3: e('fpop();')
                    else:
                        e(arith(FPSRC[reg], 'ST(0)', 'ST(0)', sti))
                else:  # dc / de: dest = st(i); sub/div roles swapped vs reg field
                    if op == 0xde and reg == 3:
                        if rm == 1: e('fcom_(ST(0), ST(1)); fpop(); fpop();')
                        else: raise Unimpl('de d8+i')
                        return
                    if reg in (2, 3): raise Unimpl('fcom2')
                    kind = {0: 'add', 1: 'mul', 4: 'subr', 5: 'sub', 6: 'divr', 7: 'div'}[reg]
                    e(arith(kind, sti, sti, 'ST(0)'))
                    if op == 0xde: e('fpop();')
            return
        if op == 0xd9:
            if mod != 3:
                if reg == 0: e(f'fpush(*(af32 *)(G + {mem}));')
                elif reg == 2: e(f'*(af32 *)(G + {mem}) = (float)ST(0);')
                elif reg == 3: e(f'*(af32 *)(G + {mem}) = (float)ST(0); fpop();')
                elif reg == 5: e(f'fcw = R16({mem});')
                elif reg == 4: e(f'fcw = R16({mem}); fsw = R16({mem} + 4); ftop = (fsw >> 11) & 7;')
                elif reg == 6: e(f'{{ memset(G + {mem}, 0, 28); W16({mem}, fcw); W16({mem} + 4, fsw_get()); W16({mem} + 8, 0xffff); }}')
                elif reg == 7: e(f'W16({mem}, fcw);')
                else: raise Unimpl('d9 mem /%d' % reg)
                return
            full = modrm
            if full < 0xc8: e(f'fpush({sti});')
            elif full < 0xd0: e(f'{{ long double t = ST(0); ST(0) = {sti}; {sti} = t; }}')
            else:
                tab = {0xe0: 'ST(0) = -ST(0);', 0xe1: 'ST(0) = fabsl(ST(0));',
                       0xe4: 'fcom_(ST(0), 0.0L);', 0xe5: 'fxam_();', 0xe8: 'fpush(1.0L);', 0xe9: 'fpush(log2l(10.0L));',
                       0xea: 'fpush(log2l(expl(1.0L)));', 0xeb: 'fpush(3.14159265358979323846264338327950288L);',
                       0xec: 'fpush(log10l(2.0L));', 0xed: 'fpush(logl(2.0L));', 0xee: 'fpush(0.0L);',
                       0xf0: 'ST(0) = expm1l(ST(0)) ;', 0xf1: 'ST(1) = ST(1) * log2l(ST(0)); fpop();',
                       0xf2: 'ST(0) = tanl(ST(0)); fpush(1.0L); fsw &= ~0x400;',
                       0xf3: 'ST(1) = atan2l(ST(1), ST(0)); fpop();',
                       0xf6: 'ftop = (ftop - 1) & 7;', 0xf7: 'ftop = (ftop + 1) & 7;',
                       0xf8: 'ST(0) = fmodl(ST(0), ST(1)); fsw &= ~0x400;',
                       0xf5: 'ST(0) = remainderl(ST(0), ST(1)); fsw &= ~0x400;',
                       0xf9: 'ST(1) = ST(1) * log2l(ST(0) + 1.0L); fpop();',
                       0xfa: 'ST(0) = fprc(sqrtl(ST(0)));', 0xfb: '{ long double x = ST(0); ST(0) = sinl(x); fpush(cosl(x)); fsw &= ~0x400; }',
                       0xfc: 'ST(0) = fround_int(ST(0));', 0xfd: 'ST(0) = fscale_(ST(0), ST(1));',
                       0xfe: 'ST(0) = sinl(ST(0)); fsw &= ~0x400;', 0xff: 'ST(0) = cosl(ST(0)); fsw &= ~0x400;', 0xd0: ''}
                if full not in tab or full in (0xf0, 0xf1, 0xf9, 0xea, 0xe9): raise Unimpl('d9 %02x' % full)
                if tab[full]: e(tab[full])
            return
        if op == 0xdb or op == 0xda or op == 0xdf and mod != 3 and reg in (0, 2, 3, 5, 7):
            pass
        if op == 0xda and mod != 3:
            src = f'(long double)(s32)R32({mem})'
            if reg in (2, 3):
                e(f'fcom_(ST(0), {src});')
                if reg == 3: e('fpop();')
            else: e(arith(FPSRC[reg], 'ST(0)', 'ST(0)', src))
            return
        if op == 0xda and modrm == 0xe9: e('fcom_(ST(0), ST(1)); fpop(); fpop();'); return
        if op == 0xdb and mod != 3:
            if reg == 0: e(f'fpush((s32)R32({mem}));')
            elif reg == 2: e(f'W32({mem}, (s32)fround_int(ST(0)));')
            elif reg == 3: e(f'W32({mem}, (s32)fround_int(ST(0))); fpop();')
            elif reg == 5: e(f'fpush(*(af80 *)(G + {mem}));')
            elif reg == 7: e(f'{{ long double v = ST(0); memcpy(G + {mem}, &v, 10); fpop(); }}')
            else: raise Unimpl('db mem /%d' % reg)
            return
        if op == 0xdd and mod != 3:
            if reg == 0: e(f'fpush(*(af64 *)(G + {mem}));')
            elif reg == 2: e(f'*(af64 *)(G + {mem}) = (double)ST(0);')
            elif reg == 3: e(f'*(af64 *)(G + {mem}) = (double)ST(0); fpop();')
            elif reg == 7: e(f'W16({mem}, fsw_get());')
            else: raise Unimpl('dd mem /%d' % reg)
            return
        if op == 0xdd and mod == 3:
            if reg == 2: e(f'{sti} = ST(0);'); return
            if reg == 3: e(f'{sti} = ST(0); fpop();'); return
            if reg == 0: e(f'fvalid &= ~(1 << ((ftop + {rm}) & 7));'); return  # ffree
            if reg in (4, 5): e(f'fcom_(ST(0), {sti});' + (' fpop();' if reg == 5 else '')); return
        if op == 0xdf and mod != 3:
            if reg == 0: e(f'fpush((s16)R16({mem}));')
            elif reg == 2: e(f'W16({mem}, (s16)fround_int(ST(0)));')
            elif reg == 3: e(f'W16({mem}, (s16)fround_int(ST(0))); fpop();')
            elif reg == 5: e(f'fpush((s64)R32({mem}) | ((s64)(s32)R32({mem} + 4) << 32));')
            elif reg == 7: e(f'{{ s64 v = (s64)fround_int(ST(0)); W32({mem}, (u32)v); W32({mem} + 4, (u32)(v >> 32)); fpop(); }}')
            else: raise Unimpl('df mem /%d' % reg)
            return
        if op == 0xdf and modrm == 0xe0:
            e('eax = (eax & 0xffff0000u) | fsw_get();'); return
        if op == 0xdb and mod == 3 and modrm in (0xe2, 0xe3):
            e('fsw = 0;' if modrm == 0xe2 else 'fsw = 0; fcw = 0x37f; ftop = 0; fvalid = 0;'); return
        if op in (0xdb, 0xdf) and mod == 3 and 0xe8 <= modrm <= 0xf7:
            # fucomi/fcomi(p): set ZF,PF,CF
            e(f'{{ long double a_ = ST(0), b_ = {sti}; if (isnan(a_) || isnan(b_)) {{ ZF = PF = CF = 1; }} else {{ ZF = (a_ == b_); PF = 0; CF = (a_ < b_); }} OF = SF = 0; }}')
            if op == 0xdf: e('fpop();')
            return
        raise Unimpl(f'fpu {b.hex()} {i.mnemonic}')

    # ---- whole function ----
    def func(self, fa):
        dec = {}
        work = [fa]
        while work:
            a = work.pop()
            while a not in dec:
                ii = list(self.md.disasm(self.img.read(a, 16), a, 1))
                if not ii:
                    break
                i = ii[0]
                dec[a] = i
                m = i.mnemonic.split(' ')[-1]
                if m in JCC or m in ('loop', 'loope', 'loopne', 'jecxz', 'jcxz') or m == 'jmp':
                    if i.operands[0].type == X.X86_OP_IMM:
                        t = i.operands[0].imm
                        if t == fa or t not in self.funcs:
                            work.append(t)
                    elif a in self.jt:
                        work.extend(self.jt[a])
                if m in ('ret', 'retn', 'jmp', 'int3', 'hlt', 'ud2') or m.startswith('ret'):
                    break
                a += i.size
        if fa not in dec:                       # entry does not decode: a data word taken for a code pointer
            raise Unimpl('junk function (undecodable entry)')
        addrs = sorted(dec)
        fins = set(addrs)
        JUNK = {'vmread', 'movnti', 'aam', 'aad', 'int', 'retf', 'sldt', 'les', 'lds', 'int1', 'bound',
                'arpl', 'salc', 'into', 'lcall', 'ljmp', 'in', 'out', 'hlt', 'cli', 'sti', 'iretd', 'vmwrite', 'invd', 'wbinvd'}
        for i in dec.values():
            mm = i.mnemonic.split(' ')[-1]
            if mm in JUNK or any(o.type == X.X86_OP_REG and self.regname(o.reg) in ('ds', 'es', 'ss', 'gs') for o in i.operands):
                raise Unimpl('junk function (%s)' % mm)
        targets = {fa}
        for a, i in dec.items():
            m = i.mnemonic.split(' ')[-1]
            if m in JCC or m in ('jmp', 'loop', 'loope', 'loopne', 'jecxz', 'jcxz'):
                if i.operands[0].type == X.X86_OP_IMM: targets.add(i.operands[0].imm)
                elif a in self.jt: targets.update(self.jt[a])
        out = []
        lines = []
        prev_fall = None
        for n, a in enumerate(addrs):
            i = dec[a]
            if prev_fall is not None and prev_fall != a:
                if prev_fall in fins:
                    lines.append(f'  goto {self.lab(prev_fall)};')
                    targets.add(prev_fall)
                elif prev_fall in self.funcs:
                    lines.append(f'  {PFX}{prev_fall:x}(); goto UNWIND;')
                else:
                    lines.append(f'  UNIMPL(0x{prev_fall:x}, "fallthrough to unknown");')
                prev_fall = None
            lines.append(('@LAB', a))
            try:
                body = self.insn(i, fins)
            except Unimpl as ex:
                self.stats[str(ex)] += 1
                body = [f'UNIMPL(0x{a:x}, "{ex} / {i.mnemonic} {i.op_str}");'.replace('\\', '')]
            lines.append(f'  /* {a:x}: {i.mnemonic} {i.op_str} */')
            lines.append(f'  TR(0x{a:x});')
            for l in body: lines.append('  ' + l)
            m = i.mnemonic.split(' ')[-1]
            falls = not (m in ('ret', 'retn', 'jmp', 'int3', 'hlt', 'ud2') or m.startswith('ret'))
            prev_fall = a + i.size if falls else None
        if prev_fall is not None:
            if prev_fall in self.funcs: lines.append(f'  {PFX}{prev_fall:x}(); goto UNWIND;')
            else: lines.append('  UNIMPL(0x%x, "fell off function");' % prev_fall)
        rets = set()
        for a_, i_ in dec.items():
            if i_.mnemonic == 'call' and a_ + i_.size in fins: rets.add(a_ + i_.size)
            if i_.mnemonic == 'push' and i_.operands[0].type == X.X86_OP_IMM and (i_.operands[0].imm & 0xffffffff) in fins:
                rets.add(i_.operands[0].imm & 0xffffffff)
        targets |= rets
        out_tail = [' UNWIND:; switch (RA) { ' + ' '.join(f'case 0x{r_:x}u: goto {self.lab(r_)};' for r_ in sorted(rets)) + ' default: return; }']
        hdr = [f'void {PFX}{fa:x}(void) {{', '  u8 CF = 0, ZF = 0, SF = 0, OF = 0, PF = 0; (void)CF; (void)ZF; (void)SF; (void)OF; (void)PF;', f'  goto {self.lab(fa)};']
        for l in lines:
            if isinstance(l, tuple):
                if l[1] in targets: out.append(f' {self.lab(l[1])}:;')
            else:
                out.append(l)
        return '\n'.join(hdr + out + out_tail + ['}'])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('exe'); ap.add_argument('db', nargs='?')
    ap.add_argument('--print-version', action='store_true', help="print the version's name (v10, v11) and exit")
    ap.add_argument('--func'); ap.add_argument('--all')
    ap.add_argument('--per', type=int, default=400)
    a = ap.parse_args()
    img = Image(a.exe)
    global PFX
    v = VERSIONS.get(img.stamp)
    if not v: sys.exit(f'unknown race.bin version (PE timestamp 0x{img.stamp:x})')
    if a.print_version:
        print(v['name']); return
    HOOKED_CALLS.update(v['hooked']); PUSH_FROM_MEM.update(v['push']); PFX = v['name'] + '_f_'
    tab = v['name'] + '_gen_tab'
    db = sqlite3.connect(a.db)
    lf = Lifter(img, db)
    if a.func:
        print(lf.func(int(a.func, 0)))
        return
    os.makedirs(a.all, exist_ok=True)
    fl = sorted(lf.funcs)
    with open(f'{a.all}/gen.h', 'w') as h:
        h.write('#include "rt.h"\n' + ''.join(f'void {PFX}{f:x}(void);\n' for f in fl))
    for k in range(0, len(fl), a.per):
        with open(f'{a.all}/gen_{k // a.per:03d}.c', 'w') as c:
            c.write('#include "gen.h"\n#pragma GCC diagnostic ignored "-Wunused-label"\n')
            for f in fl[k:k + a.per]:
                try:
                    c.write(lf.func(f) + '\n')
                except Exception as ex:
                    lf.stats['FUNC FAIL ' + str(ex)] += 1
                    c.write(f'void {PFX}{f:x}(void) {{ UNIMPL(0x{f:x}, "lift failure"); }}\n')
    with open(f'{a.all}/gen_tab.c', 'w') as t:
        t.write(f'#include "gen.h"\nconst struct gen_ent {tab}[] = {{\n' +
                ''.join(f'  {{0x{f:x}, {PFX}{f:x}}},\n' for f in fl) + '};\n' +
                f'const unsigned {tab}_n = {len(fl)};\n')
    print('unimpl stats (insns):', sum(lf.stats.values()))
    for k, v in lf.stats.most_common(40):
        print(f'  {v:6d}  {k}')


if __name__ == '__main__':
    main()
