%include 'types.inc'
%include 'hybrid.inc'
%include '../pnes.hybrid'

extern pnes
global jit_exec

get_6502_flags:
	mov edx, 0
	mov eax, 0x40
	cmovo edx, eax	; edx = V
	setz al
	shl al, 0x01	; al = Z
	sahf
	and eax, 0x8100	; ah = NC
	or al, ah		; al = NZC
	or eax, edx		; al = NVZC
	retn

jit_exec:
		mov rax, [pnes + pnes_state.pc]
		sub rax, 0x8000
		jl @@cant_exec
		mul jit_page_size
		movzx r8, byte [pnes + pnes_state.prg_bank]
		shl r8, 15 ; *= 0x8000
		add r8, qword [(pnes + pnes_state.jit_pages)] 
		mov rax, [r8 + rax]
		and dword [rax + jit_page.flags], JIT_FLAG_FORCE_EMU
		jz @@cant_exec
		mov rax, qword [rax + jit_page.code]
		or rax, rax
		jnz @@do_exec
		sub rsp, 0x20
		call jit_translate
		add rsp, 0x20
		or rax, rax
		jz @@cant_exe
@@do_exec:
		call rax
		mov eax, JIT_EXEC_DONE
		retn
@@cant_exec:
		mov eax, JIT_EXEC_CANT_EXEC
		retn

jit_page_t * const jit = pnes.jit_pages + (pnes.prg_bank * 0x8000) + (addr - 0x8000);
	if(JIT_FLAG_FORCE_EMU & jit->flags)
	{
		// pnes_logf("Saw page before - FORCE EMULATOR\n");
		return false;
	}
	if(!translate_at(addr))
	{
		jit->flags |= JIT_FLAG_FORCE_EMU;
		return false;
	}
	return true;
}





