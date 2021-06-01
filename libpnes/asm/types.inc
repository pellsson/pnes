%ifndef __PNES_SHARED_INC_DEF__
%define __PNES_SHARED_INC_DEF__

%ifdef PNES_WIN
	%define reg_arg_0 rcx
	%define reg_arg_1 rdx
	%define reg_arg_2 r8
	%define reg_arg_3 r9
%else
	%define reg_arg_0 rdi
	%define reg_arg_1 rsi
	%define reg_arg_2 rdx
	%define reg_arg_3 rcx
%endif

%endif ; __PNES_SHARED_INC_DEF__

