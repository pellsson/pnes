typedef void (*pnes_opcode_dispatch_t)(pnes_state_t *pnes);

static void dispatch_invalid(pnes_state_t *pnes)
{
	EXECUTE_INVALID();
}

static void dispatch_brk_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_BRK();
	SET_FLAGS_I();
	UPDATE_CYCLES(7);
}

static void dispatch_ora_ind_x(pnes_state_t *pnes)
{
	DECODE_IND_X();
	EXECUTE_ORA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(6);
}

static void dispatch_ora_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_ORA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(3);
}

static void dispatch_asl_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_ASL();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(5);
}

static void dispatch_php_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_PHP();
	UPDATE_CYCLES(3);
}

static void dispatch_ora_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_ORA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_asl_acc(pnes_state_t *pnes)
{
	DECODE_ACC();
	EXECUTE_ASL();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(2);
}

static void dispatch_ora_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_ORA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_asl_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_ASL();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(6);
}

static void dispatch_bpl_rel(pnes_state_t *pnes)
{
	DECODE_REL();
	EXECUTE_BPL();
	UPDATE_CYCLES(2);
}

static void dispatch_ora_ind_y(pnes_state_t *pnes)
{
	DECODE_IND_Y();
	EXECUTE_ORA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(5);
}

static void dispatch_ora_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_ORA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_asl_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_ASL();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(6);
}

static void dispatch_clc_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_CLC();
	SET_FLAGS_C();
	UPDATE_CYCLES(2);
}

static void dispatch_ora_abs_y(pnes_state_t *pnes)
{
	DECODE_ABS_Y();
	EXECUTE_ORA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_ora_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_ORA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_asl_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_ASL();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(7);
}

static void dispatch_jsr_jmp(pnes_state_t *pnes)
{
	DECODE_JMP();
	EXECUTE_JSR();
	UPDATE_CYCLES(6);
}

static void dispatch_and_ind_x(pnes_state_t *pnes)
{
	DECODE_IND_X();
	EXECUTE_AND();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(6);
}

static void dispatch_bit_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_BIT();
	SET_FLAGS_NZV();
	UPDATE_CYCLES(3);
}

static void dispatch_and_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_AND();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(3);
}

static void dispatch_rol_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_ROL();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(5);
}

static void dispatch_plp_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_PLP();
	SET_FLAGS_NZCIDV();
	UPDATE_CYCLES(4);
}

static void dispatch_and_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_AND();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_rol_acc(pnes_state_t *pnes)
{
	DECODE_ACC();
	EXECUTE_ROL();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(2);
}

static void dispatch_bit_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_BIT();
	SET_FLAGS_NZV();
	UPDATE_CYCLES(4);
}

static void dispatch_and_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_AND();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_rol_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_ROL();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(6);
}

static void dispatch_bmi_rel(pnes_state_t *pnes)
{
	DECODE_REL();
	EXECUTE_BMI();
	UPDATE_CYCLES(2);
}

static void dispatch_and_ind_y(pnes_state_t *pnes)
{
	DECODE_IND_Y();
	EXECUTE_AND();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(5);
}

static void dispatch_and_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_AND();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_rol_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_ROL();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(6);
}

static void dispatch_sec_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_SEC();
	SET_FLAGS_C();
	UPDATE_CYCLES(2);
}

static void dispatch_and_abs_y(pnes_state_t *pnes)
{
	DECODE_ABS_Y();
	EXECUTE_AND();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_and_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_AND();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_rol_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_ROL();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(7);
}

static void dispatch_rti_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_RTI();
	SET_FLAGS_NZCIDV();
	UPDATE_CYCLES(6);
}

static void dispatch_eor_ind_x(pnes_state_t *pnes)
{
	DECODE_IND_X();
	EXECUTE_EOR();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(6);
}

static void dispatch_eor_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_EOR();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(3);
}

static void dispatch_lsr_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_LSR();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(5);
}

static void dispatch_pha_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_PHA();
	UPDATE_CYCLES(3);
}

