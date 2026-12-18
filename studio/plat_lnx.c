#include "plat.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

u64 plat_get_ms(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return ((u64)tv.tv_sec * 1000) + ((u64)tv.tv_usec / 1000);
}

bool plat_file_exists(const char *path)
{
	struct stat st;
	return (0 == stat(path, &st)) && S_ISREG(st.st_mode);
}

bool plat_dir_exists(const char *path)
{
	struct stat st;
	return (0 == stat(path, &st)) && S_ISDIR(st.st_mode);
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
		if('/' == *p)
		{
			*p = 0;
			if((0 != mkdir(tmp, 0755)) && (EEXIST != errno))
			{
				return false;
			}
			*p = '/';
		}
	}
	return (0 == mkdir(tmp, 0755)) || (EEXIST == errno);
}

bool plat_remove_file(const char *path)
{
	return (0 == unlink(path)) || (ENOENT == errno);
}

bool plat_rmdir_rf(const char *path)
{
	struct stat st;
	if(0 != lstat(path, &st))
	{
		return (ENOENT == errno);
	}
	if(!S_ISDIR(st.st_mode))
	{
		return 0 == unlink(path);
	}
	DIR *d = opendir(path);
	if(!d)
	{
		return false;
	}
	bool ok = true;
	struct dirent *de;
	while(NULL != (de = readdir(d)))
	{
		if((0 == strcmp(de->d_name, ".")) || (0 == strcmp(de->d_name, "..")))
		{
			continue;
		}
		char child[1024];
		snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
		ok = plat_rmdir_rf(child) && ok;
	}
	closedir(d);
	return (0 == rmdir(path)) && ok;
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
		unlink(tmp);
		return false;
	}
	return 0 == rename(tmp, path);
}

bool plat_move_file(const char *src, const char *dst)
{
	return !plat_file_exists(dst) && !plat_dir_exists(dst) && (0 == rename(src, dst));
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
	return NULL != getcwd(out, size);
}

static bool is_exec_file(const char *path)
{
	struct stat st;
	return (0 == stat(path, &st)) && S_ISREG(st.st_mode) && (0 == access(path, X_OK));
}

