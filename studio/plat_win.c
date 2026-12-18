#define _CRT_RAND_S // rand_s, before <stdlib.h>

#include "plat.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

u64 plat_get_ms(void)
{
	return (u64)GetTickCount64();
}

bool plat_file_exists(const char *path)
{
	const DWORD attr = GetFileAttributesA(path);
	return (INVALID_FILE_ATTRIBUTES != attr) && (0 == (attr & FILE_ATTRIBUTE_DIRECTORY));
}

bool plat_dir_exists(const char *path)
{
	const DWORD attr = GetFileAttributesA(path);
	return (INVALID_FILE_ATTRIBUTES != attr) && (0 != (attr & FILE_ATTRIBUTE_DIRECTORY));
}

bool plat_mkdir_p(const char *path)
{
	char tmp[1024];
	const size_t len = strlen(path);
	if((0 == len) || (len >= sizeof(tmp)))
	{
		return false;
	}
	memcpy(tmp, path, len + 1);
	for(char *p = tmp + 1; *p; ++p)
	{
		if(('/' == *p) || ('\\' == *p))
		{
			const char saved = *p;
			*p = 0;
			if(!((2 == (p - tmp)) && (':' == tmp[1])))
			{
				CreateDirectoryA(tmp, NULL);
			}
			*p = saved;
		}
	}
	return CreateDirectoryA(tmp, NULL) || (ERROR_ALREADY_EXISTS == GetLastError());
}

bool plat_remove_file(const char *path)
{
	return DeleteFileA(path) || (ERROR_FILE_NOT_FOUND == GetLastError()) || (ERROR_PATH_NOT_FOUND == GetLastError());
}

bool plat_rmdir_rf(const char *path)
{
	const DWORD attr = GetFileAttributesA(path);
	if(INVALID_FILE_ATTRIBUTES == attr)
	{
		return true;
	}
	if(0 == (attr & FILE_ATTRIBUTE_DIRECTORY))
	{
		return 0 != DeleteFileA(path);
	}

	char pattern[1024];
	snprintf(pattern, sizeof(pattern), "%s\\*", path);
	WIN32_FIND_DATAA fd;
	HANDLE h = FindFirstFileA(pattern, &fd);
	bool ok = true;
	if(INVALID_HANDLE_VALUE != h)
	{
		do
		{
			if((0 == strcmp(fd.cFileName, ".")) || (0 == strcmp(fd.cFileName, "..")))
			{
				continue;
			}
			char child[1024];
			snprintf(child, sizeof(child), "%s\\%s", path, fd.cFileName);
			ok = plat_rmdir_rf(child) && ok;
		}
		while(FindNextFileA(h, &fd));
		FindClose(h);
	}
	return (0 != RemoveDirectoryA(path)) && ok;
}

bool plat_open_dir(const char *path)
{
	char native[1536];
	snprintf(native, sizeof(native), "%s", path);
	for(char *p = native; *p; ++p)
	{
		if('/' == *p)
		{
			*p = '\\';
		}
	}
	return (INT_PTR)ShellExecuteA(NULL, "open", native, NULL, NULL, SW_SHOWNORMAL) > 32;
}

bool plat_read_file(const char *path, char **out_buf, size_t *out_len)
{
	*out_buf = NULL;
	if(out_len)
	{
		*out_len = 0;
	}
	FILE *fp = fopen(path, "rb");
	if(!fp)
	{
		return false;
	}
	if(0 != fseek(fp, 0, SEEK_END))
	{
		fclose(fp);
		return false;
	}
	const long sz = ftell(fp);
	if((sz < 0) || (0 != fseek(fp, 0, SEEK_SET)))
	{
		fclose(fp);
		return false;
	}
	char *buf = malloc((size_t)sz + 1);
	if(!buf)
	{
		fclose(fp);
		return false;
	}
	const bool ok = (0 == sz) || (1 == fread(buf, (size_t)sz, 1, fp));
	fclose(fp);
	if(!ok)
	{
		free(buf);
		return false;
	}
	buf[sz] = 0;
	*out_buf = buf;
	if(out_len)
	{
		*out_len = (size_t)sz;
	}
	return true;
}

