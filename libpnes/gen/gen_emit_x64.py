class opcode:
	def __init__(self, mnem, opc, grp, opr0, opr1, ext=False):
		self.mnem = mnem
		self.opc = opc
		self.grp = grp
		self.opr0 = opr0
		self.opr1 = opr1
		self.ext = ext

table = [
	opcode('add', 0x00, None, 'Eb', 'Gb'),
	opcode('add', 0x02, None, 'Gb', 'Eb'),
	opcode('or',  0x08, None, 'Eb', 'Gb'),
	opcode('or',  0x0A, None, 'Gb', 'Eb'),
	opcode('adc', 0x10, None, 'Eb', 'Gb'),
	opcode('adc', 0x12, None, 'Gb', 'Eb'),
	opcode('sbb', 0x18, None, 'Eb', 'Gb'),
	opcode('sbb', 0x1A, None, 'Gb', 'Eb'),
	opcode('and', 0x20, None, 'Eb', 'Gb'),
	opcode('and', 0x22, None, 'Gb', 'Eb'),
	opcode('xor', 0x30, None, 'Eb', 'Gb'),
	opcode('xor', 0x32, None, 'Gb', 'Eb'),
	opcode('cmp', 0x38, None, 'Eb', 'Gb'),
	opcode('cmp', 0x3A, None, 'Gb', 'Eb'),
	opcode('mov', 0x88, None, 'Eb', 'Gb'),
	opcode('mov', 0x8A, None, 'Gb', 'Eb'),
	opcode('rol', 0xC0, 0, 'Eb', 'Ib'),
	opcode('ror', 0xC0, 1, 'Eb', 'Ib'),
	opcode('rcl', 0xC0, 2, 'Eb', 'Ib'),
	opcode('rcr', 0xC0, 3, 'Eb', 'Ib'),
	opcode('shl', 0xC0, 4, 'Eb', 'Ib'),
	opcode('shr', 0xC0, 5, 'Eb', 'Ib'),
	opcode('sar', 0xC0, 7, 'Eb', 'Ib'),
	opcode('mov', 0xC6, 0, 'Eb', 'Ib'),
	opcode('add', 0x80, 0, 'Eb', 'Ib'),
	opcode('or',  0x80, 1, 'Eb', 'Ib'),
	opcode('adc', 0x80, 2, 'Eb', 'Ib'),
	opcode('sbb', 0x80, 3, 'Eb', 'Ib'),
	opcode('and', 0x80, 4, 'Eb', 'Ib'),
	opcode('sub', 0x80, 5, 'Eb', 'Ib'),
	opcode('xor', 0x80, 6, 'Eb', 'Ib'),
	opcode('cmp', 0x80, 7, 'Eb', 'Ib'),
	opcode('test', 0x84, None, 'Eb', 'Gb'),
	opcode('test', 0xF6, 0, 'Eb', 'Ib'),
	opcode('inc', 0xFE, 0, 'Eb', None),
	opcode('dec', 0xFE, 1, 'Eb', None),
]

Eb_VARIANTS = [ 'r8', 'm8' ]
Ib_VARIANTS = [ 'i8' ]
Gb_VARAINTS = [ 'r8' ]

def variants(s):
	if 'Eb' == s:
		return Eb_VARIANTS
	elif 'Ib' == s:
		return Ib_VARIANTS
	elif 'Gb' == s:
		return Gb_VARAINTS
	elif None == s:
		return ['none']
	raise Exception('nah')

def get_param(s, dst):
	name = 'dst' if dst else 'src'
	if 'm8' != s:
		return 'u8 ' + name
	return 'const rm_operand_t *' + name

used = set()
gen = []

for op in table:
	for a0 in variants(op.opr0):
		for a1 in variants(op.opr1):
			func_name = 'emit_%s_%s' % (op.mnem, a0)
			if a1 != 'none':
				func_name += '_%s' % (a1)
			if func_name in used:
				continue
			used.add(func_name)
			s = 'static void %s(%s' % (func_name, get_param(a0, True))
			if a1 != 'none':
				s += ', %s' % (get_param(a1, False))
			s += ')\n'
			s += '{\n'
			flags = []
			if op.ext:
				flags.append('EMIT_OP_EXT')
			emit = '\temit_enc_op(0x%02X, ' % (op.opc)
			if op.opr0 in ['Gb'] or op.opr1 in ['Gb']:
				emit += '%s, '  % ('dst' if op.opr0 in ['Gb'] else 'src')
			else:
				if op.grp is None:
					raise Exception('bah')
				emit += '%d, ' % (op.grp)
				flags.append('EMIT_USE_GROUP')
			rm_name = None
			if op.opr0 in ['Eb'] or op.opr1 in ['Eb']:
				rm_name = ('dst' if op.opr0 in ['Eb'] else 'src')
				arg = (a0 if op.opr0 in ['Eb'] else a1)
				if arg == 'r8':
					s += '\trm_operand_t rm;\n'
					s += '\trm.base = %s;\n' % (rm_name)
					rm_name = '&rm'
				else:
					flags.append('EMIT_MEM')
			emit += '%s, ' % (rm_name)
			if op.opr1 == 'Ib':
				flags.append('EMIT_IMM8')
				emit += 'src, '
			else:
				emit += '0, '
			if len(flags):
				emit += ' | '.join(flags) + ');\n'
			else:
				emit += '0);\n'
			s += emit
			s += '}\n'
			gen.append(dict(name=func_name, code=s))

gen = sorted(gen, key=lambda o: o['name'])

for v in gen:
	print(v['code'])
	print('')