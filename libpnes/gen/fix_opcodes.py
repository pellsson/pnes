import json
j = json.loads(open('opcodes.json', 'r').read())

for it in j:
	it['wregs'] = []
	it['rregs'] = []
	if it['mnem'] in ['ADC', 'AND', 'EOR', 'ORA', 'SBC' ]:
		it['wregs'] += ['A']
		it['rregs'] += ['A']
	elif it['mnem'] in ['LDA']:
		it['wregs'] += ['A']
	elif it['mnem'] in ['STA', 'CMP', 'BIT']:
		it['rregs'] += ['A']
	elif it['mnem'] in ['LDY']:
		it['wregs'] += ['Y']
	elif it['mnem'] in ['DEY', 'INY']:
		it['wregs'] += ['Y']
		it['rregs'] += ['Y']
	elif it['mnem'] in ['STY', 'CPY']:
		it['rregs'] += ['Y']
	elif it['mnem'] in ['LDX']:
		it['wregs'] += ['X']
	elif it['mnem'] in ['STX', 'CPX']:
		it['rregs'] += ['X']
	elif it['mnem'] in ['DEX', 'INX']:
		it['wregs'] += ['X']
		it['rregs'] += ['X']
	elif it['mnem'] in ['RTI', 'RTS', 'PHP', 'PLP']:
		it['wregs'] += ['SP']
		it['rregs'] += ['SP']
	elif it['mnem'] in ['PHA']:
		it['wregs'] += ['SP']
		it['rregs'] += ['SP', 'A']
	elif it['mnem'] in ['PLA']:
		it['wregs'] += ['SP', 'A']
		it['rregs'] += ['SP']
	elif it['mnem'] in ['TXA']:
		it['wregs'] += ['A']
		it['rregs'] += ['X']
	elif it['mnem'] in ['TAX']:
		it['wregs'] += ['X']
		it['rregs'] += ['A']
	elif it['mnem'] in ['TXS']:
		it['wregs'] += ['SP']
		it['rregs'] += ['X']
	elif it['mnem'] in ['TSX']:
		it['wregs'] += ['X']
		it['rregs'] += ['SP']
	elif it['mnem'] in ['TYA']:
		it['wregs'] += ['A']
		it['rregs'] += ['Y']
	elif it['mnem'] in ['TAY']:
		it['wregs'] += ['Y']
		it['rregs'] += ['A']

	if 'operand' in it:
		if it['operand'] in ['ZPG_X', 'ABS_X', 'IND_X']:
			it['rregs'] += ['X']
		elif it['operand'] in ['ZPG_Y', 'ABS_Y', 'IND_Y']:
			it['rregs'] += ['Y']
		elif it['operand'] in ['ACC']:
			it['rregs'] += ['A']
			it['wregs'] += ['A']
		elif it['operand'] not in ['ZPG', 'ABS', 'IMM', 'NONE', 'REL', 'JMP', 'IND']:
			print(it['operand'])
			raise 'nah'

print(json.dumps(j, indent=4))