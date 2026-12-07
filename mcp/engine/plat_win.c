//
// Windows side of plat.h. Kept apart so windows.h stays out of the engine's headers.
//

#include "plat.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#include <fcntl.h>
#include <assert.h>

static_assert(sizeof(pthread_mutex_t) == sizeof(SRWLOCK), "pthread_mutex_t must hold an SRWLOCK");
static_assert(sizeof(pthread_cond_t) == sizeof(CONDITION_VARIABLE), "pthread_cond_t must hold a CONDITION_VARIABLE");
static_assert(sizeof(pthread_once_t) == sizeof(INIT_ONCE), "pthread_once_t must hold an INIT_ONCE");

// Linux gives every thread 8 MB of stack; the search workers are written against that.
#define THREAD_STACK_SIZE (8u << 20)

// ---------------------------------------------------------------------------------------
// Threads
// ---------------------------------------------------------------------------------------

int pthread_mutex_init(pthread_mutex_t *m, const void *attr)
{
	(void)attr;
	InitializeSRWLock((SRWLOCK *)m);
	return 0;
}

int pthread_mutex_lock(pthread_mutex_t *m)
{
	AcquireSRWLockExclusive((SRWLOCK *)m);
	return 0;
}

int pthread_mutex_unlock(pthread_mutex_t *m)
{
	ReleaseSRWLockExclusive((SRWLOCK *)m);
	return 0;
}

int pthread_cond_init(pthread_cond_t *c, const void *attr)
{
	(void)attr;
	InitializeConditionVariable((CONDITION_VARIABLE *)c);
	return 0;
}

int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m)
{
	return SleepConditionVariableSRW((CONDITION_VARIABLE *)c, (SRWLOCK *)m, INFINITE, 0) ? 0 : 1;
}

int pthread_cond_broadcast(pthread_cond_t *c)
{
	WakeAllConditionVariable((CONDITION_VARIABLE *)c);
	return 0;
}

static BOOL CALLBACK once_entry(PINIT_ONCE once, PVOID param, PVOID *context)
{
	(void)once;
	(void)context;
	(*(void (**)(void))param)();
	return TRUE;
}

int pthread_once(pthread_once_t *once, void (*fn)(void))
{
	return InitOnceExecuteOnce((INIT_ONCE *)once, once_entry, (PVOID)&fn, NULL) ? 0 : 1;
}

typedef struct thread_start
{
	void *(*fn)(void *);
	void *arg;
}
thread_start_t;

static unsigned __stdcall thread_entry(void *param)
{
	const thread_start_t start = *(thread_start_t *)param;
	free(param);
	start.fn(start.arg);
	return 0;
}

int pthread_create(pthread_t *t, const void *attr, void *(*fn)(void *), void *arg)
{
	thread_start_t *start = malloc(sizeof(*start));
	(void)attr;

	if(NULL == start)
	{
		return 1;
	}
	start->fn = fn;
	start->arg = arg;

	const uintptr_t h = _beginthreadex(NULL, THREAD_STACK_SIZE, thread_entry, start, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
	if(0 == h)
	{
		free(start);
		return 1;
	}
	*t = (pthread_t)h;
	return 0;
}

int pthread_join(pthread_t t, void **ret)
{
	if(WAIT_OBJECT_0 != WaitForSingleObject((HANDLE)t, INFINITE))
	{
		return 1;
	}
	CloseHandle((HANDLE)t);
	if(ret)
	{
		*ret = NULL; // thread results are not carried over: nothing uses them
	}
	return 0;
}

// ---------------------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------------------

int clock_gettime(int clock, struct timespec *ts)
{
	LARGE_INTEGER freq, now;
	(void)clock;

	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&now);
	ts->tv_sec = (time_t)(now.QuadPart / freq.QuadPart);
	ts->tv_nsec = (long)(((now.QuadPart % freq.QuadPart) * 1000000000ll) / freq.QuadPart);
	return 0;
}

int nanosleep(const struct timespec *ts, struct timespec *rem)
{
	(void)rem;
	Sleep((DWORD)((ts->tv_sec * 1000) + ((ts->tv_nsec + 999999) / 1000000)));
	return 0;
}

int usleep(unsigned int usec)
{
	Sleep((usec + 999) / 1000);
	return 0;
}

// ---------------------------------------------------------------------------------------
// The rest
// ---------------------------------------------------------------------------------------

long sysconf(int name)
{
	if(_SC_NPROCESSORS_ONLN == name)
	{
		return (long)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
	}
	return -1;
}

long long getline(char **line, size_t *cap, FILE *f)
{
	size_t len = 0;

	for(;;)
	{
		if((len + 2) > *cap)
		{
			const size_t grown = *cap ? (*cap * 2) : 256;
			char *p = realloc(*line, grown);
			if(NULL == p)
			{
				return -1;
			}
			*line = p;
			*cap = grown;
		}

		const int c = fgetc(f);
		if(EOF == c)
		{
			break;
		}
		(*line)[len++] = (char)c;
		if('\n' == c)
		{
			break;
		}
	}

	if(0 == len)
	{
		return -1;
	}
	(*line)[len] = 0;
	return (long long)len;
}

char *mkdtemp(char *tmpl)
{
	if((0 != _mktemp_s(tmpl, strlen(tmpl) + 1)) || (0 != _mkdir(tmpl)))
	{
		return NULL;
	}
	return tmpl;
}

void plat_binary_stream(FILE *f)
{
	_setmode(_fileno(f), _O_BINARY);
}

void *plat_code_alloc(size_t size)
{
	return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

bool plat_code_seal(void *code, size_t size)
{
	DWORD old;
	return (0 != VirtualProtect(code, size, PAGE_EXECUTE_READ, &old)) && (0 != FlushInstructionCache(GetCurrentProcess(), code, size));
}

void plat_code_free(void *code, size_t size)
{
	(void)size;
	VirtualFree(code, 0, MEM_RELEASE);
}
