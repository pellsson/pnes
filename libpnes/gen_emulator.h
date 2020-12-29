typedef void (*pnes_opcode_dispatch_t)(void);

static void dispatch_invalid(void)
{
	EXECUTE_INVALID();
}

static void dispatch_ora_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_ORA();
	UPDATE_CYCLES(3);
}

static void dispatch_asl_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_ASL();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(5);
}

static void dispatch_ora_imm(void)
{
	DECODE_IMM();
	EXECUTE_ORA();
	UPDATE_CYCLES(2);
}

static void dispatch_asl_acc(void)
{
	DECODE_ACC();
	EXECUTE_ASL();
	WRITEBACK_SHIFT_ACC();
	UPDATE_CYCLES(2);
}

static void dispatch_ora_abs(void)
{
	DECODE_ABS();
	EXECUTE_ORA();
	UPDATE_CYCLES(4);
}

static void dispatch_asl_abs(void)
{
	DECODE_ABS();
	EXECUTE_ASL();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(6);
}

static void dispatch_bpl_rel(void)
{
	DECODE_REL();
	EXECUTE_BPL();
	UPDATE_CYCLES(2);
}

static void dispatch_ora_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_ORA();
	UPDATE_CYCLES(4);
}

static void dispatch_asl_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_ASL();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(6);
}

static void dispatch_ora_abs_y(void)
{
	DECODE_ABS_Y();
	EXECUTE_ORA();
	UPDATE_CYCLES(4);
}

static void dispatch_ora_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_ORA();
	UPDATE_CYCLES(4);
}

static void dispatch_asl_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_ASL();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(7);
}

static void dispatch_jsr_jmp(void)
{
	DECODE_JMP();
	EXECUTE_JSR();
	UPDATE_CYCLES(6);
}

static void dispatch_bit_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_BIT();
	UPDATE_CYCLES(3);
}

static void dispatch_and_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_AND();
	UPDATE_CYCLES(3);
}

static void dispatch_rol_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_ROL();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(5);
}

static void dispatch_and_imm(void)
{
	DECODE_IMM();
	EXECUTE_AND();
	UPDATE_CYCLES(2);
}

static void dispatch_rol_acc(void)
{
	DECODE_ACC();
	EXECUTE_ROL();
	WRITEBACK_SHIFT_ACC();
	UPDATE_CYCLES(2);
}

static void dispatch_bit_abs(void)
{
	DECODE_ABS();
	EXECUTE_BIT();
	UPDATE_CYCLES(4);
}

static void dispatch_and_abs(void)
{
	DECODE_ABS();
	EXECUTE_AND();
	UPDATE_CYCLES(4);
}

static void dispatch_rol_abs(void)
{
	DECODE_ABS();
	EXECUTE_ROL();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(6);
}

static void dispatch_bmi_rel(void)
{
	DECODE_REL();
	EXECUTE_BMI();
	UPDATE_CYCLES(2);
}

static void dispatch_and_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_AND();
	UPDATE_CYCLES(4);
}

static void dispatch_rol_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_ROL();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(6);
}

static void dispatch_and_abs_y(void)
{
	DECODE_ABS_Y();
	EXECUTE_AND();
	UPDATE_CYCLES(4);
}

static void dispatch_and_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_AND();
	UPDATE_CYCLES(4);
}

static void dispatch_rol_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_ROL();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(7);
}

static void dispatch_eor_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_EOR();
	UPDATE_CYCLES(3);
}

static void dispatch_lsr_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_LSR();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(5);
}

static void dispatch_eor_imm(void)
{
	DECODE_IMM();
	EXECUTE_EOR();
	UPDATE_CYCLES(2);
}

static void dispatch_lsr_acc(void)
{
	DECODE_ACC();
	EXECUTE_LSR();
	WRITEBACK_SHIFT_ACC();
	UPDATE_CYCLES(2);
}

static void dispatch_jmp_jmp(void)
{
	DECODE_JMP();
	EXECUTE_JMP();
	UPDATE_CYCLES(3);
}

static void dispatch_eor_abs(void)
{
	DECODE_ABS();
	EXECUTE_EOR();
	UPDATE_CYCLES(4);
}

static void dispatch_lsr_abs(void)
{
	DECODE_ABS();
	EXECUTE_LSR();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(6);
}

static void dispatch_bvc_rel(void)
{
	DECODE_REL();
	EXECUTE_BVC();
	UPDATE_CYCLES(2);
}

static void dispatch_eor_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_EOR();
	UPDATE_CYCLES(4);
}

