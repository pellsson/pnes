import json
j = json.loads(open('gen/opcodes.json', 'r').read())

for op in j:
	if 'wflags' in op:
		for f in op['wflags']:
			if f != 'N' and f != 'Z':
				# print('%s WRITES "%s"' % (op['mnem'], ', '.join(op['wflags'])))
				break
	if 'rflags' in op:
		if len(op['rflags']):
			print('%s READS "%s"' % (op['mnem'], ', '.join(op['rflags'])))