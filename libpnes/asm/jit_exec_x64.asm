bits 64

%include 'types.inc'
%include 'hybrid.inc'
%include '../pnes.hybrid'

%ifdef PNES_WIN
	%define arg0_reg rcx
	%define arg1_reg rdx

	%define clobber0_reg rax
	%define clobber1_reg rcx
	%define clobber2_reg rdx
	;
	; These must ALL be in non-volatile registers and synced with jit_build_x64.c
	;
	%define a_reg rbx 
	%define x_reg r12
	%define y_reg r13
	%define sp_reg r14
	%define pnes_reg rdi
	; TODO XXX - Is this possible to deduce from the 64-bit registers with some magic yasm keyword?
	%define a_regb bl 
	%define x_regb r12b
	%define y_regb r13b
	%define sp_regb r14b
%else
	%define arg0_reg rdi
	%define arg1_reg rsi

	%define clobber0_reg rax
	%define clobber1_reg rcx
	%define clobber2_reg rdx

	%define a_reg rbx
	%define x_reg r12
	%define y_reg r13
	%define sp_reg r14
	%define pnes_reg r15

	%define a_regb bl
	%define x_regb r12b
	%define y_regb r13b
	%define sp_regb r14b
%endif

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
		mov edx, 0xB00BFACE
		%2 edx, ecx
		mov rax, [pnes_reg + pnes_state_t.jit_cache + rdx]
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
		mov rax, [pnes_reg + pnes_state_t.jit_cache + rdx]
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

jit_exit_requested:
		mov eax, JIT_EXIT_REQUESTED
		jmp jit_exit_no_pc

jit_find_branch:
		or edx, edx
		jge @@not_infinite
		mov eax, JIT_EXIT_INFINITE_LOOP
		jmp jit_exit
@@not_infinite:
		mov ecx, edx
		shr ecx, PAGE_SHIFT
		movzx ecx, byte [pnes_reg + rcx + pnes_state_t.addr_to_bank_id]
		mul_by_power2 ecx, JIT_SLOTS_PER_BANK
		mov eax, edx
		div_by_power2 eax, JIT_BUCKET_SIZE
		add eax, ecx
		mov rax, qword [pnes_reg + rax * 8 + pnes_state_t.jit_pages]
@@check_next:
		or rax, rax
		jz @@jit_exit_not_translated
		mov ecx, dword [rax + jit_page_t.addr]
		cmp ecx, edx
		jnz @@next_translated
		jmp [rax + jit_page_t.code]
@@next_translated:
		mov rax, [rax + jit_page_t.next]
		jmp @@check_next
@@jit_exit_not_translated:
		mov eax, JIT_EXIT_NOT_TRANSLATED
jit_exit:
		mov word [pnes_reg + pnes_state_t.pc], dx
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
