import sys, collections, pefile, capstone
pe = pefile.PE(sys.argv[1])
base = pe.OPTIONAL_HEADER.ImageBase
text = [s for s in pe.sections if s.Name.startswith(b'.text')][0]
code = text.get_data()[:text.Misc_VirtualSize]
va0 = base + text.VirtualAddress
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); md.detail = False
cnt = collections.Counter(); n = 0; bad = 0
off = 0
while off < len(code):
    got = False
    for i in md.disasm(code[off:], va0 + off):
        cnt[i.mnemonic] += 1; n += 1; off = i.address - va0 + i.size; got = True
    if off < len(code) and not got or off < len(code):
        # undecodable byte (data/padding) -> skip
        if not got or True:
            bad += 1; off += 1
print("insns", n, "undecodable bytes", bad)
print("imports:")
for e in pe.DIRECTORY_ENTRY_IMPORT:
    print(" ", e.dll.decode(), len(e.imports))
fp = sum(v for k, v in cnt.items() if k.startswith('f'))
print("x87 insns", fp, "SSE/MMX:", sum(v for k, v in cnt.items() if k.startswith(('movq','movd','p','xmm','addp','mulp','cvt','movap'))))
print("top:", cnt.most_common(40))
