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
bool plat_read_file(const char *path, char **out_buf, size_t *out_len);
bool plat_write_file_atomic(const char *path, const void *data, size_t len);
bool plat_getcwd(char *out, size_t size);
bool plat_find_exe(const char *name, char *out_path, size_t out_size);
int plat_list_dir(const char *dir, plat_dirent_t *out, int max_out);
u64 plat_file_mtime_ms(const char *path);

// Spawn a child command attached to a pseudo-terminal.
// argv is NULL-terminated; env_kv is optional NULL-terminated array of "KEY=VALUE" strings.
plat_pty_t *plat_pty_spawn(const char *const *argv, const char *cwd, const char *const *env_kv, int cols, int rows);
int plat_pty_read(plat_pty_t *p, u8 *buf, int cap);
int plat_pty_write(plat_pty_t *p, const u8 *buf, int len);
void plat_pty_resize(plat_pty_t *p, int cols, int rows);
bool plat_pty_alive(plat_pty_t *p, int *exit_code);
void plat_pty_close(plat_pty_t *p);

#endif
