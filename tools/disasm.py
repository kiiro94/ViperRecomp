#!/usr/bin/env python3
"""Recursive-descent disassembler for race.bin -> SQLite analysis DB.

usage: python -I tools/disasm.py "Viper Racing/Data/race.bin" analysis/race.db

Tables:
  insns(addr PK, size, mnem, ops, func, kind)   kind: '' | call | jmp | jcc | ret | ijmp | icall
  funcs(addr PK, size, nblocks, ninsns, source, name)
  xrefs(src, dst, type)       type: call | jmp | jcc | jtab | data | ptr
  thunks(addr PK, iat, dll, name)
  jtables(jmp_addr, table, count)
  meta(k, v)
"""
import os, sys, sqlite3, struct, collections
import pefile, capstone
from capstone import x86_const as X

JCC = {'ja','jae','jb','jbe','jc','je','jg','jge','jl','jle','jna','jnae','jnb','jnbe','jnc','jne',
       'jng','jnge','jnl','jnle','jno','jnp','jns','jnz','jo','jp','jpe','jpo','js','jz','jcxz','jecxz',
       'loop','loope','loopne'}


class Image:
    def __init__(self, path):
        self.pe = pe = pefile.PE(path)
        self.base = pe.OPTIONAL_HEADER.ImageBase
        self.stamp = pe.FILE_HEADER.TimeDateStamp
        self.entry = self.base + pe.OPTIONAL_HEADER.AddressOfEntryPoint
        self.secs = []  # (va, vsize, data, name, flags)
        for s in pe.sections:
            va = self.base + s.VirtualAddress
            vs = max(s.Misc_VirtualSize, 1)
            data = s.get_data()[:vs].ljust(vs, b'\0')
            self.secs.append((va, vs, data, s.Name.rstrip(b'\0').decode(), s.Characteristics))
        self.unpatch()
        text = [s for s in self.secs if s[4] & 0x20000000]
        self.text = (text[0][0], text[0][0] + text[0][1]) if text else (0, 0)
        for s in self.secs:
            if s[3].startswith('.text'):
                self.text = (s[0], s[0] + s[1])
        self.iat = {}  # va of IAT slot -> (dll, name)
        for e in getattr(pe, 'DIRECTORY_ENTRY_IMPORT', []):
            for i in e.imports:
                nm = i.name.decode() if i.name else f'ord{i.ordinal}'
                self.iat[i.address] = (e.dll.decode(), nm)

    # Third-party edits undone so the translation is the original game, per race.bin (PE timestamp):
    #  the community-patched 1.1 distributed by CGN (0x40e074ad, "v1.2.5 2016"): the car loader's `je` that skips the spoiler model (%ss.mod)
    #  unless the car's upgrades call for it is NOPed at 0x4673d7, so every car shows the spoiler (1.0 has the jump).
    # Changes made on purpose, in the same table:
    #  rear-view mirror in every camera view: 1.0 and 1.1 draw it only in views 0-2 (`cmp eax, 2; je` in the "mirror
    #  wanted?" function: 1.0 0x45dab0, 1.1 0x45de60); the community build draws it in views 0-7 (`cmp eax, 7; jbe`),
    #  which is copied here.
    #  rear-view mirror's field of view in 1.0: its projection (0x460210) passes a raw 20.0 as the angle in radians, a
    #  much wider view than 1.1, which reads it from the mirror_fov setting (default 98 degrees, in radians 1.71042;
    #  0x460930); 1.0 gets 1.1's default.
    UNPATCH = {0x40e074ad: {0x4673d7: (b'\x90\x90', b'\x74\x27')},
               0x362dfdc2: {0x45dac4: (b'\x02\x74', b'\x07\x76'), 0x460211: (b'\x00\x00\xa0\x41', b'\x21\xef\xda\x3f')},
               0x36acae44: {0x45de74: (b'\x02\x74', b'\x07\x76')}}

    def unpatch(self):
        for va, (bad, good) in self.UNPATCH.get(self.stamp, {}).items():
            for k, (sva, vs, data, nm, fl) in enumerate(self.secs):
                if sva <= va < sva + vs and data[va - sva:va - sva + len(bad)] == bad:
                    o = va - sva
                    self.secs[k] = (sva, vs, data[:o] + good + data[o + len(good):], nm, fl)
                    print(f'[image] edited bytes at 0x{va:x}', file=sys.stderr)

    def sec(self, va):
        for s in self.secs:
            if s[0] <= va < s[0] + s[1]:
                return s

    def in_text(self, va):
        return self.text[0] <= va < self.text[1]

    def read(self, va, n):
        s = self.sec(va)
        if not s:
            return b''
        o = va - s[0]
        return s[2][o:o + n]

    def u32(self, va):
        b = self.read(va, 4)
        return struct.unpack('<I', b)[0] if len(b) == 4 else None


