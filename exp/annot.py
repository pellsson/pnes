# annot.py <blockmap> <prof> <guest addr hex> [<guest addr> ...]
# Disassembles the blocks (yasm + dumpbin) and prints sample counts per host instruction.
import os, re, subprocess, sys, collections

bm, prof = sys.argv[1], sys.argv[2]
want = [a.upper() for a in sys.argv[3:]]
here = os.path.dirname(os.path.abspath(__file__))
yasm = os.path.join(here, '..', 'build', 'tools', 'yasm-1.3.0-win64.exe')
dumpbin = r'C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\dumpbin.exe'

blocks = {}
for line in open(bm):
    p = line.split()
    if len(p) == 5 and p[3] in want:
        blocks[p[3]] = (int(p[0], 16), int(p[2], 16), bytes.fromhex(p[4]))  # last one wins

counts = collections.defaultdict(lambda: collections.Counter())
total = 0
for line in open(prof):
    if line.startswith('samples:'):
        total = int(line.split()[1].rstrip(','))
    if line.startswith('R '):
        _, a, off, c = line.split()
        counts[a][int(off)] += int(c)

for a in want:
    start, entry, code = blocks[a]
    asm = os.path.join(here, 'tmp_%s.asm' % a)
    obj = asm[:-3] + 'obj'
    with open(asm, 'w') as f:
        f.write('bits 64\nsection .text\nblk:\n')
        for i in range(0, len(code), 16):
            f.write('  db ' + ','.join('0x%02X' % b for b in code[i:i + 16]) + '\n')
    subprocess.check_call([yasm, '-p', 'nasm', '-f', 'win64', '-m', 'amd64', asm, '-o', obj])
    dis = subprocess.check_output([dumpbin, '-nologo', '-disasm:nobytes', obj]).decode()
    c = counts[a]
    print('==== %s  entry +%d  samples %d (%.2f%%)' % (a, entry - start, sum(c.values()), 100.0 * sum(c.values()) / total))
    for l in dis.splitlines():
        m = re.match(r'\s+([0-9A-F]{16}): (.*)', l)
        if not m:
            continue
        off = int(m.group(1), 16)
        n = c.get(off, 0)
        print('%7s %5d  %s' % (('%.2f' % (100.0 * n / total)) if n else '', off, m.group(2)))
