# Dump all JIT code under the original SMB source lines.
#
#   bin\pnes_dump.exe smb.nes --blockmap exp\smbdump\bm.txt --graphs <frames> exp\smbdump\graphs
#   python exp\smbdump.py
#
# Inputs : smb.asm, smb.nes, exp\smbdump\bm.txt (+ .il, written by stats.c /
#          jit_build_x64.c), bin\pnes_dump.map (link /MAP, names the C helpers the JIT calls).
# Outputs: exp\smbdump\smb_jit.asm  smb.asm with the host code of every guest instruction under it
#          exp\smbdump\blocks.txt   every block linear, guest source interleaved
#          exp\smbdump\labels.txt   label -> address (from smb.asm aligned against the ROM)
import bisect, collections, json, os, re, sys
import capstone
from capstone import x86

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.join(here, '..')
out_dir = os.path.join(here, 'smbdump')
ASM = os.path.join(root, 'smb.asm')
ROM = os.path.join(root, 'smb.nes')
BM = os.path.join(out_dir, 'bm.txt')
MAP = os.path.join(root, 'bin', 'pnes_dump.map')

OPS = re.findall(r'^\s*(op_\w+)', open(os.path.join(root, 'libpnes', 'jit_private.h')).read().split('il_op_t;')[0], re.M)
OPCODES = json.load(open(os.path.join(root, 'libpnes', 'gen', 'opcodes.json')))
OPLEN = {'NONE': 1, 'ACC': 1, 'IMM': 2, 'ZPG': 2, 'ZPG_X': 2, 'ZPG_Y': 2, 'IND_X': 2, 'IND_Y': 2, 'REL': 2,
         'ABS': 3, 'ABS_X': 3, 'ABS_Y': 3, 'IND': 3, 'JMP': 3}

#
# smb.asm: walk it from .org $8000, instruction sizes from the opcode in the ROM (so no need to
# know x816's zero page / absolute choices), .db / .dw sizes from the item count.
#
rom = open(ROM, 'rb').read()[16:16 + 0x8000]

def strip_comment(s):
    q = False
    for i, ch in enumerate(s):
        if ch == '"':
            q = not q
        elif ch == ';' and not q:
            return s[:i]
    return s

def split_items(s):
    items, cur, q = [], '', False
    for ch in s:
        if ch == '"':
            q = not q
        if ch == ',' and not q:
            items.append(cur.strip()); cur = ''
        else:
            cur += ch
    if cur.strip():
        items.append(cur.strip())
    return items

def parse_num(s):
    s = s.strip()
    try:
        if s.startswith('$'): return int(s[1:], 16)
        if s.startswith('%'): return int(s[1:], 2)
        return int(s)
    except ValueError:
        return None

src = open(ASM, encoding='latin-1').read().split('\n')
src = [l.rstrip('\r') for l in src]
line_addr = {}      # source line index -> guest address (instructions only)
addr_line = {}      # guest address -> source line index
labels = {}         # name -> address
addr_labels = collections.defaultdict(list)
ram_names = collections.defaultdict(list)
pc = None
mismatch = 0
for i, l in enumerate(src):
    s = strip_comment(l)
    if pc is None:
        m = re.match(r'^([A-Za-z_]\w*)\s*=\s*(\S+)\s*$', s)
        if m and parse_num(m.group(2)) is not None:
            ram_names[parse_num(m.group(2))].append(m.group(1))
        m = re.match(r'^\s*\.org\s+\$([0-9a-fA-F]+)', s)
        if m:
            pc = int(m.group(1), 16)
        continue
    m = re.match(r'^([A-Za-z_]\w*):(.*)$', s)
    if m:
        labels[m.group(1)] = pc
        addr_labels[pc].append(m.group(1))
        s = m.group(2)
    s = s.strip()
    if not s:
        continue
    m = re.match(r'^\.(db|dw)\s+(.*)$', s, re.I)
    if m:
        n = 0
        for it in split_items(m.group(2)):
            n += (len(it) - 2) if it.startswith('"') else 1
        pc += n * (2 if m.group(1).lower() == 'dw' else 1)
        continue
    m = re.match(r'^([a-zA-Z]{3})\b', s)
    if not m:
        print('?? line %d: %s' % (i + 1, l)); continue
    op = OPCODES[rom[pc - 0x8000]]
    if op['mnem'].upper() != m.group(1).upper():
        mismatch += 1
        if mismatch < 10:
            print('mnemonic mismatch line %d $%04X: %s vs rom %s' % (i + 1, pc, s, op['mnem']))
    line_addr[i] = pc
    addr_line[pc] = i
    pc += OPLEN[op['operand']]
