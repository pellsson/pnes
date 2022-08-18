#include "pnes.h"

#include "gen_decode.h"

pnes_inline static bool read_u8(u16 addr, u8 *p)
{
	if(addr < 0x2000)
	{
		*p = pnes->ram[addr & 0x7FF];
		return true;
	}
	else if(addr >= 0x4020)
	{
		*p = mapper_read_u8(addr);
		return true;
	}

	return false;
}

pnes_inline static bool read_u16(u16 addr, u16 *p)
{
	if(read_u8(addr, (u8 *)p))
	{
		if(read_u8(addr + 1, ((u8 *)p) + 1))
		{
			return true;
		}
	}
	return false;
}

bool decode_at(decode_t *dis, u16 addr)
{
	const opcode_t *op;
	u8 v;

	if(!read_u8(addr, &v))
	{
		return false;
	}
	else
	{
		op = opcodes + v;
	}
	dis->op = op;
	dis->addr.bank = pnes->addr_to_bank_id[addr >> BANK_ADDR_SHIFT];
	dis->addr.addr = addr;
	switch(op->oper)
	{
		case oper_none:
		case oper_acc:
			dis->size = 1;
			break;
		case oper_imm:
		case oper_ind_x:
		case oper_ind_y:
		case oper_zpg:
		case oper_zpg_x:
		case oper_zpg_y:
		{
			if(!read_u8(addr + 1, &dis->operand.as_u8))
			{
				return false;
			}
			dis->size = 2;
		}
		break;
		case oper_rel:
		{
			if(!read_u8(addr + 1, &v))
			{
				return false;
			}
			dis->operand.as_u16 = (u16)(dis->addr.addr + 2 + ((s8)v));
			dis->size = 2;
		}
		break;

		case oper_abs:
		case oper_abs_x:
		case oper_abs_y:
		case oper_ind:
		case oper_jmp:
		{
			if(!read_u16(addr + 1, &dis->operand.as_u16))
			{
				return false;
			}
			dis->size = 3;
		}
		break;
		default:
			pnes_errorf("Impossible operand...?\n");
			return false;

	}

	return true;
}

static char disasm_buf[128];

const char *decode_get_disasm(const decode_t *dis)
{
	const char *tmp = "";
	const opcode_t * const op = dis->op;

	if(mnem_invalid == op->mnem)
	{
		return "INV";
	}
	switch(op->oper)
	{
		case oper_none:
			strcpy(disasm_buf, mnem_str[op->mnem]);
			break;
		case oper_acc:
			snprintf(disasm_buf, sizeof(disasm_buf), "%s A",
				mnem_str[op->mnem]);
			break;
		case oper_imm:
			snprintf(disasm_buf, sizeof(disasm_buf), "%s #$%02X",
				mnem_str[op->mnem], dis->operand.as_u8);
			break;
		case oper_zpg_x: tmp = ",X"; goto do_zpg;
		case oper_zpg_y: tmp = ",Y"; goto do_zpg;
		case oper_zpg:
			do_zpg:
			snprintf(disasm_buf, sizeof(disasm_buf), "%s $%02X%s",
				mnem_str[op->mnem], dis->operand.as_u8, tmp);
			break;
		case oper_ind_x:
			snprintf(disasm_buf, sizeof(disasm_buf), "%s ($%02X,X)",
				mnem_str[op->mnem], dis->operand.as_u8);
			break;
		case oper_ind_y:
			snprintf(disasm_buf, sizeof(disasm_buf), "%s ($%02X),Y",
				mnem_str[op->mnem], dis->operand.as_u8);
			break;
		case oper_rel:
			snprintf(disasm_buf, sizeof(disasm_buf), "%s $%04X",
				mnem_str[op->mnem], dis->operand.as_u16);
			break;
		case oper_abs_x: tmp = ",X"; goto do_abs;
		case oper_abs_y: tmp = ",Y"; goto do_abs;
		case oper_abs:
			do_abs:
			snprintf(disasm_buf, sizeof(disasm_buf), "%s $%04X%s",
				mnem_str[op->mnem], dis->operand.as_u16, tmp);
			break;
		case oper_ind:
			snprintf(disasm_buf, sizeof(disasm_buf), "%s ($%04X)",
				mnem_str[op->mnem], dis->operand.as_u16);
			break;
		case oper_jmp:
			snprintf(disasm_buf, sizeof(disasm_buf), "%s $%04X",
				mnem_str[op->mnem], dis->operand.as_u16);
			break;
		default:
			pnes_errorf("Unsupported operand...? Fix your shitty code\n");
			return NULL;
	}

	return disasm_buf;
}

const char *decode_at_get_disasm(decode_t *dis, u16 addr)
{
	if(!decode_at(dis, addr))
	{
		return NULL;
	}

	return decode_get_disasm(dis);
}