static void dispatch_eor_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_EOR();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_lsr_acc(pnes_state_t *pnes)
{
	DECODE_ACC();
	EXECUTE_LSR();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(2);
}

static void dispatch_jmp_jmp(pnes_state_t *pnes)
{
	DECODE_JMP();
	EXECUTE_JMP();
	UPDATE_CYCLES(3);
}

static void dispatch_eor_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_EOR();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_lsr_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_LSR();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(6);
}

static void dispatch_bvc_rel(pnes_state_t *pnes)
{
	DECODE_REL();
	EXECUTE_BVC();
	UPDATE_CYCLES(2);
}

static void dispatch_eor_ind_y(pnes_state_t *pnes)
{
	DECODE_IND_Y();
	EXECUTE_EOR();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(5);
}

static void dispatch_eor_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_EOR();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_lsr_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_LSR();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(6);
}

static void dispatch_cli_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_CLI();
	SET_FLAGS_I();
	UPDATE_CYCLES(2);
}

static void dispatch_eor_abs_y(pnes_state_t *pnes)
{
	DECODE_ABS_Y();
	EXECUTE_EOR();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_eor_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_EOR();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_lsr_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_LSR();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(7);
}

static void dispatch_rts_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_RTS();
	UPDATE_CYCLES(6);
}

static void dispatch_adc_ind_x(pnes_state_t *pnes)
{
	DECODE_IND_X();
	EXECUTE_ADC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(6);
}

static void dispatch_adc_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_ADC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(3);
}

static void dispatch_ror_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_ROR();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(5);
}

static void dispatch_pla_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_PLA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_adc_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_ADC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(2);
}

static void dispatch_ror_acc(pnes_state_t *pnes)
{
	DECODE_ACC();
	EXECUTE_ROR();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(2);
}

static void dispatch_jmp_ind(pnes_state_t *pnes)
{
	DECODE_IND();
	EXECUTE_JMP();
	UPDATE_CYCLES(5);
}

static void dispatch_adc_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_ADC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(4);
}

static void dispatch_ror_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_ROR();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(6);
}

static void dispatch_bvs_rel(pnes_state_t *pnes)
{
	DECODE_REL();
	EXECUTE_BVS();
	UPDATE_CYCLES(2);
}

static void dispatch_adc_ind_y(pnes_state_t *pnes)
{
	DECODE_IND_Y();
	EXECUTE_ADC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(5);
}

static void dispatch_adc_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_ADC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(4);
}

static void dispatch_ror_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_ROR();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(6);
}

static void dispatch_sei_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_SEI();
	SET_FLAGS_I();
	UPDATE_CYCLES(2);
}

static void dispatch_adc_abs_y(pnes_state_t *pnes)
{
	DECODE_ABS_Y();
	EXECUTE_ADC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(4);
}

static void dispatch_adc_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_ADC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(4);
}

static void dispatch_ror_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_ROR();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(7);
}

static void dispatch_sta_ind_x(pnes_state_t *pnes)
{
	DECODE_IND_X();
	EXECUTE_STA();
	UPDATE_CYCLES(6);
}

static void dispatch_sty_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_STY();
	UPDATE_CYCLES(3);
}

static void dispatch_sta_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_STA();
	UPDATE_CYCLES(3);
}

static void dispatch_stx_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_STX();
	UPDATE_CYCLES(3);
}

static void dispatch_dey_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_DEY();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_txa_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_TXA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_sty_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_STY();
	UPDATE_CYCLES(4);
}

static void dispatch_sta_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_STA();
	UPDATE_CYCLES(4);
}

static void dispatch_stx_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_STX();
	UPDATE_CYCLES(4);
}

static void dispatch_bcc_rel(pnes_state_t *pnes)
{
	DECODE_REL();
	EXECUTE_BCC();
	UPDATE_CYCLES(2);
}

static void dispatch_sta_ind_y(pnes_state_t *pnes)
{
	DECODE_IND_Y();
	EXECUTE_STA();
	UPDATE_CYCLES(6);
}