print('smb.asm: %d labels, %d instructions, end pc $%X, %d mismatches' % (len(labels), len(line_addr), pc, mismatch))
assert pc == 0x10000 and mismatch == 0, 'smb.asm does not line up with the ROM'
with open(os.path.join(out_dir, 'labels.txt'), 'w') as f:
    for n, a in sorted(labels.items(), key=lambda x: x[1]):
        f.write('%04X %s\n' % (a, n))

label_addrs = sorted(addr_labels)
def guest_label(a):
    if a in addr_labels:
        return addr_labels[a][0]
    i = bisect.bisect_right(label_addrs, a) - 1
    return '%s+%d' % (addr_labels[label_addrs[i]][0], a - label_addrs[i]) if i >= 0 else ''

def ram_name(a):
    if a in ram_names:
        return ram_names[a][0]
    for d in range(1, 8):
        if a - d in ram_names:
            return '%s+%d' % (ram_names[a - d][0], d)
    return ''

#
# pnes state fields and image base from the .il header, C symbols from the map.
#
image_base = 0
fields = []
il_lines = []
for l in open(BM + '.il'):
    p = l.split()
    if p[0] == 'IMAGEBASE':
        image_base = int(p[1], 16)
    elif p[0] == 'FIELD':
        fields.append((int(p[2], 16), int(p[3], 16), p[1]))
    else:
        il_lines.append(p)
fields.sort()
field_offs = [f[0] for f in fields]
F = {f[2]: f for f in fields}

def field_name(disp, indexed):
    i = bisect.bisect_right(field_offs, disp) - 1
    if i < 0:
        return None
    off, size, name = fields[i]
    d = disp - off
    if name == 'ram' and d < size:
        g = d
        if indexed == x86.X86_REG_R14:
            return 'stack $%04X+SP' % g
        n = 'stack' if 0x100 <= g < 0x200 and g not in ram_names else ram_name(g)
        return '$%04X%s%s' % (g, ' ' + n if n else '', ' +idx' if indexed else '')
    if name == 'jit_entry' and not indexed:
        return 'jit_entry[$%04X]' % (d // 8)
    if d < size:
        return name + ('+%X' % d if d else '')
    return None

syms = []
preferred = 0x140000000
for l in open(MAP):
    m = re.match(r'^\s*\w{4}:\w{8}\s+(\S+)\s+([0-9a-f]{16})\s', l)
    if m:
        va = int(m.group(2), 16)
        if va >= preferred:
            syms.append((va - preferred + image_base, m.group(1)))
syms.sort()
sym_addrs = [s[0] for s in syms]

def c_symbol(a):
    i = bisect.bisect_right(sym_addrs, a) - 1
    if i < 0 or a - sym_addrs[i] > 0x10000:
        return None
    return syms[i][1] + ('+%X' % (a - sym_addrs[i]) if a != sym_addrs[i] else '')

#
# Blocks: bm.txt and bm.txt.il are written one line per block in the same order.
#
Block = collections.namedtuple('Block', 'idx host end entry guest bank code ils')
blocks = []
bm_lines = [l.split() for l in open(BM) if len(l.split()) == 5]
assert len(bm_lines) == len(il_lines), 'block map and il dump out of step'
for n, (b, il) in enumerate(zip(bm_lines, il_lines)):
    host = int(b[0], 16)
    assert int(il[0], 16) == host
    ils = []
    for t in il[2:]:
        off, a, ctx, op = t.split(':')
        ils.append((int(off, 16), int(a, 16), int(ctx, 16), int(op)))
    blocks.append(Block(n, host, int(b[1], 16), int(b[2], 16), int(b[3], 16), int(il[1], 16), bytes.fromhex(b[4]), ils))
by_host = sorted(blocks, key=lambda b: b.host)
host_starts = [b.host for b in by_host]

def block_at(a):
    i = bisect.bisect_right(host_starts, a) - 1
    if i >= 0 and a < by_host[i].end:
        return by_host[i]
    return None

def bname(b):
    return 'blk%d $%04X' % (b.idx, b.guest)

def target_name(a):
    b = block_at(a)
    if b:
        off = a - b.host
        if a == b.entry:
            return '%s entry' % bname(b)
        for o, g, ctx, op in b.ils:
            if o == off:
                return '%s+%X ($%04X %s)' % (bname(b), off, g, guest_label(g))
        return '%s+%X' % (bname(b), off)
    return c_symbol(a)

md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
md.detail = True

def disasm(b):
    res = []
    for ins in md.disasm(b.code, b.host):
        text = '%-7s %s' % (ins.mnemonic, ins.op_str)
        notes = []
        for o in ins.operands:
            if o.type == x86.X86_OP_MEM and o.mem.base == x86.X86_REG_RDI:
                n = field_name(o.mem.disp, o.mem.index)
                if n:
                    notes.append(n)
            elif o.type == x86.X86_OP_IMM:
                v = o.imm & 0xFFFFFFFFFFFFFFFF
                if ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL):
                    n = target_name(v)
                    if n:
                        notes.append('-> ' + n)
                elif v > 0xFFFFFFFF:
                    n = target_name(v)
                    if n:
                        notes.append(n)
        if notes:
            text = '%-44s ; %s' % (text, ', '.join(notes))
        res.append((ins.address - b.host, ins.size, text))
    return res