static void dispatch_lsr_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_LSR();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(6);
}

static void dispatch_eor_abs_y(void)
{
	DECODE_ABS_Y();
	EXECUTE_EOR();
	UPDATE_CYCLES(4);
}

static void dispatch_eor_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_EOR();
	UPDATE_CYCLES(4);
}

static void dispatch_lsr_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_LSR();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(7);
}

static void dispatch_adc_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_ADC();
	UPDATE_CYCLES(3);
}

static void dispatch_ror_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_ROR();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(5);
}

static void dispatch_adc_imm(void)
{
	DECODE_IMM();
	EXECUTE_ADC();
	UPDATE_CYCLES(2);
}

static void dispatch_ror_acc(void)
{
	DECODE_ACC();
	EXECUTE_ROR();
	WRITEBACK_SHIFT_ACC();
	UPDATE_CYCLES(2);
}

static void dispatch_jmp_ind(void)
{
	DECODE_IND();
	EXECUTE_JMP();
	UPDATE_CYCLES(5);
}

static void dispatch_adc_abs(void)
{
	DECODE_ABS();
	EXECUTE_ADC();
	UPDATE_CYCLES(4);
}

static void dispatch_ror_abs(void)
{
	DECODE_ABS();
	EXECUTE_ROR();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(6);
}

static void dispatch_bvs_rel(void)
{
	DECODE_REL();
	EXECUTE_BVS();
	UPDATE_CYCLES(2);
}

static void dispatch_adc_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_ADC();
	UPDATE_CYCLES(4);
}

static void dispatch_ror_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_ROR();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(6);
}

static void dispatch_adc_abs_y(void)
{
	DECODE_ABS_Y();
	EXECUTE_ADC();
	UPDATE_CYCLES(4);
}

static void dispatch_adc_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_ADC();
	UPDATE_CYCLES(4);
}

static void dispatch_ror_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_ROR();
	WRITEBACK_SHIFT_MEM();
	UPDATE_CYCLES(7);
}

static void dispatch_bcc_rel(void)
{
	DECODE_REL();
	EXECUTE_BCC();
	UPDATE_CYCLES(2);
}

static void dispatch_ldy_imm(void)
{
	DECODE_IMM();
	EXECUTE_LDY();
	UPDATE_CYCLES(2);
}

static void dispatch_ldx_imm(void)
{
	DECODE_IMM();
	EXECUTE_LDX();
	UPDATE_CYCLES(2);
}

static void dispatch_ldy_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_LDY();
	UPDATE_CYCLES(3);
}

static void dispatch_lda_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_LDA();
	UPDATE_CYCLES(3);
}

static void dispatch_ldx_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_LDX();
	UPDATE_CYCLES(3);
}

static void dispatch_lda_imm(void)
{
	DECODE_IMM();
	EXECUTE_LDA();
	UPDATE_CYCLES(2);
}

static void dispatch_ldy_abs(void)
{
	DECODE_ABS();
	EXECUTE_LDY();
	UPDATE_CYCLES(4);
}

static void dispatch_lda_abs(void)
{
	DECODE_ABS();
	EXECUTE_LDA();
	UPDATE_CYCLES(4);
}

static void dispatch_ldx_abs(void)
{
	DECODE_ABS();
	EXECUTE_LDX();
	UPDATE_CYCLES(4);
}

static void dispatch_bcs_rel(void)
{
	DECODE_REL();
	EXECUTE_BCS();
	UPDATE_CYCLES(2);
}

static void dispatch_ldy_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_LDY();
	UPDATE_CYCLES(4);
}

static void dispatch_lda_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_LDA();
	UPDATE_CYCLES(4);
}

static void dispatch_ldx_zpg_y(void)
{
	DECODE_ZPG_Y();
	EXECUTE_LDX();
	UPDATE_CYCLES(4);
}

static void dispatch_lda_abs_y(void)
{
	DECODE_ABS_Y();
	EXECUTE_LDA();
	UPDATE_CYCLES(4);
}

static void dispatch_ldy_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_LDY();
	UPDATE_CYCLES(4);
}

static void dispatch_lda_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_LDA();
	UPDATE_CYCLES(4);
}

static void dispatch_ldx_abs_y(void)
{
	DECODE_ABS_Y();
	EXECUTE_LDX();
	UPDATE_CYCLES(4);
}

static void dispatch_cpy_imm(void)
{
	DECODE_IMM();
	EXECUTE_CPY();
	UPDATE_CYCLES(2);
}

static void dispatch_cpy_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_CPY();
	UPDATE_CYCLES(3);
}