static void dispatch_sty_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_STY();
	UPDATE_CYCLES(4);
}

static void dispatch_sta_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_STA();
	UPDATE_CYCLES(4);
}

static void dispatch_stx_zpg_y(pnes_state_t *pnes)
{
	DECODE_ZPG_Y();
	EXECUTE_STX();
	UPDATE_CYCLES(4);
}

static void dispatch_tya_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_TYA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_sta_abs_y(pnes_state_t *pnes)
{
	DECODE_ABS_Y();
	EXECUTE_STA();
	UPDATE_CYCLES(5);
}

static void dispatch_txs_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_TXS();
	UPDATE_CYCLES(2);
}

static void dispatch_sta_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_STA();
	UPDATE_CYCLES(5);
}

static void dispatch_ldy_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_LDY();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_lda_ind_x(pnes_state_t *pnes)
{
	DECODE_IND_X();
	EXECUTE_LDA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(6);
}

static void dispatch_ldx_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_LDX();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_ldy_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_LDY();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(3);
}

static void dispatch_lda_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_LDA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(3);
}

static void dispatch_ldx_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_LDX();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(3);
}

static void dispatch_tay_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_TAY();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_lda_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_LDA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_tax_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_TAX();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_ldy_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_LDY();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_lda_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_LDA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_ldx_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_LDX();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_bcs_rel(pnes_state_t *pnes)
{
	DECODE_REL();
	EXECUTE_BCS();
	UPDATE_CYCLES(2);
}

static void dispatch_lda_ind_y(pnes_state_t *pnes)
{
	DECODE_IND_Y();
	EXECUTE_LDA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(5);
}

static void dispatch_ldy_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_LDY();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_lda_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_LDA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_ldx_zpg_y(pnes_state_t *pnes)
{
	DECODE_ZPG_Y();
	EXECUTE_LDX();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_clv_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_CLV();
	SET_FLAGS_V();
	UPDATE_CYCLES(2);
}

static void dispatch_lda_abs_y(pnes_state_t *pnes)
{
	DECODE_ABS_Y();
	EXECUTE_LDA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_tsx_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_TSX();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_ldy_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_LDY();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_lda_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_LDA();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_ldx_abs_y(pnes_state_t *pnes)
{
	DECODE_ABS_Y();
	EXECUTE_LDX();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(4);
}

static void dispatch_cpy_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_CPY();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(2);
}

static void dispatch_cmp_ind_x(pnes_state_t *pnes)
{
	DECODE_IND_X();
	EXECUTE_CMP();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(6);
}

static void dispatch_cpy_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_CPY();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(3);
}

static void dispatch_cmp_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_CMP();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(3);
}

static void dispatch_dec_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_DEC();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(5);
}

static void dispatch_iny_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_INY();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_cmp_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_CMP();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(2);
}

static void dispatch_dex_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_DEX();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_cpy_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_CPY();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(4);
}

static void dispatch_cmp_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_CMP();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(4);
}

static void dispatch_dec_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_DEC();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(6);
}

static void dispatch_bne_rel(pnes_state_t *pnes)
{
	DECODE_REL();
	EXECUTE_BNE();
	UPDATE_CYCLES(2);
}

static void dispatch_cmp_ind_y(pnes_state_t *pnes)
{
	DECODE_IND_Y();
	EXECUTE_CMP();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(5);
}

static void dispatch_cmp_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_CMP();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(4);
}

static void dispatch_dec_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_DEC();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(6);
}

static void dispatch_cld_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_CLD();
	SET_FLAGS_D();
	UPDATE_CYCLES(2);
}

static void dispatch_cmp_abs_y(pnes_state_t *pnes)
{
	DECODE_ABS_Y();
	EXECUTE_CMP();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(4);
}

static void dispatch_cmp_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_CMP();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(4);
}

static void dispatch_dec_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_DEC();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(7);
}

static void dispatch_cpx_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_CPX();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(2);
}