bool plat_write_file_atomic(const char *path, const void *data, size_t len)
{
	char tmp[1088];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *fp = fopen(tmp, "wb");
	if(!fp)
	{
		return false;
	}
	const bool ok = ((0 == len) || (1 == fwrite(data, len, 1, fp))) && (0 == fclose(fp));
	if(!ok)
	{
		DeleteFileA(tmp);
		return false;
	}
	return 0 != MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
}

bool plat_move_file(const char *src, const char *dst)
{
	return 0 != MoveFileA(src, dst);
}

bool plat_copy_file(const char *src, const char *dst)
{
	char *buf = NULL;
	size_t len = 0;
	if(!plat_read_file(src, &buf, &len))
	{
		return false;
	}
	const bool ok = plat_write_file_atomic(dst, buf, len);
	free(buf);
	return ok;
}

bool plat_getcwd(char *out, size_t size)
{
	return NULL != _getcwd(out, (int)size);
}

bool plat_find_exe(const char *name, char *out_path, size_t out_size)
{
	static const char *const exts[] = { ".exe", ".cmd", ".bat", "" };
	for(size_t i = 0; i < (sizeof(exts) / sizeof(exts[0])); ++i)
	{
		char buf[1024];
		const DWORD n = SearchPathA(NULL, name, exts[i][0] ? exts[i] : NULL, (DWORD)sizeof(buf), buf, NULL);
		if((n > 0) && (n < sizeof(buf)))
		{
			snprintf(out_path, out_size, "%s", buf);
			return true;
		}
	}
	return false;
}

static int cmp_dirent(const void *a, const void *b)
{
	const plat_dirent_t *da = (const plat_dirent_t *)a;
	const plat_dirent_t *db = (const plat_dirent_t *)b;
	if(da->is_dir != db->is_dir)
	{
		return da->is_dir ? -1 : 1;
	}
	return _stricmp(da->name, db->name);
}

