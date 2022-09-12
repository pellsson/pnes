#include "pnes.h"
#include "mapper.h"
#include "io.h"

pnes_state_t *pnes = NULL;

extern void jit_find_branch(void);
extern void jit_exit_requested(void);

typedef enum int_type
{
	int_type_nmi,
	int_type_rst,
	int_type_brk,
	int_type_irq
}
int_type_t;

static const u16 int_vectors[] = { 0xFFFA, 0xFFFC, 0xFFFE, 0xFFFE };

pnes_inline static void push(u8 v)
{
	pnes->ram[0x100 | pnes->sp--] = v;
}

pnes_inline static void interrupt(int_type_t type)
{
	if(int_type_rst != type)
	{
		push(pnes->pc >> 8);
		push(pnes->pc & 0xFF);
		push(pnes->status | PNES_FLAG_X | ((int_type_brk == type) ? PNES_FLAG_B : 0));
	}
	pnes->status |= PNES_FLAG_I;
	pnes->pc = pnes_read_u16(int_vectors[type]);
}

u8 pnes_read_u8(u16 addr)
{
	const page_info_t * const pg = pnes->page_table + (addr >> PAGE_SHIFT);

	if(pnes_unlikely(PAGE_FLAG_IO_READ & pg->flags))
	{
		return pg->io_read(addr);
	}
	return pg->data[addr & PAGE_OFFSET_MASK];
}

u16 pnes_read_u16(u16 addr)
{
	return ((u16)pnes_read_u8(addr)) | (((u16)pnes_read_u8(addr + 1)) << 8);
}

void pnes_write_u8(u16 addr, u8 v)
{
	const page_info_t * const pg = pnes->page_table + (addr >> PAGE_SHIFT);

	if(pnes_unlikely(PAGE_FLAG_IO_WRITE & pg->flags))
	{
		pg->io_write(addr, v);
		return;
	}

	pg->data[addr & PAGE_OFFSET_MASK] = v;
}

void pnes_raise_brk(void)
{
	interrupt(int_type_brk);
}

void pnes_power(void)
{
	pnes->status = 0;
	pnes->a = pnes->x = pnes->y = pnes->sp = 0;

	interrupt(int_type_rst);
}

bool pnes_initialize(void)
{
	if(NULL == (pnes = malloc(sizeof(*pnes))))
	{
		return false;
	}

	memset(pnes, 0, sizeof(*pnes));

	pnes->exec = pheap_create(PHEAP_FLAG_EXEC);

	if(NULL == pnes->exec)
	{
		free(pnes);
		goto cleanup;
	}

	pnes->mapper_id = 0;
	pnes->num_prg_banks = 1;
	pnes->jit_func_find_branch = (void *)jit_find_branch;
	pnes->jit_func_exit_requested = (void *)jit_exit_requested;

	for(u32 i = 0; i < 4; ++i)
	{
		pnes->page_table[pnes_page_idx(0x800 * i)].flags = PAGE_FLAG_FIXED;
		pnes->page_table[pnes_page_idx(0x800 * i)].io_read = 0;
		pnes->page_table[pnes_page_idx(0x800 * i)].io_write = 0;
		pnes->page_table[pnes_page_idx(0x800 * i)].data = pnes->ram;
	}

	pnes->page_table[pnes_page_idx(0x2000)].flags = PAGE_FLAG_FIXED | PAGE_FLAG_IO_WRITE | PAGE_FLAG_IO_READ;
	pnes->page_table[pnes_page_idx(0x2000)].io_read = ppu_read_u8;
	pnes->page_table[pnes_page_idx(0x2000)].io_write = ppu_write_u8;
	pnes->page_table[pnes_page_idx(0x2000)].data = 0;

	pnes->page_table[pnes_page_idx(0x6000)].flags = PAGE_FLAG_FIXED;
	pnes->page_table[pnes_page_idx(0x6000)].io_read = 0;
	pnes->page_table[pnes_page_idx(0x6000)].io_write = 0;
	pnes->page_table[pnes_page_idx(0x6000)].data = pnes->ex_ram;

	if(!io_initialize())
	{
		pnes_errorf("Unable to initialize IO-subsystem...\n");
		goto cleanup;
	}

	if(!mapper_initialize())
	{
		pnes_errorf("Unable to initialize mapper...\n");
		goto cleanup;
	}

	mapper_initialize();

	pnes_power();

	return true;
cleanup:
	if(pnes)
	{
		if(pnes->exec)
		{
			pheap_destory(pnes->exec);
		}
		free(pnes);
	}
	return false;
}

void pnes_dump(void)
{
	u32 i = 0;
	decode_t d;
	const char *disasm = decode_at_get_disasm(&d, pnes->pc);
	printf("[CPU] %04X: ", pnes->pc);

	for(i = 0; i < 3; ++i)
	{
		if(i < d.size)
		{
			printf("%02X ", pnes_read_u8((u16)(pnes->pc + i)));
		}
		else
		{
			printf("   ");
		}
	}

	printf("%s", disasm);

	if(strlen(disasm) < 12)
	{
		for(i = 0; i < 12 - strlen(disasm); ++i)
		{
			putchar(' ');
		}
	}
	printf(" ; A: %02X, X: %02X, Y: %02X, SP: %04X, P: %02X\n",
		pnes->a, pnes->x, pnes->y, 0x100 | pnes->sp, pnes->status);
}