static void dispatch_sbc_ind_x(pnes_state_t *pnes)
{
	DECODE_IND_X();
	EXECUTE_SBC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(6);
}

static void dispatch_cpx_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_CPX();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(3);
}

static void dispatch_sbc_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_SBC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(3);
}

static void dispatch_inc_zpg(pnes_state_t *pnes)
{
	DECODE_ZPG();
	EXECUTE_INC();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(5);
}

static void dispatch_inx_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_INX();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(2);
}

static void dispatch_sbc_imm(pnes_state_t *pnes)
{
	DECODE_IMM();
	EXECUTE_SBC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(2);
}

static void dispatch_nop_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_NOP();
	UPDATE_CYCLES(2);
}

static void dispatch_cpx_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_CPX();
	SET_FLAGS_NZC();
	UPDATE_CYCLES(4);
}

static void dispatch_sbc_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_SBC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(4);
}

static void dispatch_inc_abs(pnes_state_t *pnes)
{
	DECODE_ABS();
	EXECUTE_INC();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(6);
}

static void dispatch_beq_rel(pnes_state_t *pnes)
{
	DECODE_REL();
	EXECUTE_BEQ();
	UPDATE_CYCLES(2);
}

static void dispatch_sbc_ind_y(pnes_state_t *pnes)
{
	DECODE_IND_Y();
	EXECUTE_SBC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(5);
}

static void dispatch_sbc_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_SBC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(4);
}

static void dispatch_inc_zpg_x(pnes_state_t *pnes)
{
	DECODE_ZPG_X();
	EXECUTE_INC();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(6);
}

static void dispatch_sed_none(pnes_state_t *pnes)
{
	DECODE_NONE();
	EXECUTE_SED();
	SET_FLAGS_D();
	UPDATE_CYCLES(2);
}

static void dispatch_sbc_abs_y(pnes_state_t *pnes)
{
	DECODE_ABS_Y();
	EXECUTE_SBC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(4);
}

static void dispatch_sbc_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_SBC();
	SET_FLAGS_NZCV();
	UPDATE_CYCLES(4);
}

static void dispatch_inc_abs_x(pnes_state_t *pnes)
{
	DECODE_ABS_X();
	EXECUTE_INC();
	SET_FLAGS_NZ();
	UPDATE_CYCLES(7);
}

