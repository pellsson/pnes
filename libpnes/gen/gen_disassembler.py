import gen_types
import json
import sys

def flags(f):
	if 0 == len(f):
		return '0'
	return '|'.join([ 'PNES_FLAG_' + it for it in f ])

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
		print('/* 0x%02X */ { mnem_invalid, oper_none, 0, 0 },' % (i))
	else:
		print('/* 0x%02X */ { mnem_%s, oper_%s, %s, %s },' % (i,
			op['mnem'].lower(), op['operand'].lower(),
			flags(op['rflags']), flags(op['wflags'])))
print('};')