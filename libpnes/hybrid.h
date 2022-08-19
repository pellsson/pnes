#ifndef __PNES_HYBRID_H_DEF__
#define __PNES_HYBRID_H_DEF__

#define PNES_CONST_DEF(name, v) enum { name = v };
#define PNES_FLAG_DEF(name, v)	static const u32 name = v;

#define PNES_STRUCT_START(name)	typedef struct name {
#define PNES_STRUCT_END(name)	} name;

#define PNES_STRUCT_V(type, name)		type name;
#define PNES_STRUCT_V_N(type, name, N)	type name[N];
#define PNES_STRUCT_P(type, name)		type *name;
#define PNES_STRUCT_P_N(type, name, N)	type *name[N];

// TODO define only if we are targetting x64
#if PNES_X64
	#define PNES_STRUCT_V_X64(a, b) PNES_STRUCT_V(a, b)
#else
	#define PNES_STRUCT_V_X64(a, b)
#endif

#endif // __PNES_GENERICS_H_DEF__