static const pnes_opcode_dispatch_t dispatch_table[0x100] =
{
/* 0x00 */ dispatch_brk_none,
/* 0x01 */ dispatch_ora_ind_x,
/* 0x02 */ dispatch_invalid,
/* 0x03 */ dispatch_invalid,
/* 0x04 */ dispatch_invalid,
/* 0x05 */ dispatch_ora_zpg,
/* 0x06 */ dispatch_asl_zpg,
/* 0x07 */ dispatch_invalid,
/* 0x08 */ dispatch_php_none,
/* 0x09 */ dispatch_ora_imm,
/* 0x0A */ dispatch_asl_acc,
/* 0x0B */ dispatch_invalid,
/* 0x0C */ dispatch_invalid,
/* 0x0D */ dispatch_ora_abs,
/* 0x0E */ dispatch_asl_abs,
/* 0x0F */ dispatch_invalid,
/* 0x10 */ dispatch_bpl_rel,
/* 0x11 */ dispatch_ora_ind_y,
/* 0x12 */ dispatch_invalid,
/* 0x13 */ dispatch_invalid,
/* 0x14 */ dispatch_invalid,
/* 0x15 */ dispatch_ora_zpg_x,
/* 0x16 */ dispatch_asl_zpg_x,
/* 0x17 */ dispatch_invalid,
/* 0x18 */ dispatch_clc_none,
/* 0x19 */ dispatch_ora_abs_y,
/* 0x1A */ dispatch_invalid,
/* 0x1B */ dispatch_invalid,
/* 0x1C */ dispatch_invalid,
/* 0x1D */ dispatch_ora_abs_x,
/* 0x1E */ dispatch_asl_abs_x,
/* 0x1F */ dispatch_invalid,
/* 0x20 */ dispatch_jsr_jmp,
/* 0x21 */ dispatch_and_ind_x,
/* 0x22 */ dispatch_invalid,
/* 0x23 */ dispatch_invalid,
/* 0x24 */ dispatch_bit_zpg,
/* 0x25 */ dispatch_and_zpg,
/* 0x26 */ dispatch_rol_zpg,
/* 0x27 */ dispatch_invalid,
/* 0x28 */ dispatch_plp_none,
/* 0x29 */ dispatch_and_imm,
/* 0x2A */ dispatch_rol_acc,
/* 0x2B */ dispatch_invalid,
/* 0x2C */ dispatch_bit_abs,
/* 0x2D */ dispatch_and_abs,
/* 0x2E */ dispatch_rol_abs,
/* 0x2F */ dispatch_invalid,
/* 0x30 */ dispatch_bmi_rel,
/* 0x31 */ dispatch_and_ind_y,
/* 0x32 */ dispatch_invalid,
/* 0x33 */ dispatch_invalid,
/* 0x34 */ dispatch_invalid,
/* 0x35 */ dispatch_and_zpg_x,
/* 0x36 */ dispatch_rol_zpg_x,
/* 0x37 */ dispatch_invalid,
/* 0x38 */ dispatch_sec_none,
/* 0x39 */ dispatch_and_abs_y,
/* 0x3A */ dispatch_invalid,
/* 0x3B */ dispatch_invalid,
/* 0x3C */ dispatch_invalid,
/* 0x3D */ dispatch_and_abs_x,
/* 0x3E */ dispatch_rol_abs_x,
/* 0x3F */ dispatch_invalid,
/* 0x40 */ dispatch_rti_none,
/* 0x41 */ dispatch_eor_ind_x,
/* 0x42 */ dispatch_invalid,
/* 0x43 */ dispatch_invalid,
/* 0x44 */ dispatch_invalid,
/* 0x45 */ dispatch_eor_zpg,
/* 0x46 */ dispatch_lsr_zpg,
/* 0x47 */ dispatch_invalid,
/* 0x48 */ dispatch_pha_none,
/* 0x49 */ dispatch_eor_imm,
/* 0x4A */ dispatch_lsr_acc,
/* 0x4B */ dispatch_invalid,
/* 0x4C */ dispatch_jmp_jmp,
/* 0x4D */ dispatch_eor_abs,
/* 0x4E */ dispatch_lsr_abs,
/* 0x4F */ dispatch_invalid,
/* 0x50 */ dispatch_bvc_rel,
/* 0x51 */ dispatch_eor_ind_y,
/* 0x52 */ dispatch_invalid,
/* 0x53 */ dispatch_invalid,
/* 0x54 */ dispatch_invalid,
/* 0x55 */ dispatch_eor_zpg_x,
/* 0x56 */ dispatch_lsr_zpg_x,
/* 0x57 */ dispatch_invalid,
/* 0x58 */ dispatch_cli_none,
/* 0x59 */ dispatch_eor_abs_y,
/* 0x5A */ dispatch_invalid,
/* 0x5B */ dispatch_invalid,
/* 0x5C */ dispatch_invalid,
/* 0x5D */ dispatch_eor_abs_x,
/* 0x5E */ dispatch_lsr_abs_x,
/* 0x5F */ dispatch_invalid,
/* 0x60 */ dispatch_rts_none,
/* 0x61 */ dispatch_adc_ind_x,
/* 0x62 */ dispatch_invalid,
/* 0x63 */ dispatch_invalid,
/* 0x64 */ dispatch_invalid,
/* 0x65 */ dispatch_adc_zpg,
/* 0x66 */ dispatch_ror_zpg,
/* 0x67 */ dispatch_invalid,
/* 0x68 */ dispatch_pla_none,
/* 0x69 */ dispatch_adc_imm,
/* 0x6A */ dispatch_ror_acc,
/* 0x6B */ dispatch_invalid,
/* 0x6C */ dispatch_jmp_ind,
/* 0x6D */ dispatch_adc_abs,
/* 0x6E */ dispatch_ror_abs,
/* 0x6F */ dispatch_invalid,
/* 0x70 */ dispatch_bvs_rel,
/* 0x71 */ dispatch_adc_ind_y,
/* 0x72 */ dispatch_invalid,
/* 0x73 */ dispatch_invalid,
/* 0x74 */ dispatch_invalid,
/* 0x75 */ dispatch_adc_zpg_x,
/* 0x76 */ dispatch_ror_zpg_x,
/* 0x77 */ dispatch_invalid,
/* 0x78 */ dispatch_sei_none,
/* 0x79 */ dispatch_adc_abs_y,
/* 0x7A */ dispatch_invalid,
/* 0x7B */ dispatch_invalid,
/* 0x7C */ dispatch_invalid,
/* 0x7D */ dispatch_adc_abs_x,
/* 0x7E */ dispatch_ror_abs_x,
/* 0x7F */ dispatch_invalid,
/* 0x80 */ dispatch_invalid,
/* 0x81 */ dispatch_sta_ind_x,
/* 0x82 */ dispatch_invalid,
/* 0x83 */ dispatch_invalid,
/* 0x84 */ dispatch_sty_zpg,
/* 0x85 */ dispatch_sta_zpg,
/* 0x86 */ dispatch_stx_zpg,
/* 0x87 */ dispatch_invalid,
/* 0x88 */ dispatch_dey_none,
/* 0x89 */ dispatch_invalid,
/* 0x8A */ dispatch_txa_none,
/* 0x8B */ dispatch_invalid,
/* 0x8C */ dispatch_sty_abs,
/* 0x8D */ dispatch_sta_abs,
/* 0x8E */ dispatch_stx_abs,
/* 0x8F */ dispatch_invalid,
/* 0x90 */ dispatch_bcc_rel,
/* 0x91 */ dispatch_sta_ind_y,
/* 0x92 */ dispatch_invalid,
/* 0x93 */ dispatch_invalid,
/* 0x94 */ dispatch_sty_zpg_x,
/* 0x95 */ dispatch_sta_zpg_x,
/* 0x96 */ dispatch_stx_zpg_y,
/* 0x97 */ dispatch_invalid,
/* 0x98 */ dispatch_tya_none,
/* 0x99 */ dispatch_sta_abs_y,
/* 0x9A */ dispatch_txs_none,
/* 0x9B */ dispatch_invalid,
/* 0x9C */ dispatch_invalid,
/* 0x9D */ dispatch_sta_abs_x,
/* 0x9E */ dispatch_invalid,
/* 0x9F */ dispatch_invalid,
/* 0xA0 */ dispatch_ldy_imm,
/* 0xA1 */ dispatch_lda_ind_x,
/* 0xA2 */ dispatch_ldx_imm,
/* 0xA3 */ dispatch_invalid,
/* 0xA4 */ dispatch_ldy_zpg,
/* 0xA5 */ dispatch_lda_zpg,
/* 0xA6 */ dispatch_ldx_zpg,
/* 0xA7 */ dispatch_invalid,
/* 0xA8 */ dispatch_tay_none,
/* 0xA9 */ dispatch_lda_imm,
/* 0xAA */ dispatch_tax_none,
/* 0xAB */ dispatch_invalid,
/* 0xAC */ dispatch_ldy_abs,
/* 0xAD */ dispatch_lda_abs,
/* 0xAE */ dispatch_ldx_abs,
/* 0xAF */ dispatch_invalid,
/* 0xB0 */ dispatch_bcs_rel,
/* 0xB1 */ dispatch_lda_ind_y,
/* 0xB2 */ dispatch_invalid,
/* 0xB3 */ dispatch_invalid,
/* 0xB4 */ dispatch_ldy_zpg_x,
/* 0xB5 */ dispatch_lda_zpg_x,
/* 0xB6 */ dispatch_ldx_zpg_y,
/* 0xB7 */ dispatch_invalid,
/* 0xB8 */ dispatch_clv_none,
/* 0xB9 */ dispatch_lda_abs_y,
/* 0xBA */ dispatch_tsx_none,
/* 0xBB */ dispatch_invalid,
/* 0xBC */ dispatch_ldy_abs_x,
/* 0xBD */ dispatch_lda_abs_x,
/* 0xBE */ dispatch_ldx_abs_y,
/* 0xBF */ dispatch_invalid,
/* 0xC0 */ dispatch_cpy_imm,
/* 0xC1 */ dispatch_cmp_ind_x,
/* 0xC2 */ dispatch_invalid,
/* 0xC3 */ dispatch_invalid,
/* 0xC4 */ dispatch_cpy_zpg,
/* 0xC5 */ dispatch_cmp_zpg,
/* 0xC6 */ dispatch_dec_zpg,
/* 0xC7 */ dispatch_invalid,
/* 0xC8 */ dispatch_iny_none,
/* 0xC9 */ dispatch_cmp_imm,
/* 0xCA */ dispatch_dex_none,
/* 0xCB */ dispatch_invalid,
/* 0xCC */ dispatch_cpy_abs,
/* 0xCD */ dispatch_cmp_abs,
/* 0xCE */ dispatch_dec_abs,
/* 0xCF */ dispatch_invalid,
/* 0xD0 */ dispatch_bne_rel,
/* 0xD1 */ dispatch_cmp_ind_y,
/* 0xD2 */ dispatch_invalid,
/* 0xD3 */ dispatch_invalid,
/* 0xD4 */ dispatch_invalid,
/* 0xD5 */ dispatch_cmp_zpg_x,
/* 0xD6 */ dispatch_dec_zpg_x,
/* 0xD7 */ dispatch_invalid,
/* 0xD8 */ dispatch_cld_none,
/* 0xD9 */ dispatch_cmp_abs_y,
/* 0xDA */ dispatch_invalid,
/* 0xDB */ dispatch_invalid,
/* 0xDC */ dispatch_invalid,
/* 0xDD */ dispatch_cmp_abs_x,
/* 0xDE */ dispatch_dec_abs_x,
/* 0xDF */ dispatch_invalid,
/* 0xE0 */ dispatch_cpx_imm,
/* 0xE1 */ dispatch_sbc_ind_x,
/* 0xE2 */ dispatch_invalid,
/* 0xE3 */ dispatch_invalid,
/* 0xE4 */ dispatch_cpx_zpg,
/* 0xE5 */ dispatch_sbc_zpg,
/* 0xE6 */ dispatch_inc_zpg,
/* 0xE7 */ dispatch_invalid,
/* 0xE8 */ dispatch_inx_none,
/* 0xE9 */ dispatch_sbc_imm,
/* 0xEA */ dispatch_nop_none,
/* 0xEB */ dispatch_invalid,
/* 0xEC */ dispatch_cpx_abs,
/* 0xED */ dispatch_sbc_abs,
/* 0xEE */ dispatch_inc_abs,
/* 0xEF */ dispatch_invalid,
/* 0xF0 */ dispatch_beq_rel,
/* 0xF1 */ dispatch_sbc_ind_y,
/* 0xF2 */ dispatch_invalid,
/* 0xF3 */ dispatch_invalid,
/* 0xF4 */ dispatch_invalid,
/* 0xF5 */ dispatch_sbc_zpg_x,
/* 0xF6 */ dispatch_inc_zpg_x,
/* 0xF7 */ dispatch_invalid,
/* 0xF8 */ dispatch_sed_none,
/* 0xF9 */ dispatch_sbc_abs_y,
/* 0xFA */ dispatch_invalid,
/* 0xFB */ dispatch_invalid,
/* 0xFC */ dispatch_invalid,
/* 0xFD */ dispatch_sbc_abs_x,
/* 0xFE */ dispatch_inc_abs_x,
/* 0xFF */ dispatch_invalid,
};

