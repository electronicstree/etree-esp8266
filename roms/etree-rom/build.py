"""Builds etree-rom.bin (64 KB), our own ESP8266 ROM: python -X utf8 build.py
Every ROM function has a fixed address (symbols.txt, from the linker script of the SDK). At each address there is a
jump; the code itself is packed into the gaps between the addresses."""
import glob, math, os, re, subprocess, sys
D = os.path.dirname(os.path.abspath(__file__)); B = D + '/build'
os.makedirs(B, exist_ok=True)
# the compiler of the ESP8266 Arduino core 3.1.2 (gcc 10.3); XTENSA_BIN = its bin folder
T = (os.environ.get('XTENSA_BIN') or glob.glob(D + '/../run/core/data/packages/esp8266/tools/xtensa-lx106-elf-gcc/*/bin')[0]) + '/xtensa-lx106-elf-'
def run(*a):
    r = subprocess.run([str(x) for x in a], capture_output=True, text=True)
    if r.stderr.strip(): print(r.stderr[:3000])
    if r.returncode: sys.exit(f'FAILED: {a[0]}')
    return r.stdout
SYM = {}
for l in open(D + '/symbols.txt'):
    n, a = l.split(); SYM[n] = int(a, 16)
CODE = {n: a for n, a in SYM.items() if a >> 16 == 0x4000}

# ---- tables: AES (FIPS 197), MD5 (RFC 1321), list of the radio functions ----
def xt(x): return (x << 1 ^ (0x11b if x & 128 else 0)) & 255
def mul(a, b):
    r = 0
    while b: r ^= a if b & 1 else 0; a = xt(a); b >>= 1
    return r
S = []
for i in range(256):
    v = next((x for x in range(256) if mul(i, x) == 1), 0); r = 0x63
    for k in range(5): r ^= (v << k | v >> (8 - k)) & 255
    S.append(r)
I = [S.index(i) for i in range(256)]
w = lambda *b: b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3]
Te0 = [w(xt(s), s, s, xt(s) ^ s) for s in S]
Td0 = [w(mul(s, 14), mul(s, 9), mul(s, 13), mul(s, 11)) for s in I]
rc = [1]
while len(rc) < 10: rc.append(xt(rc[-1]))
MD5 = [int(abs(math.sin(i + 1)) * 2**32) for i in range(64)]
RADIO = open(D + '/radio.txt').read().split()
arr = lambda t, name, sec, v: (f'__attribute__((section("{sec}"), used)) ' if sec else '') + f'{t} {name}[] = {{ {", ".join(str(x) + "u" if isinstance(x, int) else x for x in v)} }};\n'
open(B + '/tables.c', 'w').write('typedef unsigned int u32; typedef unsigned char u8;\n'
    + arr('const u32', 'Te0', '.fix.ccf0', Te0) + arr('const u8', 'rcons', '.fix.d0f0', rc + [0] * 6)
    + arr('const u32', 'Td0', '.fix.d100', Td0) + arr('const u8', 'Td4s', '.fix.d500', I)
    + arr('const u32', 'md5_k', '', MD5) + arr('u32', 'phy_table', '', [hex(SYM.get(n, 0)) for n in RADIO]))

# ---- compile ----
CF = '-Os -mlongcalls -mtext-section-literals -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -ffunction-sections -fno-jump-tables -Wall -Wno-unused-parameter'.replace('-mlongcalls', '-mno-longcalls').split()
objs = []
for f in ('start.S', 'rom.c', 'crypto.c', 'build/tables.c'):
    o = f'{B}/{os.path.basename(f)}.o'; run(T + 'gcc', *CF, '-c', f'{D}/{f}', '-o', o); objs.append(o)
GCC = {'lib1funcs': 'umulsidi3 udivsi3 divsi3 umodsi3 ashldi3 lshrdi3', 'ieee754-sf': 'addsubsf3 mulsf3 fixunssfsi floatsisf',
       'ieee754-df': 'addsubdf3 muldf3 divdf3 fixdfsi fixunsdfsi truncdfsf2 extendsfdf2 floatsidf'}
# lib1funcs.S includes the two other files; a division by zero must stop at 0x4000dce5 (the Arduino core looks there)
for f in ('lib1funcs.S', 'ieee754-sf.S', 'ieee754-df.S'):
    src = open(f'{D}/gcc/{f}').read()
    src = re.sub(r'(?m)^\till\b.*$', '\tj\t0x4000dce5', src)
    open(f'{B}/{f}', 'w').write(re.sub(r'(?m)^(\t\.align\t4)$', r'\t.literal_position\n\1', src))
for g in ' '.join(GCC.values()).split():
    o = f'{B}/gcc_{g}.o'
    run(T + 'gcc', '-mno-longcalls', '-mtext-section-literals', f'-I{D}/gcc', f'-DL_{g}', '-c', B + '/lib1funcs.S', '-o', o)
    run(T + 'objcopy', '--rename-section', f'.text=.text.gcc_{g}', o); objs.append(o)

# ---- which functions exist ----
have = set()
for o in objs:
    for l in run(T + 'nm', o).splitlines():
        p = l.split()
        if len(p) == 3 and p[1] == 'T': have.add(p[2])