bool plat_find_exe(const char *name, char *out_path, size_t out_size)
{
	if(strchr(name, '/'))
	{
		if(is_exec_file(name))
		{
			snprintf(out_path, out_size, "%s", name);
			return true;
		}
		return false;
	}

	const char *path_env = getenv("PATH");
	if(path_env)
	{
		const char *p = path_env;
		while(*p)
		{
			const char *colon = strchr(p, ':');
			const size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
			if(dlen > 0)
			{
				char cand[1024];
				snprintf(cand, sizeof(cand), "%.*s/%s", (int)dlen, p, name);
				if(is_exec_file(cand))
				{
					snprintf(out_path, out_size, "%s", cand);
					return true;
				}
			}
			if(!colon)
			{
				break;
			}
			p = colon + 1;
		}
	}

	// Fallback: ~/.local/bin in case desktop launch didn't inherit shell PATH
	const char *home = getenv("HOME");
	if(home)
	{
		char cand[1024];
		snprintf(cand, sizeof(cand), "%s/.local/bin/%s", home, name);
		if(is_exec_file(cand))
		{
			snprintf(out_path, out_size, "%s", cand);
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
	return strcmp(da->name, db->name);
}

int plat_list_dir(const char *dir, plat_dirent_t *out, int max_out)
{
	DIR *d = opendir(dir);
	if(!d)
	{
		return 0;
	}
	int n = 0;
	struct dirent *de;
	while((n < max_out) && (NULL != (de = readdir(d))))
	{
		if((0 == strcmp(de->d_name, ".")) || (0 == strcmp(de->d_name, "..")))
		{
			continue;
		}
		char full[1024];
		snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
		struct stat st;
		if(0 != stat(full, &st))
		{
			continue;
		}
		snprintf(out[n].name, sizeof(out[n].name), "%s", de->d_name);
		out[n].is_dir = S_ISDIR(st.st_mode);
		out[n].size = S_ISDIR(st.st_mode) ? 0 : (u64)st.st_size;
		++n;
	}
	closedir(d);
	if(n > 1)
	{
		qsort(out, (size_t)n, sizeof(*out), cmp_dirent);
	}
	return n;
}

u64 plat_file_mtime_ms(const char *path)
{
	struct stat st;
	if(0 != stat(path, &st))
	{
		return 0;
	}
	return ((u64)st.st_mtim.tv_sec * 1000) + ((u64)st.st_mtim.tv_nsec / 1000000);
}

bool plat_random_bytes(u8 *buf, size_t len)
{
	FILE *fp = fopen("/dev/urandom", "rb");
	if(!fp)
	{
		return false;
	}
	const bool ok = (0 == len) || (1 == fread(buf, len, 1, fp));
	fclose(fp);
	return ok;
}

bool plat_open_dir(const char *path)
{
	const pid_t pid = fork();
	if(pid < 0)
	{
		return false;
	}
	if(0 == pid)
	{
		// A child of a child, which nobody has to wait for. What it says goes nowhere.
		if(0 == fork())
		{
			const int nul = open("/dev/null", O_RDWR);
			if(nul >= 0)
			{
				dup2(nul, 0);
				dup2(nul, 1);
				dup2(nul, 2);
			}
			execlp("xdg-open", "xdg-open", path, (char *)NULL);
		}
		_exit(0);
	}
	int status = 0;
	waitpid(pid, &status, 0);
	return true;
}

bool plat_instance_lock(const char *path)
{
	const int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if(fd < 0)
	{
		return false;
	}
	if(0 != flock(fd, LOCK_EX | LOCK_NB))
	{
		close(fd);
		return false;
	}
	return true; // fd stays open on purpose: the lock is held for as long as it is
}

struct plat_pty
{
	int master_fd;
	pid_t child;
	bool exited;
	int exit_code;
};

plat_pty_t *plat_pty_spawn(const char *const *argv, const char *cwd, const char *const *env_kv, int cols, int rows)
{
	int master_fd = -1, slave_fd = -1;
	struct winsize ws;
	memset(&ws, 0, sizeof(ws));
	ws.ws_col = (unsigned short)(cols > 0 ? cols : 80);
	ws.ws_row = (unsigned short)(rows > 0 ? rows : 24);

	if(0 != openpty(&master_fd, &slave_fd, NULL, NULL, &ws))
	{
		return NULL;
	}

	const pid_t pid = fork();
	if(pid < 0)
	{
		close(master_fd);
		close(slave_fd);
		return NULL;
	}

	if(0 == pid)
	{
		close(master_fd);
		setsid();
		ioctl(slave_fd, TIOCSCTTY, 0);
		dup2(slave_fd, STDIN_FILENO);
		dup2(slave_fd, STDOUT_FILENO);
		dup2(slave_fd, STDERR_FILENO);
		if(slave_fd > STDERR_FILENO)
		{
			close(slave_fd);
		}
		if(cwd && *cwd)
		{
			if(0 != chdir(cwd))
			{
				_exit(126);
			}
		}
		setenv("TERM", "xterm-256color", 1);
		setenv("COLORTERM", "truecolor", 1);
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
						setenv(key, eq + 1, 1);
					}
				}
			}
		}
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}

	close(slave_fd);
	const int flags = fcntl(master_fd, F_GETFL, 0);
	if(flags >= 0)
	{
		fcntl(master_fd, F_SETFL, flags | O_NONBLOCK);
	}

	plat_pty_t *p = calloc(1, sizeof(*p));
	if(!p)
	{
		close(master_fd);
		kill(pid, SIGTERM);
		return NULL;
	}
	p->master_fd = master_fd;
	p->child = pid;
	return p;
}