int plat_list_dir(const char *dir, plat_dirent_t *out, int max_out)
{
	char pattern[1024];
	snprintf(pattern, sizeof(pattern), "%s\\*", dir);
	WIN32_FIND_DATAA fd;
	HANDLE h = FindFirstFileA(pattern, &fd);
	if(INVALID_HANDLE_VALUE == h)
	{
		return 0;
	}
	int n = 0;
	do
	{
		if((0 == strcmp(fd.cFileName, ".")) || (0 == strcmp(fd.cFileName, "..")))
		{
			continue;
		}
		snprintf(out[n].name, sizeof(out[n].name), "%s", fd.cFileName);
		out[n].is_dir = 0 != (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
		out[n].size = out[n].is_dir ? 0 : (((u64)fd.nFileSizeHigh << 32) | (u64)fd.nFileSizeLow);
		++n;
	}
	while((n < max_out) && FindNextFileA(h, &fd));
	FindClose(h);
	if(n > 1)
	{
		qsort(out, (size_t)n, sizeof(*out), cmp_dirent);
	}
	return n;
}

u64 plat_file_mtime_ms(const char *path)
{
	WIN32_FILE_ATTRIBUTE_DATA data;
	if(!GetFileAttributesExA(path, GetFileExInfoStandard, &data))
	{
		return 0;
	}
	ULARGE_INTEGER ui;
	ui.LowPart = data.ftLastWriteTime.dwLowDateTime;
	ui.HighPart = data.ftLastWriteTime.dwHighDateTime;
	return (u64)(ui.QuadPart / 10000ULL);
}

bool plat_random_bytes(u8 *buf, size_t len)
{
	for(size_t i = 0; i < len;)
	{
		unsigned int v = 0;
		if(0 != rand_s(&v))
		{
			return false;
		}
		for(int b = 0; (b < 4) && (i < len); ++b, ++i)
		{
			buf[i] = (u8)(v >> (b * 8));
		}
	}
	return true;
}

bool plat_instance_lock(const char *path)
{
	// Opened with no sharing, so a second open fails for as long as this handle lives: it is never closed.
	const HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	return INVALID_HANDLE_VALUE != h;
}

#define PTY_RING_SIZE 65536

struct plat_pty
{
	HPCON hpc;
	HANDLE pipe_in_w;
	HANDLE pipe_out_r;
	HANDLE proc;
	HANDLE thread;
	HANDLE reader;
	CRITICAL_SECTION cs;
	u8 ring[PTY_RING_SIZE];
	u32 head;
	u32 tail;
	bool eof;
	bool exited;
	int exit_code;
};

static DWORD WINAPI pty_reader_thread(LPVOID arg)
{
	plat_pty_t *p = (plat_pty_t *)arg;
	u8 tmp[4096];
	for(;;)
	{
		DWORD got = 0;
		if(!ReadFile(p->pipe_out_r, tmp, sizeof(tmp), &got, NULL) || (0 == got))
		{
			EnterCriticalSection(&p->cs);
			p->eof = true;
			LeaveCriticalSection(&p->cs);
			break;
		}
		DWORD off = 0;
		while(off < got)
		{
			EnterCriticalSection(&p->cs);
			const u32 used = p->head - p->tail;
			const u32 avail = PTY_RING_SIZE - used;
			if(avail > 0)
			{
				const DWORD take = ((got - off) < avail) ? (got - off) : (DWORD)avail;
				for(DWORD i = 0; i < take; ++i)
				{
					p->ring[(p->head + i) & (PTY_RING_SIZE - 1)] = tmp[off + i];
				}
				p->head += take;
				off += take;
				LeaveCriticalSection(&p->cs);
			}
			else
			{
				LeaveCriticalSection(&p->cs);
				Sleep(1);
			}
		}
	}
	return 0;
}

static bool ends_with_ci(const char *s, const char *suf)
{
	const size_t sl = strlen(s), fl = strlen(suf);
	return (sl >= fl) && (0 == _stricmp(s + sl - fl, suf));
}

static void append_quoted_arg(char *dst, size_t cap, size_t *len, const char *arg)
{
	const bool need_q = (0 == arg[0]) || (NULL != strpbrk(arg, " \t\n\v\""));
	if((*len > 0) && (*len + 1 < cap))
	{
		dst[(*len)++] = ' ';
	}
	if(need_q && (*len + 1 < cap))
	{
		dst[(*len)++] = '"';
	}
	for(const char *p = arg; *p; ++p)
	{
		if('"' == *p)
		{
			if(*len + 2 < cap)
			{
				dst[(*len)++] = '\\';
				dst[(*len)++] = '"';
			}
		}
		else if(*len + 1 < cap)
		{
			dst[(*len)++] = *p;
		}
	}
	if(need_q && (*len + 1 < cap))
	{
		dst[(*len)++] = '"';
	}
	dst[*len] = 0;
}

plat_pty_t *plat_pty_spawn(const char *const *argv, const char *cwd, const char *const *env_kv, int cols, int rows)
{
	HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL;
	HPCON hpc = NULL;
	LPPROC_THREAD_ATTRIBUTE_LIST attr_list = NULL;
	plat_pty_t *p = NULL;
	wchar_t *wcmd = NULL;
	wchar_t *wcwd = NULL;

	if(!CreatePipe(&in_r, &in_w, NULL, 0) || !CreatePipe(&out_r, &out_w, NULL, 0))
	{
		goto fail;
	}

	COORD sz;
	sz.X = (SHORT)(cols > 0 ? cols : 80);
	sz.Y = (SHORT)(rows > 0 ? rows : 24);
	if(FAILED(CreatePseudoConsole(sz, in_r, out_w, 0, &hpc)))
	{
		goto fail;
	}
	CloseHandle(in_r);
	CloseHandle(out_w);
	in_r = out_w = NULL;

	SIZE_T attr_size = 0;
	InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
	attr_list = malloc(attr_size);
	if(!attr_list || !InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size)
		|| !UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof(hpc), NULL, NULL))
	{
		goto fail;
	}

	// Build command line; wrap .cmd/.bat in cmd.exe /c
	char cmdline[8192];
	size_t clen = 0;
	cmdline[0] = 0;
	char resolved[1024];
	const char *exe = argv[0];
	if(plat_find_exe(argv[0], resolved, sizeof(resolved)))
	{
		exe = resolved;
	}
	if(ends_with_ci(exe, ".cmd") || ends_with_ci(exe, ".bat"))
	{
		append_quoted_arg(cmdline, sizeof(cmdline), &clen, "cmd.exe");
		append_quoted_arg(cmdline, sizeof(cmdline), &clen, "/c");
	}
	append_quoted_arg(cmdline, sizeof(cmdline), &clen, exe);
	for(int i = 1; argv[i]; ++i)
	{
		append_quoted_arg(cmdline, sizeof(cmdline), &clen, argv[i]);
	}

	const int wcmd_n = MultiByteToWideChar(CP_UTF8, 0, cmdline, -1, NULL, 0);
	wcmd = malloc((size_t)wcmd_n * sizeof(wchar_t));
	if(!wcmd)
	{
		goto fail;
	}
	MultiByteToWideChar(CP_UTF8, 0, cmdline, -1, wcmd, wcmd_n);

	if(cwd && *cwd)
	{
		const int wcwd_n = MultiByteToWideChar(CP_UTF8, 0, cwd, -1, NULL, 0);
		wcwd = malloc((size_t)wcwd_n * sizeof(wchar_t));
		if(wcwd)
		{
			MultiByteToWideChar(CP_UTF8, 0, cwd, -1, wcwd, wcwd_n);
		}
	}

	// Apply requested env vars into current process temporarily (inherited by child)
	if(env_kv)
	{
		for(int i = 0; env_kv[i]; ++i)
		{
			const char *eq = strchr(env_kv[i], '=');
			if(eq)
			{
				char key[128];
				const size_t klen = (size_t)(eq - env_kv[i]);
				if(klen < sizeof(key))
				{
					memcpy(key, env_kv[i], klen);
					key[klen] = 0;
					SetEnvironmentVariableA(key, eq + 1);
				}
			}
		}
	}
	SetEnvironmentVariableA("TERM", "xterm-256color");
	SetEnvironmentVariableA("COLORTERM", "truecolor");

	STARTUPINFOEXW si;
	memset(&si, 0, sizeof(si));
	si.StartupInfo.cb = sizeof(si);
	si.lpAttributeList = attr_list;

	PROCESS_INFORMATION pi;
	memset(&pi, 0, sizeof(pi));
	if(!CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT, NULL, wcwd, &si.StartupInfo, &pi))
	{
		goto fail;
	}

	DeleteProcThreadAttributeList(attr_list);
	free(attr_list);
	free(wcmd);
	free(wcwd);

	p = calloc(1, sizeof(*p));
	if(!p)
	{
		TerminateProcess(pi.hProcess, 1);
		CloseHandle(pi.hProcess);
		CloseHandle(pi.hThread);
		ClosePseudoConsole(hpc);
		CloseHandle(in_w);
		CloseHandle(out_r);
		return NULL;
	}
	p->hpc = hpc;
	p->pipe_in_w = in_w;
	p->pipe_out_r = out_r;
	p->proc = pi.hProcess;
	p->thread = pi.hThread;
	InitializeCriticalSection(&p->cs);
	p->reader = CreateThread(NULL, 0, pty_reader_thread, p, 0, NULL);
	return p;

