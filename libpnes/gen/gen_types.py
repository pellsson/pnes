import json
import sys

def get_mnem_oper(j):
	mnems = set()
	operands = set()
	for op in j:
		if 'INVALID' != op['mnem']:
			mnems.add(op['mnem'])
			if 'NONE' != op['operand']:
				operands.add(op['operand'])

	mnems = ['INVALID'] + sorted(list(mnems))
	operands = ['NONE'] + sorted(list(operands))
	return mnems, operands

if __name__ == "__main__":
	j = json.loads(open(sys.argv[1], 'r').read())

	if 0x100 != len(j):
		raise Exception('Json broken :(')

	mnems, operands = get_mnem_oper(j)

	print('typedef enum mnem')
	print('{')
	print(',\n'.join([ '\tmnem_' + it.lower() for it in mnems ]))
	print('}')
	print('mnem_t;\n')

	print('typedef enum oper')
	print('{')
	print(',\n'.join([ '\toper_' + it.lower() for it in operands ]))
	print('}')
	print('oper_t;\n')