static void dispatch_cmp_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_CMP();
	UPDATE_CYCLES(3);
}

static void dispatch_dec_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_DEC();
	UPDATE_CYCLES(5);
}

static void dispatch_cmp_imm(void)
{
	DECODE_IMM();
	EXECUTE_CMP();
	UPDATE_CYCLES(2);
}

static void dispatch_cpy_abs(void)
{
	DECODE_ABS();
	EXECUTE_CPY();
	UPDATE_CYCLES(4);
}

static void dispatch_cmp_abs(void)
{
	DECODE_ABS();
	EXECUTE_CMP();
	UPDATE_CYCLES(4);
}

static void dispatch_dec_abs(void)
{
	DECODE_ABS();
	EXECUTE_DEC();
	UPDATE_CYCLES(6);
}

static void dispatch_bne_rel(void)
{
	DECODE_REL();
	EXECUTE_BNE();
	UPDATE_CYCLES(2);
}

static void dispatch_cmp_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_CMP();
	UPDATE_CYCLES(4);
}

static void dispatch_dec_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_DEC();
	UPDATE_CYCLES(6);
}

static void dispatch_cmp_abs_y(void)
{
	DECODE_ABS_Y();
	EXECUTE_CMP();
	UPDATE_CYCLES(4);
}

static void dispatch_cmp_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_CMP();
	UPDATE_CYCLES(4);
}

static void dispatch_dec_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_DEC();
	UPDATE_CYCLES(7);
}

static void dispatch_cpx_imm(void)
{
	DECODE_IMM();
	EXECUTE_CPX();
	UPDATE_CYCLES(2);
}

static void dispatch_cpx_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_CPX();
	UPDATE_CYCLES(3);
}

static void dispatch_sbc_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_SBC();
	UPDATE_CYCLES(3);
}

static void dispatch_inc_zpg(void)
{
	DECODE_ZPG();
	EXECUTE_INC();
	UPDATE_CYCLES(5);
}

static void dispatch_sbc_imm(void)
{
	DECODE_IMM();
	EXECUTE_SBC();
	UPDATE_CYCLES(2);
}

static void dispatch_cpx_abs(void)
{
	DECODE_ABS();
	EXECUTE_CPX();
	UPDATE_CYCLES(4);
}

static void dispatch_sbc_abs(void)
{
	DECODE_ABS();
	EXECUTE_SBC();
	UPDATE_CYCLES(4);
}

static void dispatch_inc_abs(void)
{
	DECODE_ABS();
	EXECUTE_INC();
	UPDATE_CYCLES(6);
}

static void dispatch_beq_rel(void)
{
	DECODE_REL();
	EXECUTE_BEQ();
	UPDATE_CYCLES(2);
}

static void dispatch_sbc_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_SBC();
	UPDATE_CYCLES(4);
}

static void dispatch_inc_zpg_x(void)
{
	DECODE_ZPG_X();
	EXECUTE_INC();
	UPDATE_CYCLES(6);
}

static void dispatch_sbc_abs_y(void)
{
	DECODE_ABS_Y();
	EXECUTE_SBC();
	UPDATE_CYCLES(4);
}

static void dispatch_sbc_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_SBC();
	UPDATE_CYCLES(4);
}

static void dispatch_inc_abs_x(void)
{
	DECODE_ABS_X();
	EXECUTE_INC();
	UPDATE_CYCLES(7);
}