fail:
	if(attr_list)
	{
		DeleteProcThreadAttributeList(attr_list);
		free(attr_list);
	}
	free(wcmd);
	free(wcwd);
	if(hpc) ClosePseudoConsole(hpc);
	if(in_r) CloseHandle(in_r);
	if(in_w) CloseHandle(in_w);
	if(out_r) CloseHandle(out_r);
	if(out_w) CloseHandle(out_w);
	return NULL;
}

int plat_pty_read(plat_pty_t *p, u8 *buf, int cap)
{
	if(!p || (cap <= 0))
	{
		return 0;
	}
	EnterCriticalSection(&p->cs);
	const u32 used = p->head - p->tail;
	if(0 == used)
	{
		const bool eof = p->eof;
		LeaveCriticalSection(&p->cs);
		return eof ? -1 : 0;
	}
	const u32 take = ((u32)cap < used) ? (u32)cap : used;
	for(u32 i = 0; i < take; ++i)
	{
		buf[i] = p->ring[(p->tail + i) & (PTY_RING_SIZE - 1)];
	}
	p->tail += take;
	LeaveCriticalSection(&p->cs);
	return (int)take;
}

int plat_pty_write(plat_pty_t *p, const u8 *buf, int len)
{
	if(!p || !p->pipe_in_w || (len <= 0))
	{
		return 0;
	}
	DWORD written = 0;
	if(!WriteFile(p->pipe_in_w, buf, (DWORD)len, &written, NULL))
	{
		return 0;
	}
	return (int)written;
}

