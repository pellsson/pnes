%ifndef __PNES_HYBRID_INC_DEF__
%define __PNES_HYBRID_INC_DEF__

struc u8
    .value resb 1
endstruc

struc u16
    .value resw 1
endstruc

struc u32
    .value resd 1
endstruc

struc u64
    .value resq 1
endstruc

struc s8
    .value resb 1
endstruc

struc s16
    .value resw 1
endstruc

struc s32
    .value resd 1
endstruc

struc s64
    .value resq 1
endstruc

struc enum
	.value resd 1
endstruc

struc ptr_t
    .value resq 1
endstruc

struc pheap_t
    .value resq 1
endstruc

struc ppu_addr_t
	.value resw 1
endstruc

struc pnes_on_frame
    .value resq 1
endstruc

%define mirroring_t enum

%define read_cb  ptr_t
%define write_cb ptr_t

%define PNES_CONST_DEF(name, v) name equ v
%define PNES_FLAG_DEF(name, v)  name equ v

%define PNES_STRUCT_START(name) struc name %+ _t
%define PNES_STRUCT_END(name)   endstruc

%define PNES_STRUCT_V(type, name)       PNES_STRUCT_V_N(type, name, 1)
%define PNES_STRUCT_V_N(type, name, N)  . %+ name resb (type %+ _size * N)
%define PNES_STRUCT_P(type, name)       PNES_STRUCT_V(ptr_t, name)
%define PNES_STRUCT_P_N(type, name, N)  PNES_STRUCT_V_N(ptr_t, name, N)

%ifdef PNES_X64
    %define PNES_STRUCT_V_X64(type, name)       PNES_STRUCT_V(type, name)
%else
    %define PNES_STRUCT_V_X64(type, name)
%endif

%endif ; __PNES_HYBRID_INC_DEF__

