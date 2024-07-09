import gen_types
import json
import sys

def bit_reg(pfx, a):
	if 0 == len(a):
		return '0'
	return '|'.join([ pfx + it for it in a ])

def flags(f): return bit_reg('PNES_FLAG_', f)
def regs(f): return bit_reg('PNES_REG_', f)

j = json.loads(open(sys.argv[1], 'r').read())

if 0x100 != len(j):
	raise Exception('Json broken :(')

mnems,_ = gen_types.get_mnem_oper(j)

print('static const char * const mnem_str[] =')
print('{')
print(',\n'.join([ '\t"' + it + '"' for it in mnems ]))
print('};\n')

print('static const opcode_t opcodes[] =')
print('{')
for i in range(0, len(j)):
	op = j[i]
	if 'INVALID' == op['mnem']:
		print('/* 0x%02X */ { mnem_invalid, oper_none, 0, 0, 0, 0, 0 },' % (i))
	else:
		print('/* 0x%02X */ { mnem_%s, oper_%s, %s, %s, %s, %s, %d },' % (i,
			op['mnem'].lower(), op['operand'].lower(),
			flags(op['rflags']), flags(op['wflags']),
			regs(op['rregs']), regs(op['wregs']),
			op['cycles']))
print('};')