void plat_pty_resize(plat_pty_t *p, int cols, int rows)
{
	if(!p || !p->hpc || (cols <= 0) || (rows <= 0))
	{
		return;
	}
	COORD sz;
	sz.X = (SHORT)cols;
	sz.Y = (SHORT)rows;
	ResizePseudoConsole(p->hpc, sz);
}

bool plat_pty_alive(plat_pty_t *p, int *exit_code)
{
	if(!p)
	{
		return false;
	}
	if(!p->exited)
	{
		if(WAIT_OBJECT_0 == WaitForSingleObject(p->proc, 0))
		{
			DWORD code = 0;
			GetExitCodeProcess(p->proc, &code);
			p->exited = true;
			p->exit_code = (int)code;
		}
	}
	if(exit_code)
	{
		*exit_code = p->exit_code;
	}
	return !p->exited;
}

struct plat_task
{
	HANDLE thread;
	void (*fn)(void *arg);
	void *arg;
};

static DWORD WINAPI task_thread(LPVOID arg)
{
	plat_task_t *t = (plat_task_t *)arg;
	t->fn(t->arg);
	return 0;
}

plat_task_t *plat_task_start(void (*fn)(void *arg), void *arg)
{
	plat_task_t *t = calloc(1, sizeof(*t));
	if(!t)
	{
		return NULL;
	}
	t->fn = fn;
	t->arg = arg;
	if(NULL == (t->thread = CreateThread(NULL, 0, task_thread, t, 0, NULL)))
	{
		free(t);
		return NULL;
	}
	return t;
}

bool plat_task_done(plat_task_t *t)
{
	if(WAIT_OBJECT_0 != WaitForSingleObject(t->thread, 0))
	{
		return false;
	}
	CloseHandle(t->thread);
	free(t);
	return true;
}

void plat_task_join(plat_task_t *t)
{
	WaitForSingleObject(t->thread, INFINITE);
	CloseHandle(t->thread);
	free(t);
}

void plat_pty_close(plat_pty_t *p)
{
	if(!p)
	{
		return;
	}
	if(p->hpc)
	{
		ClosePseudoConsole(p->hpc);
		p->hpc = NULL;
	}
	if(p->pipe_in_w)
	{
		CloseHandle(p->pipe_in_w);
		p->pipe_in_w = NULL;
	}
	if(p->proc)
	{
		if(WAIT_TIMEOUT == WaitForSingleObject(p->proc, PLAT_PTY_CLOSE_GRACE_MS))
		{
			TerminateProcess(p->proc, 1);
			WaitForSingleObject(p->proc, 500);
		}
		CloseHandle(p->proc);
	}
	if(p->thread)
	{
		CloseHandle(p->thread);
	}
	if(p->pipe_out_r)
	{
		CloseHandle(p->pipe_out_r);
	}
	if(p->reader)
	{
		WaitForSingleObject(p->reader, 500);
		CloseHandle(p->reader);
	}
	DeleteCriticalSection(&p->cs);
	free(p);
}
