def chunks(v, n):
    for i in range(0, len(v), n):
        yield v[i:i + n]

def add_bit(b):
	return '0x00' if b == 0 else '0x01'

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

print('static const u8 plp_to_pnes[0x100][8] =')
print('{')
for it in range(0, 0x100):
	row = []
	row.append((it >> 0) & 1) # C
	row.append((it >> 1) & 1) # Z
	row.append((it >> 6) & 1) # V
	row.append((it >> 7) & 1) # N
	row.append((it >> 2) & 1) # I
	row.append((it >> 3) & 1) # D
	row.append(1) # B
	row.append(1) # F1
	print('\t{ %s }, // 0x%02X' % (', '.join([ '0x%02X' % x for x in row ]), it))

print('};')
