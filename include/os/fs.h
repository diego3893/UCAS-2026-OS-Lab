#ifndef INCLUDE_FS_H_
#define INCLUDE_FS_H_

#include <type.h>

#define FS_ROOT_INODE 1U

void fs_init(uint64_t swap_end_sector);

long do_mkfs(void);
long do_statfs(void);
long do_cd(uintptr_t user_path);
long do_mkdir(uintptr_t user_path);
long do_rmdir(uintptr_t user_path);
long do_ls(uintptr_t user_path, long detail);

#define FS_FD_COUNT 16

#define FS_ACCESS_READ  1
#define FS_ACCESS_WRITE 2

typedef struct{
    uint32_t inode;
    long access;
    uint64_t read_pos;
    uint64_t write_pos;
    int last_write; // 最近一次成功的读写是否为写，实现SEEK_CUR
}fs_fd_t;

long do_touch(uintptr_t user_path);
long do_cat(uintptr_t user_path);
long do_open(uintptr_t user_path, long access);
long do_read(long fd, uintptr_t user_buffer, long count);
long do_write(long fd, uintptr_t user_buffer, long count);
long do_close(long fd);

long do_ln(uintptr_t old_path, uintptr_t new_path);
long do_rm(uintptr_t user_path);
long do_lseek(long fd, long offset, long whence);
void fs_close_all(fs_fd_t files[FS_FD_COUNT]);

void fs_timer(void);
long do_vm_apply(void);
long do_sync(void);

#endif