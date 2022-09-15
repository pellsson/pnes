bits 64

%include 'types.inc'
%include 'hybrid.inc'
%include '../pnes.hybrid'

%ifdef PNES_WIN
	%define arg0_reg rcx
	%define arg1_reg rdx

	%define pnes_reg rdi
%else
	%define arg0_reg rdi
	%define arg1_reg rsi

	%define pnes_reg r15
%endif

%define a_reg rbx 
%define x_reg r12
%define y_reg r13
%define sp_reg r14

%define a_regb bl
%define x_regb r12b
%define y_regb r13b
%define sp_regb r14b

%define clobber0_reg rax
%define clobber1_reg rcx

%define memory_reg rcx
%define transfer_reg rdx
%define transfer_reg32 edx
%define transfer_reg16 dx


extern pnes

global jit_find_branch
global jit_exit
global jit_enter
global jit_prologue
global jit_prologue_end
global jit_exit_requested

%macro _divmul_by_pow2shift 3
	%assign shift 0
	%assign found 0
	%rep 64
		%if %3 & (1 << shift)
			%if found
				%error Size must be a power of two...
			%endif
			%if shift == 0
				%error You probably did something wrong? mul/div by 1?
			%endif
			%1 %2, shift
			%assign found 1
		%endif
		%assign shift shift+1
	%endrep
%endmacro

%macro mul_by_power2 2
	_divmul_by_pow2shift shl, %1, %2
%endmacro

%macro div_by_power2 2
	_divmul_by_pow2shift shr, %1, %2
%endmacro

%macro create_branch_template 2
	global bcc_epilogue_%1
	global bcc_epilogue_%1_end
	bcc_epilogue_%1:
		mov ecx, 0xB00BFACE
		mov transfer_reg32, 0xB00BFACE
		%2 transfer_reg32, ecx
		mov rax, [pnes_reg + pnes_state_t.jit_cache + transfer_reg]
		or rax, rax
		jz %%check_jit_table
		jmp rax
	%%check_jit_table:
		jmp [pnes_reg + pnes_state_t.jit_func_find_branch]
	bcc_epilogue_%1_end
%endmacro

global bcc_epilogue_size

bcc_epilogue_size: dd (bcc_epilogue_bne_end - bcc_epilogue_bne)

create_branch_template bne, cmovnz
create_branch_template beq, cmovz
create_branch_template bcc, cmovnc
create_branch_template bcs, cmovc
create_branch_template bpl, cmovns
create_branch_template bmi, cmovs
create_branch_template bvc, cmovno
create_branch_template bvs, cmovo

global jmp_epilogue
global jmp_epilogue_size

jmp_epilogue:
		mov rax, [pnes_reg + pnes_state_t.jit_cache + transfer_reg]
		or rax, rax
		jz @@check_jit_table
		jmp rax
	@@check_jit_table:
		jmp [pnes_reg + pnes_state_t.jit_func_find_branch]
jmp_epilogue_end:

jmp_epilogue_size: dd (jmp_epilogue_end - jmp_epilogue)


jit_prologue:
		cmp byte [pnes_reg + pnes_state_t.exit_status], 0
		jz @@gogo
		jmp [pnes_reg + pnes_state_t.jit_func_exit_requested]
@@gogo:
		; TODO XXX Add cycles and stuff here?
		; jit block emitted here
jit_prologue_end:

%macro access_page_table 1
		mov rax, memory_reg ; effective address
		shr rax, PAGE_SHIFT
		mul_by_power2 rax, page_info_t_size
		test qword [pnes_reg + (pnes_state_t.page_table + page_info_t.flags) + rax], %1
		je %%not_io
%%fix_io:
		int 3 ; Fix io access
		jmp %%fix_io
%%not_io:
		mov rax, [pnes_reg + (pnes_state_t.page_table + page_info_t.data) + rax]
		and memory_reg, PAGE_OFFSET_MASK
		add memory_reg, rax
%endmacro

global jit_read_page_table
global jit_read_page_table_end

global jit_write_page_table
global jit_write_page_table_end

jit_read_page_table:
		access_page_table PAGE_FLAG_IO_READ
jit_read_page_table_end:

jit_write_page_table:
		access_page_table PAGE_FLAG_IO_WRITE
jit_write_page_table_end:

jit_exit_requested:
		mov eax, JIT_EXIT_REQUESTED
		jmp jit_exit_no_pc

jit_find_branch:
		mov eax, transfer_reg32
		sub eax, JIT_ROM_SIZE
		jl @@jit_exit_not_translated
		div_by_power2 eax, JIT_BUCKET_SIZE
		mov ecx, transfer_reg32
		shr ecx, PAGE_SHIFT
		movzx ecx, byte [pnes_reg + rcx + pnes_state_t.addr_to_bank_id]
		mul_by_power2 ecx, JIT_SLOTS_PER_BANK
		add eax, ecx
		mov rax, qword [pnes_reg + rax * 8 + pnes_state_t.jit_pages]
@@check_next:
		or rax, rax
		jz @@jit_exit_not_translated
		mov ecx, dword [rax + jit_page_t.addr]
		cmp ecx, transfer_reg32
		jnz @@next_translated
		int 3
		; jmp [rax + jit_page_t.code]
@@next_translated:
		mov rax, [rax + jit_page_t.next]
		jmp @@check_next
@@jit_exit_not_translated:
		mov eax, JIT_EXIT_NOT_TRANSLATED
jit_exit:
		mov word [pnes_reg + pnes_state_t.pc], transfer_reg16
jit_exit_no_pc:
		mov byte [pnes_reg + pnes_state_t.a], a_regb
		mov byte [pnes_reg + pnes_state_t.x], x_regb
		mov byte [pnes_reg + pnes_state_t.y], y_regb
		mov byte [pnes_reg + pnes_state_t.sp], sp_regb
		pop rcx
		pop pnes_reg
		pop sp_reg
		pop y_reg
		pop x_reg
		pop a_reg
		ret

jit_enter:
		push a_reg
		push x_reg
		push y_reg
		push sp_reg
		push pnes_reg
		push rcx ; maintain stack alignment.
		mov pnes_reg, qword [rel pnes]
		movzx a_reg, byte [pnes_reg + pnes_state_t.a]
		movzx x_reg, byte [pnes_reg + pnes_state_t.x]
		movzx y_reg, byte [pnes_reg + pnes_state_t.y]
		movzx sp_reg, byte [pnes_reg + pnes_state_t.sp]
		jmp arg0_reg