alias = {'_ResetVector': 'rom_start', '_ResetHandler': 'rom_start', '_start': 'rom_start', 'main': 'rom_main',
         'ets_post_rom': 'ets_post', 'xthal_get_interrupt': 'xthal_get_intread', 'xthal_window_spill_nw': 'xthal_spill_registers_into_stack_nw',
         'xthal_window_spill': 'xthal_spill_registers_into_stack_nw'}
at = {}
for n, a in CODE.items():
    impl = alias.get(n, n)
    if impl not in have and (n.startswith('rom_') or n in RADIO): impl = 'rom_radio_none'
    if impl in have or a not in at: at[a] = (n, impl if impl in have else None)
stub = ''
for a, (n, impl) in sorted(at.items()):
    stub += f'.section .at.{a:08x}, "ax"\n' + (f'j {impl}\n' if impl else 'call0 rom_missing\n')
stub += '.section .at.4000dce4, "ax"\n.byte 0, 0, 0, 0\n'
open(B + '/stubs.S', 'w').write(stub); run(T + 'gcc', '-c', B + '/stubs.S', '-o', B + '/stubs.o')

# ---- pack the code into the gaps ----
items = []
for o in objs:
    for l in run(T + 'objdump', '-h', o).splitlines():
        m = re.match(r'\s*\d+ (\.text\.\S+)\s+([0-9a-f]+)', l)
        if m and int(m[2], 16): items.append((int(m[2], 16), m[1], o))
fixed = sorted([(a, a + 3) for a in at] + [(0x4000dce4, 0x4000dce8)] + [(0x40000000 + v, 0x40000000 + v + 16) for v in (0x10, 0x20, 0x30, 0x50, 0x70)])
DATA_AT = 0x4000e400
gaps = []; end = 0x40000080
for a, e in fixed + [(DATA_AT, DATA_AT)]:
    if a < 0x40000080: continue
    s = (end + 3) & ~3
    if a - s >= 8: gaps.append([s, a])
    end = max(end, e)
place = []
for size, sec, o in sorted(items, reverse=True):
    best = min((g for g in gaps if g[1] - g[0] >= size), key=lambda g: g[1] - g[0], default=None)
    if not best: sys.exit(f'no room for {sec} ({size} bytes)')
    place.append((best[0], sec, o)); best[0] = (best[0] + size + 3) & ~3
sec = [(0x40000000 + v, f'KEEP(*(.vec.{v:x}))') for v in (0x10, 0x20, 0x30, 0x50, 0x70)] + [(a, f'KEEP(*(.at.{a:08x}))') for a in list(at) + [0x4000dce4]]
sec += [(a, f'KEEP("{os.path.basename(o)}"({s}))') for a, s, o in place]
fix = sorted({int(m, 16) for o in objs for m in re.findall(r'\.fix\.([0-9a-f]{4})', run(T + 'objdump', '-h', o))})
ld = 'ENTRY(rom_start)\nSECTIONS {\n  .rom 0x40000000 : {\n' + ''.join(f'    . = {a - 0x40000000:#x}; {t}\n' for a, t in sorted(sec)) + '  }\n'
low = [f for f in fix if f >= 0xccf0]
ld += f'  .data 0x3fffc300 : AT({DATA_AT:#x}) {{ _data_start = .;\n    *(.data* .rodata*)\n'
for f in fix: ld += f'    . = {f - 0xc300:#x}; KEEP(*(.fix.{f:x}))\n'
ld += '    . = ALIGN(4); _data_end = .; }\n  _data_load = LOADADDR(.data);\n'
ld += '  .bss 0x3fffd880 (NOLOAD) : { _bss_start = .; *(.bss* COMMON) . = ALIGN(4); _bss_end = .; }\n'
ld += '  ASSERT(_bss_end <= 0x3fffdcb0, "too many variables")\n  /DISCARD/ : { *(.xt.* .xtensa.* .comment .literal .text) }\n}\n'
open(B + '/rom.ld', 'w').write(ld)
os.chdir(B)
run(T + 'gcc', '-nostdlib', '-nostartfiles', '-Wl,--no-relax', '-Wl,--no-check-sections', '-T', 'rom.ld', 'stubs.o', *[os.path.basename(o) for o in objs], '-o', 'rom.elf')
run(T + 'objcopy', '-O', 'binary', '-j', '.rom', 'rom.elf', 'code.bin'); run(T + 'objcopy', '-O', 'binary', '-j', '.data', 'rom.elf', 'data.bin')
c, d = open('code.bin', 'rb').read(), open('data.bin', 'rb').read()
assert len(c) <= DATA_AT & 0xffff and (DATA_AT & 0xffff) + len(d) <= 65536, (hex(len(c)), len(d))
rom = c.ljust(DATA_AT & 0xffff, b'\0') + d
open(D + '/etree-rom.bin', 'wb').write(rom.ljust(65536, b'\0'))
miss = [n for a, (n, i) in sorted(at.items()) if not i]
print(f'etree-rom.bin: code {sum(i[0] for i in items)} bytes, data {len(d)}, {len(at) - len(miss)} of {len(at)} functions; not made: {len(miss)}')
if '-v' in sys.argv: print(' '.join(miss))
