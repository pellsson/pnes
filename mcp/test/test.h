#ifndef __PNES_TAS_TEST_H_DEF__
#define __PNES_TAS_TEST_H_DEF__

#include <pnes.h>

extern u32 g_checks;
extern u32 g_failed;

#define CHECK(cond, ...) \
	do { \
		++g_checks; \
		if(!(cond)) \
		{ \
			++g_failed; \
			printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
			printf(__VA_ARGS__); \
			printf("\n"); \
		} \
	} while(0)

#define ROM "smb.nes"
#define REAL_MOVIE "happylee-smbwarpless.fm2"

void test_expr(void);

struct tas;
void test_debug(struct tas *t); // needs the scripted movie loaded
void test_search(struct tas *t);
void test_mapper(const char *tmp_dir); // loads its own ROMs: run it last

#endif // __PNES_TAS_TEST_H_DEF__
