def chunks(v, n):
    for i in range(0, len(v), n):
        yield v[i:i + n]

nz = []

for i in range(0, 0x100):
	if 0 == i:
		nz.append('0x02')
	else:
		nz.append('0x%02X' % (i & 0x80))

print('static const u8 nz_lookup[] =')
print('{')
for it in chunks(nz, 0x8):
	print('\t' + ', '.join(it) + ',')
print('};\n')


