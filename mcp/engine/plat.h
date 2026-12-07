#ifndef __PNES_TAS_PLAT_H_DEF__
#define __PNES_TAS_PLAT_H_DEF__

//
// What the engine and its tests need from the OS. On Linux this is plain POSIX; on Windows
// the same names are provided by plat_win.c, so the code using them stays the same.
//

#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#if defined(PNES_WIN)

#include <corecrt_io.h> // <io.h> would find libpnes/io.h
#include <direct.h>
#include <malloc.h>
#include <string.h>

// Threads: the subset of pthreads search.c uses (SRW locks and condition variables).
typedef void *pthread_t;
typedef struct { void *p; } pthread_mutex_t;
typedef struct { void *p; } pthread_cond_t;
typedef struct { void *p; } pthread_once_t;
#define PTHREAD_ONCE_INIT { NULL }

int pthread_mutex_init(pthread_mutex_t *m, const void *attr);
int pthread_mutex_lock(pthread_mutex_t *m);
int pthread_mutex_unlock(pthread_mutex_t *m);
int pthread_cond_init(pthread_cond_t *c, const void *attr);
int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m);
int pthread_cond_broadcast(pthread_cond_t *c);
int pthread_once(pthread_once_t *once, void (*fn)(void));
int pthread_create(pthread_t *t, const void *attr, void *(*fn)(void *), void *arg);
int pthread_join(pthread_t t, void **ret);

// Time.
#define CLOCK_MONOTONIC 1
int clock_gettime(int clock, struct timespec *ts);
int nanosleep(const struct timespec *ts, struct timespec *rem);
int usleep(unsigned int usec);

// unistd.h and friends.
#define _SC_NPROCESSORS_ONLN 1
long sysconf(int name);

#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define R_OK 4
#define dup(fd)				_dup(fd)
#define dup2(from, to)		_dup2(from, to)
#define fdopen(fd, mode)	_fdopen(fd, mode)
#define access(path, mode)	_access(path, mode)
#define rmdir(path)			_rmdir(path)
#define strtok_r(s, d, p)	strtok_s(s, d, p)

long long getline(char **line, size_t *cap, FILE *f);
char *mkdtemp(char *tmpl);

static inline void *plat_aligned_alloc(size_t align, size_t size)
{
	return _aligned_malloc(size, align);
}

static inline void plat_aligned_free(void *p)
{
	_aligned_free(p);
}

// Pipes are text mode by default: keep the protocol byte exact.
void plat_binary_stream(FILE *f);

// Memory for compiled code: writable until sealed, executable after.
void *plat_code_alloc(size_t size);
bool plat_code_seal(void *code, size_t size);
void plat_code_free(void *code, size_t size);

#else

#include <pthread.h>
#include <unistd.h>
#include <sys/mman.h>

static inline void *plat_aligned_alloc(size_t align, size_t size)
{
	return aligned_alloc(align, size);
}

static inline void plat_aligned_free(void *p)
{
	free(p);
}

static inline void plat_binary_stream(FILE *f)
{
	(void)f;
}

static inline void *plat_code_alloc(size_t size)
{
	void *code = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return (MAP_FAILED == code) ? NULL : code;
}

static inline bool plat_code_seal(void *code, size_t size)
{
	return 0 == mprotect(code, size, PROT_READ | PROT_EXEC);
}

static inline void plat_code_free(void *code, size_t size)
{
	munmap(code, size);
}

#endif

#endif // __PNES_TAS_PLAT_H_DEF__
