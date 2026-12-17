bits 64

%include 'types.inc'
%include 'hybrid.inc'
%include '../pnes.hybrid'

%ifdef PNES_WIN
	%define arg0_reg rcx
	%define arg1_reg rdx

	%define pnes_reg rdi
	%define intclk_reg rbp
	%define intclk_reg32 ebp
%else
	%define arg0_reg rdi
	%define arg1_reg rsi

	%define pnes_reg rbp
	%define intclk_reg r15
	%define intclk_reg32 r15d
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

%define pnes_field(f) (pnes_state_t. %+ f - PNES_REG_BIAS)

global jit_find_branch
global jit_not_translated
global jit_exit
global jit_enter
global jit_exit_int_reason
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

jit_exit_requested:
		mov eax, JIT_EXIT_REQUESTED
		jmp jit_exit_no_pc

jit_exit_int_reason:
		mov eax, JIT_EXIT_INTERRUPT
		jmp jit_exit

jit_find_branch:
		movzx transfer_reg32, transfer_reg16
		mov rax, [pnes_reg + pnes_field(jit_entry_cur)]
		jmp [rax + transfer_reg*8]

jit_not_translated:
		mov eax, JIT_EXIT_NOT_TRANSLATED
jit_exit:
		mov word [pnes_reg + pnes_field(pc)], transfer_reg16
jit_exit_no_pc:
		mov byte [pnes_reg + pnes_field(sp)], sp_regb
		mov byte [pnes_reg + pnes_field(a)], a_regb
		mov byte [pnes_reg + pnes_field(x)], x_regb
		mov byte [pnes_reg + pnes_field(y)], y_regb
		mov dword [pnes_reg + pnes_field(intclk)], intclk_reg32
		pop rcx
		pop intclk_reg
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
		push intclk_reg
		push rcx ; maintain stack alignment.
		lea pnes_reg, [arg0_reg + PNES_REG_BIAS]
		movzx a_reg, byte [pnes_reg + pnes_field(a)]
		movzx x_reg, byte [pnes_reg + pnes_field(x)]
		movzx y_reg, byte [pnes_reg + pnes_field(y)]
		movzx sp_reg, byte [pnes_reg + pnes_field(sp)]
		or sp_reg, 0x100
		mov intclk_reg32, dword [pnes_reg + pnes_field(intclk)]
		jmp arg1_reg