def main(path, out):
    img = Image(path)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True

    insns = {}                      # addr -> (size, mnem, ops, kind)
    xrefs = set()                   # (src,dst,type)
    func_src = {}                   # func entry -> source
    thunks = {}                     # addr -> iat va
    jtables = []                    # (jmp_addr, table, count)
    owner = {}                      # insn addr -> func entry (first claimer)
    func_blocks = collections.defaultdict(set)

    fq = collections.deque()
    cmp_bound = {}                  # func -> (addr of ja, entries)
    prev_cmp = {}

    def add_func(a, src):
        if not img.in_text(a) or a in func_src:
            return
        func_src[a] = src
        fq.append(a)

    def decode(a):
        b = img.read(a, 16)
        for i in md.disasm(b, a, 1):
            return i
        return None

    def mem_abs_target(i):
        """absolute [imm32] memory operand (no base/index) -> address or None."""
        for op in i.operands:
            if op.type == X.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0 and op.mem.segment == 0:
                return op.mem.disp & 0xffffffff
        return None

    def scan_jtable(i, fa):
        """jmp [reg*4 + table]: read entries that point into .text."""
        for op in i.operands:
            if op.type == X.X86_OP_MEM and op.mem.index != 0 and op.mem.scale == 4 and op.mem.base == 0:
                t = op.mem.disp & 0xffffffff
                if not img.sec(t):
                    return []
                # bound by preceding `cmp reg, N` if we can find it, else scan while valid
                limit = 1024
                bnd = cmp_bound.get(fa)
                if bnd and 0 < i.address - bnd[0] < 64:
                    limit = bnd[1]
                n = 0
                tg = []
                while n < limit:
                    v = img.u32(t + 4 * n)
                    if v is None or not img.in_text(v):
                        break
                    tg.append(v)
                    n += 1
                return t, tg
        return None

    def walk(fa):
        stack = [fa]
        seen_blocks = 0
        while stack:
            a = stack.pop()
            if a in insns:
                continue
            seen_blocks += 1
            func_blocks[fa].add(a)
            while True:
                if a in insns or not img.in_text(a):
                    break
                i = decode(a)
                if i is None:
                    insns[a] = (1, '(bad)', '', 'bad')
                    owner[a] = fa
                    break
                m = i.mnemonic
                kind = ''
                nxt = a + i.size
                if m == 'cmp' and i.operands[1].type == X.X86_OP_IMM:
                    prev_cmp[fa] = (nxt, (i.operands[1].imm & 0xffffffff) + 1)
                elif m in ('ja', 'jae') and prev_cmp.get(fa, (0,))[0] == a:
                    n_ = prev_cmp[fa][1] - (1 if m == 'jae' else 0)
                    cmp_bound[fa] = (a, n_ + (0 if m == 'ja' else 0))
                if m == 'call':
                    op = i.operands[0]
                    if op.type == X.X86_OP_IMM:
                        kind = 'call'
                        add_func(op.imm, 'call'); xrefs.add((a, op.imm, 'call'))
                    else:
                        kind = 'icall'
                        t = mem_abs_target(i)
                        if t is not None:
                            xrefs.add((a, t, 'data'))
                elif m == 'jmp':
                    op = i.operands[0]
                    if op.type == X.X86_OP_IMM:
                        kind = 'jmp'
                        xrefs.add((a, op.imm, 'jmp'))
                        if i.size == 5 and not img.in_text(op.imm) is False and False:
                            pass
                        stack.append(op.imm)
                    else:
                        kind = 'ijmp'
                        t = mem_abs_target(i)
                        if t is not None and t in img.iat and a not in thunks:
                            thunks[a] = t
                        r = scan_jtable(i, fa)
                        if r:
                            tbl, tg = r
                            jtables.append((a, tbl, len(tg)))
                            for v in tg:
                                xrefs.add((a, v, 'jtab')); stack.append(v)
                elif m in JCC:
                    kind = 'jcc'
                    op = i.operands[0]
                    if op.type == X.X86_OP_IMM:
                        xrefs.add((a, op.imm, 'jcc')); stack.append(op.imm)
                elif m in ('ret', 'retn', 'retf', 'iret', 'hlt', 'ud2', 'int3'):
                    kind = 'ret' if m.startswith('ret') or m == 'iret' else 'halt'
                ops = i.op_str
                insns[a] = (i.size, m, ops, kind)
                owner[a] = fa
                # data refs from immediates / absolute mem to code or data
                for op in i.operands:
                    if op.type == X.X86_OP_IMM and m not in ('call', 'jmp') and m not in JCC:
                        v = op.imm & 0xffffffff
                        if img.sec(v):
                            xrefs.add((a, v, 'ptr'))
                    elif op.type == X.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0:
                        v = op.mem.disp & 0xffffffff
                        if img.sec(v):
                            xrefs.add((a, v, 'data'))
                if kind in ('ret', 'halt', 'jmp', 'ijmp'):
                    break
                a = nxt

    # --- seeds --------------------------------------------------------------
    add_func(img.entry, 'entry')
    while fq:
        walk(fq.popleft())

    # --- second pass: code pointers in data / immediates (callbacks, vtables, wndprocs) ---
    def ptr_candidates():
        c = set()
        # dwords in non-code sections
        for va, vs, data, name, fl in img.secs:
            if fl & 0x20000000:
                continue
            for o in range(0, vs - 3, 4):
                v = struct.unpack_from('<I', data, o)[0]
                if img.in_text(v):
                    c.add(v)
        # `ptr` xrefs from code (push offset f / mov [x], offset f)
        for s, d, t in xrefs:
            if t == 'ptr' and img.in_text(d):
                c.add(d)
        return c

    def looks_like_func(a):
        if a in insns:
            return a in func_src or True
        b = img.read(a, 3)
        if len(b) < 3:
            return False
        # common prologues: push ebp / mov ebp,esp ; push reg ; sub esp ; mov reg,[esp+..] ; xor
        return b[0] in (0x55, 0x53, 0x56, 0x57, 0x83, 0x81, 0x8b, 0x33, 0x6a, 0x68, 0xa1, 0xb8, 0x31, 0x51, 0x52, 0xc3, 0xc2, 0x64, 0x8d, 0x0f, 0x2b, 0x85, 0x80, 0x66, 0xd9, 0xdd, 0xdb, 0xe9, 0xeb, 0xff)

    def ptr_pass():
        for rnd in range(4):
            cand = [a for a in ptr_candidates() if a not in func_src and looks_like_func(a)]
            if not cand:
                break
            for a in sorted(cand):
                add_func(a, 'ptr')
            while fq:
                walk(fq.popleft())
    ptr_pass()

    # --- entries referenced as jmp targets outside the function (tail calls) ---
    # skipped: jmp targets stay in their owner's block set; funcs are call/ptr roots only.

    # --- thunks: `jmp [IAT]` at function starts ---
    for a, iat in list(thunks.items()):
        add_func(a, 'thunk')
    while fq:
        walk(fq.popleft())

    # --- gap-driven seeding: unreferenced functions between known code -------
    import re
    PAD = re.compile(r'^(lea (\w+), \[\2(\s*\+\s*0)?\]|mov (\w+), \4|nop.*|int3|xchg (\w+), \5)$')

    def table_ranges():
        r = []
        for _, tbl, n in jtables:
            r.append((tbl, tbl + 4 * n))
        return r

    def is_pad(a):
        i = decode(a)
        if i is None:
            return 0
        if i.mnemonic in ('nop', 'int3') or PAD.match(f'{i.mnemonic} {i.op_str}'):
            return i.size
        if i.mnemonic == 'add' and i.op_str == 'byte ptr [eax], al':
            return i.size
        return 0

    BADM = ('in', 'out', 'hlt', 'int', 'into', 'insb', 'insd', 'outsb', 'outsd', 'cli', 'sti', 'iretd',
            'lcall', 'ljmp', 'arpl', 'aaa', 'aas', 'daa', 'das', 'bound', 'les', 'lds', 'salc', 'enter')

    def trial(a0):
        """Explore all local control flow from a0 (not calls); True only if every path decodes cleanly."""
        work = [a0]; seen = set(); n = 0
        while work:
            a = work.pop()
            while True:
                if a in seen or a in insns:
                    break
                if not img.in_text(a) or n > 6000:
                    return False
                i = decode(a)
                if i is None or i.mnemonic in BADM or (i.mnemonic == 'add' and i.op_str == 'byte ptr [eax], al'):
                    return False
                seen.add(a); n += 1
                m = i.mnemonic
                if m in ('jmp', 'call') or m in JCC:
                    op = i.operands[0]
                    if op.type == X.X86_OP_IMM:
                        if not img.in_text(op.imm):
                            return False
                        if m != 'call':
                            work.append(op.imm)
                if m in ('ret', 'retn', 'jmp'):
                    break
                a += i.size
        return n > 0

    def compute_gaps():
        t0, t1 = img.text
        tr = sorted(table_ranges())
        cov = bytearray(t1 - t0)
        for a, v in insns.items():
            cov[a - t0:a - t0 + v[0]] = b'\1' * v[0]
        for s_, e_ in tr:
            for k in range(max(s_, t0), min(e_, t1)):
                cov[k - t0] = 1
        gs = []
        a = t0
        while a < t1:
            if cov[a - t0]:
                a += 1; continue
            s_ = a
            while a < t1 and not cov[a - t0]:
                a += 1
            gs.append((s_, a))
        return gs

    for rnd in range(30):
        changed = 0
        for s_, e_ in compute_gaps():
            a = s_
            while a < e_:
                p = is_pad(a)
                if p:
                    a += p; continue
                # embedded dword table (code pointers)? skip as data
                v = img.u32(a)
                if v is not None and img.in_text(v) and a % 4 == 0:
                    k = 0
                    while img.u32(a + 4 * k) is not None and img.in_text(img.u32(a + 4 * k)) and a + 4 * k < e_:
                        k += 1
                    if k >= 2:
                        jtables.append((0, a, k))
                        for kk in range(k):
                            add_func(img.u32(a + 4 * kk), 'tbl') if False else None
                        a += 4 * k; continue
                if trial(a):
                    add_func(a, 'gap'); changed += 1
                    while fq:
                        walk(fq.popleft())
                    # advance past what we just decoded
                    while a < e_ and a in insns:
                        a += insns[a][0]
                    if a < e_ and a not in insns:
                        pass
                else:
                    a += 1
        if not changed:
            break

    ptr_pass()                      # pointers to code that the gap pass uncovered (e.g. ILT jmp slots)
    t0, t1 = img.text
    covered = sum(v[0] for v in insns.values())
    total = t1 - t0
    real_gaps = []
    for s_, e_ in compute_gaps():
        if any(x not in (0x90, 0xcc, 0x00) for x in img.read(s_, e_ - s_)):
            real_gaps.append((s_, e_))

    # --- write db -----------------------------------------------------------
    import os
    if os.path.exists(out):
        os.remove(out)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    db = sqlite3.connect(out)
    c = db.cursor()
    c.executescript('''
    create table insns(addr integer primary key, size int, mnem text, ops text, func int, kind text);
    create table funcs(addr integer primary key, size int, nblocks int, ninsns int, source text, name text);
    create table xrefs(src int, dst int, type text);
    create table thunks(addr integer primary key, iat int, dll text, name text);
    create table jtables(jmp_addr int, tbl int, count int);
    create table gaps(start int, end int, size int);
    create table meta(k text primary key, v text);
    create index xd on xrefs(dst); create index xs on xrefs(src); create index inf on insns(func);
    ''')
    c.executemany('insert into insns values(?,?,?,?,?,?)',
                  [(a, v[0], v[1], v[2], owner[a], v[3]) for a, v in insns.items()])
    fstat = collections.defaultdict(lambda: [0, 0])  # (insns, bytes) by owner
    for a, v in insns.items():
        f = fstat[owner[a]]; f[0] += 1; f[1] += v[0]
    c.executemany('insert into funcs values(?,?,?,?,?,?)',
                  [(f, fstat[f][1], len(func_blocks[f]), fstat[f][0], func_src[f],
                    (img.iat[thunks[f]][1] if f in thunks else None)) for f in func_src if f in insns])
    c.executemany('insert into xrefs values(?,?,?)', sorted(xrefs))
    c.executemany('insert into thunks values(?,?,?,?)',
                  [(a, t, img.iat[t][0], img.iat[t][1]) for a, t in thunks.items()])
    c.executemany('insert into jtables values(?,?,?)', jtables)
    c.executemany('insert into gaps values(?,?,?)', [(s, e, e - s) for s, e in real_gaps])
    meta = dict(base=hex(img.base), entry=hex(img.entry), text=f'{t0:#x}-{t1:#x}',
                covered_bytes=covered, text_bytes=total)
    c.executemany('insert into meta values(?,?)', [(k, str(v)) for k, v in meta.items()])
    db.commit()

    srcs = collections.Counter(func_src.values())
    print(f'insns {len(insns)}  funcs {len(func_src)} {dict(srcs)}  thunks {len(thunks)}  jtables {len(jtables)}')
    print(f'.text coverage {covered}/{total} ({100*covered/total:.1f}%)  non-padding gaps {len(real_gaps)} '
          f'({sum(e-s for s,e in real_gaps)} bytes)')
    for s, e in sorted(real_gaps, key=lambda g: g[0] - g[1])[:10]:
        print(f'  gap {s:#x}-{e:#x} ({e-s} B)')


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
