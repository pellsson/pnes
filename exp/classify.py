# classify.py <blockmap> <prof>: samples and static counts per host instruction class, all JIT blocks.
import os, re, subprocess, sys, collections
bm, prof = sys.argv[1], sys.argv[2]
here = os.path.dirname(os.path.abspath(__file__))
yasm = os.path.join(here, '..', 'build', 'tools', 'yasm-1.3.0-win64.exe')
dumpbin = r'C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\dumpbin.exe'
blocks = {}
for line in open(bm):
    p = line.split()
    if len(p) == 5: blocks[p[3]] = bytes.fromhex(p[4])
counts = collections.defaultdict(collections.Counter); total = 0
for line in open(prof):
    if line.startswith('samples:'): total = int(line.split()[1].rstrip(','))
    if line.startswith('R '):
        _, a, off, c = line.split(); counts[a][int(off)] += int(c)
asm = os.path.join(here, 'all.asm')
with open(asm, 'w') as f:
    f.write('bits 64\nsection .text\n')
    for a, code in blocks.items():
        f.write('blk_%s:\n' % a)
        for i in range(0, len(code), 16): f.write('  db ' + ','.join('0x%02X' % b for b in code[i:i+16]) + '\n')
subprocess.check_call([yasm, '-p', 'nasm', '-f', 'win64', '-m', 'amd64', asm, '-o', asm[:-3] + 'obj'])
dis = subprocess.check_output([dumpbin, '-nologo', '-disasm:nobytes', asm[:-3] + 'obj']).decode()
def cls(ins):
    m = ins.split()[0]
    if re.match(r'set\w+\s+byte ptr \[rdi(\+[0-9A-F]h)?\]$', ins): return 'flag store (setcc [rdi+f])'
    if ins.startswith('mov         dl,byte ptr [rdi]') : return 'flag load C (mov dl,[rdi])'
    if ins.startswith('shl         dl,8'): return 'flag load C (shl dl,8)'
    if m in ('clc', 'stc', 'cmc'): return 'clc/stc/cmc'
    if re.match(r'lea\s+ebp,', ins) or re.match(r'sub\s+ebp,', ins): return 'cycle budget (ebp)'
    if m == 'jle': return 'jle (budget)'
    if re.match(r'and\s+ecx,7FFh', ins): return 'ram mirror mask'
    if re.match(r'lea\s+rcx,', ins): return 'addr lea rcx'
    if m in ('call',) or 'rsp' in ins or 'r11' in ins: return 'io call glue'
    if re.match(r'(dec|inc)\s+r14b', ins) or '+0000000000000140h]' in ins: return 'stack'
    if m.startswith('j') or m.startswith('cmov'): return 'branch/jmp'
    return 'other: ' + m
start = 0; base = 0; cur = None
samp = collections.Counter(); stat = collections.Counter(); hot = collections.Counter()
for l in dis.splitlines():
    m = re.match(r'(blk_[0-9A-F]+):', l)
    if m: cur = m.group(1)[4:]; continue
    m = re.match(r'\s+([0-9A-F]{16}): (.*)', l)
    if not m or cur is None: continue
    off = int(m.group(1), 16)
    if cur not in hot: hot[cur] = off
    c = cls(m.group(2)); stat[c] += 1
    samp[c] += counts[cur].get(off - hot[cur], 0)
js = sum(samp.values())
print('JIT samples %d of %d (%.1f%%)' % (js, total, 100.0*js/total))
print('%-34s %8s %8s' % ('class', '%total', 'static'))
for c, n in samp.most_common(30): print('%-34s %7.2f%% %8d' % (c, 100.0*n/total, stat[c]))
print()
top = []
cur=None; hot={}
for l in dis.splitlines():
    m = re.match(r'(blk_[0-9A-F]+):', l)
    if m: cur = m.group(1)[4:]; continue
    m = re.match(r'\s+([0-9A-F]{16}): (.*)', l)
    if not m or cur is None: continue
    off = int(m.group(1), 16); hot.setdefault(cur, off)
    n = counts[cur].get(off - hot[cur], 0)
    if n: top.append((n, cur, off - hot[cur], m.group(2)))
top.sort(reverse=True)
for n, b, o, i in top[:40]: print('%6.2f%%  %s+%-5d %s' % (100.0*n/total, b, o, i))
print()
# RTS windows: from 'movzx rdx,word ptr [rdi+r14+...141h]' to the next 'jmp qword ptr [rdi+rdx*8'
cur=None; hot={}; inrts=False; rts=0; disp=0; nrts=0; ind=0
for l in dis.splitlines():
    m = re.match(r'(blk_[0-9A-F]+):', l)
    if m: cur = m.group(1)[4:]; inrts=False; continue
    m = re.match(r'\s+([0-9A-F]{16}): (.*)', l)
    if not m or cur is None: continue
    off = int(m.group(1), 16); hot.setdefault(cur, off); ins = m.group(2)
    n = counts[cur].get(off - hot[cur], 0)
    if ins.startswith('movzx       rdx,word ptr [rdi+r14+0000000000000141h]'): inrts=True; nrts+=1
    if inrts: rts += n
    if inrts and ins.startswith('jmp         qword ptr [rdi+rdx*8'): inrts=False
    elif ins.startswith('jmp         qword ptr [rdi+rdx*8'): ind += n
    if ins.startswith('jmp         qword ptr [rdi+8]') or ins.startswith('jmp         qword ptr [rdi+18h]'): disp += n
print('RTS sequences: %.2f%% (%d static)' % (100.0*rts/total, nrts))
print('other jmp [rdi+rdx*8] (JMP ind etc): %.2f%%' % (100.0*ind/total))
print('jmp [rdi+8]/[rdi+18h] block exits: %.2f%%' % (100.0*disp/total))
