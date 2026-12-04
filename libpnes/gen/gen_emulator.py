import json
import sys

def dispatch_name(op):
	if 'operand' in op:
		return ('dispatch_%s_%s' % (op['mnem'], op['operand'])).lower()
	return ('dispatch_%s' % (op['mnem'])).lower()

def dispatch_function(op):
	s  = 'static void %s(void)\n' % (dispatch_name(op))
	s += '{\n'
	s += '\tDECODE_%s();\n' % (op['operand'])
	if op['mnem'] not in ['STA','STX','STY'] and op['operand'] in ['ZPG', 'ZPG_X', 'ZPG_Y', 'ABS', 'ABS_X', 'ABS_Y', 'IND_X', 'IND_Y']:
		s += '\tu8 v = pnes_read_u8(addr);\n'
	s += '\tEXECUTE_%s();\n' % (op['mnem'])
	if op['mnem'] in ['ASL', 'LSR', 'ROL', 'ROR']:
		s += '\tWRITEBACK_SHIFT_%s();\n' % ('ACC' if 'ACC' == op['operand'] else 'MEM')
	#if len(op['wflags']):
	#	s += '\tUPDATE_FLAGS_%s();\n' % (''.join(op['wflags']))
	s += '\tUPDATE_CYCLES(%d);\n' % (op['cycles'])
	if op['operand'] in ['ABS_X', 'ABS_Y', 'IND_Y'] and op['mnem'] not in ['STA', 'STX', 'STY', 'ASL', 'LSR', 'ROL', 'ROR', 'INC', 'DEC']:
		s += '\tUPDATE_CYCLES_PAGE_CROSS(base, addr);\n'
	s += '}\n'
	return s

j = json.loads(open(sys.argv[1], 'r').read())

if 0x100 != len(j):
	raise Exception('Json broken :(')

dispatch_table = []
dispatch_funcs = {}

inv  = 'static void dispatch_invalid(void)\n'
inv += '{\n'
inv += '\tEXECUTE_INVALID();\n'
inv += '}\n'

dispatch_funcs['INVALID'] = inv

for opcode in range(0, len(j)):
	op = j[opcode]
	name = dispatch_name(op)
	dispatch_table.append({ 'name': name, 'opcode': opcode })
	if 'INVALID' == op['mnem']:
		continue
	if name in dispatch_funcs:
		raise Exception('Json broken (multiple instructions are same)')
	dispatch_funcs[name] = dispatch_function(op)

print('typedef void (*pnes_opcode_dispatch_t)(void);\n')

for k,v in dispatch_funcs.items():
	print(v)

print('static const pnes_opcode_dispatch_t dispatch_table[0x100] =')
print('{')
for it in dispatch_table:
	print('/* 0x%02X */ %s,' % (it['opcode'], it['name']))
print('};\n')