#
# Bucket each block's host instructions under its IL instructions, then group consecutive IL
# instructions of the same guest instruction (and inline copy).
#
Chunk = collections.namedtuple('Chunk', 'block guest ctx ops insns nbytes')
chunks_at = collections.defaultdict(list)   # guest address -> [Chunk]
block_chunks = {}
block_pre = {}
for b in blocks:
    groups = []     # [guest, ctx, il ops, insns, bytes]
    il_group = []   # IL index -> group index
    for o, g, ctx, op in b.ils:
        if not groups or (groups[-1][0], groups[-1][1]) != (g, ctx):
            groups.append([g, ctx, [], [], 0])
        groups[-1][2].append(OPS[op][3:])
        il_group.append(len(groups) - 1)
    offs = [x[0] for x in b.ils]
    pre = []
    for o, sz, t in disasm(b):
        i = bisect.bisect_right(offs, o) - 1
        if i < 0:
            pre.append((o, t)); continue
        grp = groups[il_group[i]]
        grp[3].append((o, t)); grp[4] += sz
    cl = []
    for g, ctx, ops, insns, nb in groups:
        c = Chunk(b, g, ctx, ops, insns, nb)
        cl.append(c)
        chunks_at[g].append(c)
    block_chunks[b.idx] = cl
    block_pre[b.idx] = pre

def chunk_header(c):
    return '[%s%s] %d ins %d bytes  il: %s' % (bname(c.block), ' inl%d' % c.ctx if c.ctx else '',
                                               len(c.insns), c.nbytes, ' '.join(c.ops))

def block_header(b):
    return '==== %s (%s) bank %d host %016X size %X entry +%X' % (bname(b), guest_label(b.guest), b.bank,
                                                                   b.host, len(b.code), b.entry - b.host)

#
# smb_jit.asm
#
starts_at = collections.defaultdict(list)
for b in blocks:
    starts_at[b.guest].append(b)
with open(os.path.join(out_dir, 'smb_jit.asm'), 'w', encoding='latin-1') as f:
    for i, l in enumerate(src):
        f.write(l + '\n')
        a = line_addr.get(i)
        if a is None:
            continue
        for b in starts_at.get(a, []):
            f.write(';|  %s\n' % block_header(b))
            for o, t in block_pre[b.idx]:
                f.write(';|      %4X  %s\n' % (o, t))
        for c in chunks_at.get(a, []):
            f.write(';|  %s\n' % chunk_header(c))
            for o, t in c.insns:
                f.write(';|      %4X  %s\n' % (o, t))

#
# blocks.txt
#
with open(os.path.join(out_dir, 'blocks.txt'), 'w', encoding='latin-1') as f:
    for b in sorted(blocks, key=lambda b: (b.guest, b.idx)):
        f.write('\n' + block_header(b) + '\n')
        for o, t in block_pre[b.idx]:
            f.write('          %4X  %s\n' % (o, t))
        for c in block_chunks[b.idx]:
            li = addr_line.get(c.guest)
            for n in addr_labels.get(c.guest, []):
                f.write('%s:\n' % n)
            s = src[li].strip() if li is not None else '?'
            s = re.sub(r'^[A-Za-z_]\w*:\s*', '', s)
            f.write('  $%04X%s  %s\n' % (c.guest, ' inl%d' % c.ctx if c.ctx else '', s))
            f.write('          il: %s\n' % ' '.join(c.ops))
            for o, t in c.insns:
                f.write('          %4X  %s\n' % (o, t))

total = sum(len(b.code) for b in blocks)
print('%d blocks, %d host bytes, %d guest instructions with code' % (len(blocks), total, len(chunks_at)))