static const pnes_opcode_dispatch_t dispatch_table[0x100] =
{
/* 0x05 */ dispatch_ora_zpg,
/* 0x06 */ dispatch_asl_zpg,
/* 0x09 */ dispatch_ora_imm,
/* 0x0A */ dispatch_asl_acc,
/* 0x0D */ dispatch_ora_abs,
/* 0x0E */ dispatch_asl_abs,
/* 0x10 */ dispatch_bpl_rel,
/* 0x15 */ dispatch_ora_zpg_x,
/* 0x16 */ dispatch_asl_zpg_x,
/* 0x19 */ dispatch_ora_abs_y,
/* 0x1D */ dispatch_ora_abs_x,
/* 0x1E */ dispatch_asl_abs_x,
/* 0x20 */ dispatch_jsr_jmp,
/* 0x24 */ dispatch_bit_zpg,
/* 0x25 */ dispatch_and_zpg,
/* 0x26 */ dispatch_rol_zpg,
/* 0x29 */ dispatch_and_imm,
/* 0x2A */ dispatch_rol_acc,
/* 0x2C */ dispatch_bit_abs,
/* 0x2D */ dispatch_and_abs,
/* 0x2E */ dispatch_rol_abs,
/* 0x30 */ dispatch_bmi_rel,
/* 0x35 */ dispatch_and_zpg_x,
/* 0x36 */ dispatch_rol_zpg_x,
/* 0x39 */ dispatch_and_abs_y,
/* 0x3D */ dispatch_and_abs_x,
/* 0x3E */ dispatch_rol_abs_x,
/* 0x45 */ dispatch_eor_zpg,
/* 0x46 */ dispatch_lsr_zpg,
/* 0x49 */ dispatch_eor_imm,
/* 0x4A */ dispatch_lsr_acc,
/* 0x4C */ dispatch_jmp_jmp,
/* 0x4D */ dispatch_eor_abs,
/* 0x4E */ dispatch_lsr_abs,
/* 0x50 */ dispatch_bvc_rel,
/* 0x55 */ dispatch_eor_zpg_x,
/* 0x56 */ dispatch_lsr_zpg_x,
/* 0x59 */ dispatch_eor_abs_y,
/* 0x5D */ dispatch_eor_abs_x,
/* 0x5E */ dispatch_lsr_abs_x,
/* 0x65 */ dispatch_adc_zpg,
/* 0x66 */ dispatch_ror_zpg,
/* 0x69 */ dispatch_adc_imm,
/* 0x6A */ dispatch_ror_acc,
/* 0x6C */ dispatch_jmp_ind,
/* 0x6D */ dispatch_adc_abs,
/* 0x6E */ dispatch_ror_abs,
/* 0x70 */ dispatch_bvs_rel,
/* 0x75 */ dispatch_adc_zpg_x,
/* 0x76 */ dispatch_ror_zpg_x,
/* 0x79 */ dispatch_adc_abs_y,
/* 0x7D */ dispatch_adc_abs_x,
/* 0x7E */ dispatch_ror_abs_x,
/* 0x90 */ dispatch_bcc_rel,
/* 0xA0 */ dispatch_ldy_imm,
/* 0xA2 */ dispatch_ldx_imm,
/* 0xA4 */ dispatch_ldy_zpg,
/* 0xA5 */ dispatch_lda_zpg,
/* 0xA6 */ dispatch_ldx_zpg,
/* 0xA9 */ dispatch_lda_imm,
/* 0xAC */ dispatch_ldy_abs,
/* 0xAD */ dispatch_lda_abs,
/* 0xAE */ dispatch_ldx_abs,
/* 0xB0 */ dispatch_bcs_rel,
/* 0xB4 */ dispatch_ldy_zpg_x,
/* 0xB5 */ dispatch_lda_zpg_x,
/* 0xB6 */ dispatch_ldx_zpg_y,
/* 0xB9 */ dispatch_lda_abs_y,
/* 0xBC */ dispatch_ldy_abs_x,
/* 0xBD */ dispatch_lda_abs_x,
/* 0xBE */ dispatch_ldx_abs_y,
/* 0xC0 */ dispatch_cpy_imm,
/* 0xC4 */ dispatch_cpy_zpg,
/* 0xC5 */ dispatch_cmp_zpg,
/* 0xC6 */ dispatch_dec_zpg,
/* 0xC9 */ dispatch_cmp_imm,
/* 0xCC */ dispatch_cpy_abs,
/* 0xCD */ dispatch_cmp_abs,
/* 0xCE */ dispatch_dec_abs,
/* 0xD0 */ dispatch_bne_rel,
/* 0xD5 */ dispatch_cmp_zpg_x,
/* 0xD6 */ dispatch_dec_zpg_x,
/* 0xD9 */ dispatch_cmp_abs_y,
/* 0xDD */ dispatch_cmp_abs_x,
/* 0xDE */ dispatch_dec_abs_x,
/* 0xE0 */ dispatch_cpx_imm,
/* 0xE4 */ dispatch_cpx_zpg,
/* 0xE5 */ dispatch_sbc_zpg,
/* 0xE6 */ dispatch_inc_zpg,
/* 0xE9 */ dispatch_sbc_imm,
/* 0xEC */ dispatch_cpx_abs,
/* 0xED */ dispatch_sbc_abs,
/* 0xEE */ dispatch_inc_abs,
/* 0xF0 */ dispatch_beq_rel,
/* 0xF5 */ dispatch_sbc_zpg_x,
/* 0xF6 */ dispatch_inc_zpg_x,
/* 0xF9 */ dispatch_sbc_abs_y,
/* 0xFD */ dispatch_sbc_abs_x,
/* 0xFE */ dispatch_inc_abs_x,
};

