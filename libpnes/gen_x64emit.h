static void emit_adc_m8_i8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x80, 2, dst, src, EMIT_USE_GROUP | EMIT_MEM | EMIT_IMM8);
}


static void emit_adc_r8_i8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x80, 2, &rm, src, EMIT_USE_GROUP | EMIT_IMM8);
}


static void emit_add_m8_i8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x80, 0, dst, src, EMIT_USE_GROUP | EMIT_MEM | EMIT_IMM8);
}


static void emit_add_m8_r8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x00, src, dst, 0, EMIT_MEM);
}


static void emit_add_r8_i8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x80, 0, &rm, src, EMIT_USE_GROUP | EMIT_IMM8);
}


static void emit_add_r8_m8(u8 dst, const rm_operand_t *src)
{
	emit_enc_op(0x02, dst, src, 0, EMIT_MEM);
}


static void emit_add_r8_r8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x00, src, &rm, 0, 0);
}


static void emit_and_m8_i8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x80, 4, dst, src, EMIT_USE_GROUP | EMIT_MEM | EMIT_IMM8);
}


static void emit_and_r8_i8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x80, 4, &rm, src, EMIT_USE_GROUP | EMIT_IMM8);
}


static void emit_cmp_m8_i8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x80, 7, dst, src, EMIT_USE_GROUP | EMIT_MEM | EMIT_IMM8);
}


static void emit_cmp_m8_r8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x38, src, dst, 0, EMIT_MEM);
}


static void emit_cmp_r8_i8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x80, 7, &rm, src, EMIT_USE_GROUP | EMIT_IMM8);
}


static void emit_cmp_r8_m8(u8 dst, const rm_operand_t *src)
{
	emit_enc_op(0x3A, dst, src, 0, EMIT_MEM);
}


static void emit_cmp_r8_r8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x38, src, &rm, 0, 0);
}


static void emit_mov_m8_i8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0xC6, 0, dst, src, EMIT_USE_GROUP | EMIT_MEM | EMIT_IMM8);
}


static void emit_mov_m8_r8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x88, src, dst, 0, EMIT_MEM);
}


static void emit_mov_r8_i8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0xC6, 0, &rm, src, EMIT_USE_GROUP | EMIT_IMM8);
}


static void emit_mov_r8_m8(u8 dst, const rm_operand_t *src)
{
	emit_enc_op(0x8A, dst, src, 0, EMIT_MEM);
}


static void emit_mov_r8_r8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x88, src, &rm, 0, 0);
}


static void emit_or_m8_i8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x80, 1, dst, src, EMIT_USE_GROUP | EMIT_MEM | EMIT_IMM8);
}


static void emit_or_m8_r8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x08, src, dst, 0, EMIT_MEM);
}


static void emit_or_r8_i8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x80, 1, &rm, src, EMIT_USE_GROUP | EMIT_IMM8);
}


static void emit_or_r8_m8(u8 dst, const rm_operand_t *src)
{
	emit_enc_op(0x0A, dst, src, 0, EMIT_MEM);
}


static void emit_or_r8_r8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x08, src, &rm, 0, 0);
}


static void emit_sbb_m8_i8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x80, 3, dst, src, EMIT_USE_GROUP | EMIT_MEM | EMIT_IMM8);
}


static void emit_sbb_r8_i8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x80, 3, &rm, src, EMIT_USE_GROUP | EMIT_IMM8);
}


static void emit_sub_m8_i8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x80, 5, dst, src, EMIT_USE_GROUP | EMIT_MEM | EMIT_IMM8);
}


static void emit_sub_r8_i8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x80, 5, &rm, src, EMIT_USE_GROUP | EMIT_IMM8);
}


static void emit_xor_m8_i8(const rm_operand_t *dst, u8 src)
{
	emit_enc_op(0x80, 6, dst, src, EMIT_USE_GROUP | EMIT_MEM | EMIT_IMM8);
}


static void emit_xor_r8_i8(u8 dst, u8 src)
{
	rm_operand_t rm = { dst };
	emit_enc_op(0x80, 6, &rm, src, EMIT_USE_GROUP | EMIT_IMM8);
}


