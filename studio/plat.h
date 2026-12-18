#ifndef __STUDIO_PLAT_H_DEF__
#define __STUDIO_PLAT_H_DEF__

#include <types.h>

#include <stdbool.h>
#include <stddef.h>

typedef struct plat_dirent
{
	char name[260];
	bool is_dir;
	u64 size;
}
plat_dirent_t;

typedef struct plat_pty plat_pty_t;

u64 plat_get_ms(void);
bool plat_file_exists(const char *path);
bool plat_dir_exists(const char *path);
bool plat_mkdir_p(const char *path);
bool plat_remove_file(const char *path);
bool plat_rmdir_rf(const char *path);
bool plat_copy_file(const char *src, const char *dst);
// To a name that is not taken. False, with the file where it was, if there is one of that name.
bool plat_move_file(const char *src, const char *dst);
bool plat_read_file(const char *path, char **out_buf, size_t *out_len);
bool plat_write_file_atomic(const char *path, const void *data, size_t len);
bool plat_getcwd(char *out, size_t size);
bool plat_find_exe(const char *name, char *out_path, size_t out_size);
int plat_list_dir(const char *dir, plat_dirent_t *out, int max_out);
u64 plat_file_mtime_ms(const char *path);
bool plat_random_bytes(u8 *buf, size_t len);
// Asks the desktop to show a directory. False if there was no one to ask: what the desktop then does is its own.
bool plat_open_dir(const char *path);

// Takes `path` as a lock that lasts as long as the process does: the OS drops it when the process ends,
// however it ends. False if another holder has it.
bool plat_instance_lock(const char *path);

// What takes a while runs on a thread of its own, so that the window goes on being one: fn(arg). NULL if there
// was no thread to be had. It is asked whether it has ended, or waited for: after either it is gone.
typedef struct plat_task plat_task_t;
plat_task_t *plat_task_start(void (*fn)(void *arg), void *arg);
bool plat_task_done(plat_task_t *t);
void plat_task_join(plat_task_t *t);

// Spawn a child command attached to a pseudo-terminal.
// argv is NULL-terminated; env_kv is optional NULL-terminated array of "KEY=VALUE" strings.
plat_pty_t *plat_pty_spawn(const char *const *argv, const char *cwd, const char *const *env_kv, int cols, int rows);
int plat_pty_read(plat_pty_t *p, u8 *buf, int cap);
int plat_pty_write(plat_pty_t *p, const u8 *buf, int len);
void plat_pty_resize(plat_pty_t *p, int cols, int rows);
bool plat_pty_alive(plat_pty_t *p, int *exit_code);
// Ends the child and everything it started: asked first, then killed once PLAT_PTY_CLOSE_GRACE_MS is up.
void plat_pty_close(plat_pty_t *p);

#define PLAT_PTY_CLOSE_GRACE_MS 2000

#endif
