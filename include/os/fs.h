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
long do_ls(uintptr_t user_path);

#endif