int plat_pty_read(plat_pty_t *p, u8 *buf, int cap)
{
	if(!p || (p->master_fd < 0) || (cap <= 0))
	{
		return 0;
	}
	const ssize_t n = read(p->master_fd, buf, (size_t)cap);
	if(n > 0)
	{
		return (int)n;
	}
	if((n < 0) && ((EAGAIN == errno) || (EWOULDBLOCK == errno) || (EINTR == errno)))
	{
		return 0;
	}
	return -1;
}

int plat_pty_write(plat_pty_t *p, const u8 *buf, int len)
{
	if(!p || (p->master_fd < 0) || (len <= 0))
	{
		return 0;
	}
	int written = 0;
	while(written < len)
	{
		const ssize_t n = write(p->master_fd, buf + written, (size_t)(len - written));
		if(n > 0)
		{
			written += (int)n;
		}
		else if((n < 0) && (EINTR == errno))
		{
			continue;
		}
		else
		{
			break;
		}
	}
	return written;
}

void plat_pty_resize(plat_pty_t *p, int cols, int rows)
{
	if(!p || (p->master_fd < 0) || (cols <= 0) || (rows <= 0))
	{
		return;
	}
	struct winsize ws;
	memset(&ws, 0, sizeof(ws));
	ws.ws_col = (unsigned short)cols;
	ws.ws_row = (unsigned short)rows;
	ioctl(p->master_fd, TIOCSWINSZ, &ws);
}

bool plat_pty_alive(plat_pty_t *p, int *exit_code)
{
	if(!p)
	{
		return false;
	}
	if(!p->exited)
	{
		int status = 0;
		const pid_t r = waitpid(p->child, &status, WNOHANG);
		if(r == p->child)
		{
			p->exited = true;
			p->exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
		}
	}
	if(exit_code)
	{
		*exit_code = p->exit_code;
	}
	return !p->exited;
}

// Whether the child is done, without reaping it: its pid, which is its group's id too, stays taken.
static bool pty_child_done(pid_t pid)
{
	siginfo_t info;
	memset(&info, 0, sizeof(info));
	return (0 == waitid(P_PID, (id_t)pid, &info, WEXITED | WNOHANG | WNOWAIT)) && (0 != info.si_pid);
}

struct plat_task
{
	pthread_t thread;
	void (*fn)(void *arg);
	void *arg;
	int ended;
};

static void *task_thread(void *arg)
{
	plat_task_t *t = (plat_task_t *)arg;
	t->fn(t->arg);
	__atomic_store_n(&t->ended, 1, __ATOMIC_RELEASE);
	return NULL;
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
	if(0 != pthread_create(&t->thread, NULL, task_thread, t))
	{
		free(t);
		return NULL;
	}
	return t;
}

void plat_task_join(plat_task_t *t)
{
	pthread_join(t->thread, NULL);
	free(t);
}

bool plat_task_done(plat_task_t *t)
{
	if(0 == __atomic_load_n(&t->ended, __ATOMIC_ACQUIRE))
	{
		return false;
	}
	plat_task_join(t);
	return true;
}

void plat_pty_close(plat_pty_t *p)
{
	if(!p)
	{
		return;
	}
	if(p->master_fd >= 0)
	{
		close(p->master_fd);
		p->master_fd = -1;
	}
	if(!p->exited && (p->child > 0))
	{
		// The child leads its own process group (setsid at spawn), so the group is it and what it started:
		// an agent's MCP servers, and the engine of one in the middle of a search.
		kill(-p->child, SIGTERM);
		for(int i = 0; (i < (PLAT_PTY_CLOSE_GRACE_MS / 10)) && !pty_child_done(p->child); ++i)
		{
			usleep(10000);
		}
		kill(-p->child, SIGKILL);
		int status = 0;
		waitpid(p->child, &status, 0);
	}
	free(p);
}
