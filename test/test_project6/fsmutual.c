#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "vm_policy.h"

#define TEST_DIRECTORY "p6mutual"
#define BLOCK_BYTES 4096
#define DIRECT_BLOCKS 12
#define INDEX_ENTRIES (BLOCK_BYTES/sizeof(uint32_t))
#define IO_BYTES (2*BLOCK_BYTES+1)
#define LARGE_OFFSET (128*1024*1024)
#define CACHE_CASE 7
#define SAVED_POLICY "switch.vm"
#define OLD_NAME "switch.old"
#define NEW_NAME "switch.new"

#define CHECK(condition) do{ \
    if(!(condition)){ \
        printf("FAIL line %d: %s\n", __LINE__, #condition); \
        return -1; \
    } \
}while(0)

static uint8_t input[IO_BYTES];
static uint8_t output[IO_BYTES];

// statfs打印用量。对照同一测试项的before和after，inode与数据块数应相同。
static int print_usage(const char *checkpoint){
    printf("statfs %s\n", checkpoint);
    return sys_statfs();
}

static int write_marker(const char *path, char value){
    int fd = sys_open(path, O_WRONLY);
    CHECK(fd >= 0);
    CHECK(sys_write(fd, &value, 1) == 1);
    sys_close(fd);
    return 0;
}

static int check_marker(const char *path, char expected){
    int fd = sys_open(path, O_RDONLY);
    CHECK(fd >= 0);
    char value;
    CHECK(sys_read(fd, &value, 1) == 1);
    CHECK(value == expected);
    CHECK(sys_read(fd, &value, 1) == 0);
    sys_close(fd);
    return 0;
}

// 1. 从数据块末尾前3字节开始，一次跨过多块，并逐字节验证。
static int cross_block_io(void){
    const int offset = BLOCK_BYTES-3;
    CHECK(sys_touch("cross") == 0);
    int fd = sys_open("cross", O_RDWR);
    CHECK(fd >= 0);

    for(int i=0; i<IO_BYTES; ++i){
        input[i] = (uint8_t)(i*19+i/251+3);
    }
    CHECK(sys_lseek(fd, offset, SEEK_SET) == offset);
    CHECK(sys_write(fd, input, IO_BYTES) == IO_BYTES);
    CHECK(sys_lseek(fd, 0, SEEK_CUR) == offset+IO_BYTES);
    CHECK(sys_lseek(fd, offset, SEEK_SET) == offset);
    CHECK(sys_read(fd, output, IO_BYTES) == IO_BYTES);

    for(int i=0; i<IO_BYTES; ++i){
        if(output[i] != input[i]){
            printf("FAIL byte %d: expected %u, got %u\n", i,
                   (unsigned)input[i], (unsigned)output[i]);
            return -1;
        }
    }
    CHECK(sys_read(fd, output, 1) == 0);
    sys_close(fd);
    CHECK(sys_rm("cross") == 0);
    return 0;
}

// 2. 反复创建、写入和删除，记录分配前、使用中、回收后的用量。
static int allocation_reuse(void){
    CHECK(print_usage("2 before") == 0);
    for(int i=0; i<16; ++i){
        CHECK(sys_mkdir("reclaim") == 0);
        CHECK(sys_cd("reclaim") == 0);
        CHECK(sys_touch("item") == 0);
        int fd = sys_open("item", O_WRONLY);
        CHECK(fd >= 0);
        CHECK(sys_write(fd, input, BLOCK_BYTES+1) == BLOCK_BYTES+1);
        sys_close(fd);

        if(i == 0){
            CHECK(print_usage("2 peak") == 0);
        }
        CHECK(sys_rm("item") == 0);
        CHECK(sys_cd("..") == 0);
        CHECK(sys_rmdir("reclaim") == 0);
    }
    CHECK(print_usage("2 after") == 0);
    return 0;
}

// 3. 无效名称、重复创建、无效fd及打开权限。
static int invalid_operations(void){
    CHECK(sys_open("missing", O_RDONLY) < 0);
    CHECK(sys_rmdir("missing") < 0);
    CHECK(sys_rm("missing") < 0);
    CHECK(sys_read(-1, output, 1) < 0);
    CHECK(sys_write(32767, input, 1) < 0);

    CHECK(sys_mkdir("same_dir") == 0);
    CHECK(sys_mkdir("same_dir") < 0);
    CHECK(sys_rmdir("same_dir") == 0);

    CHECK(sys_touch("same_file") == 0);
    CHECK(write_marker("same_file", 'Q') == 0);
    // 同名touch可以返回已存在或成功更新属性，已有数据须保留。
    sys_touch("same_file");
    CHECK(sys_mkdir("same_file") < 0);
    CHECK(check_marker("same_file", 'Q') == 0);

    int fd = sys_open("same_file", O_RDONLY);
    CHECK(fd >= 0);
    CHECK(sys_write(fd, input, 1) < 0);
    CHECK(sys_lseek(fd, -1, SEEK_SET) < 0);
    sys_close(fd);
    CHECK(sys_read(fd, output, 1) < 0);

    fd = sys_open("same_file", O_WRONLY);
    CHECK(fd >= 0);
    CHECK(sys_read(fd, output, 1) < 0);
    sys_close(fd);
    CHECK(sys_rm("same_file") == 0);
    return 0;
}

// 4. 按层创建目录，验证多级相对路径、.、..和非空目录保护。
static int directory_paths(void){
    CHECK(sys_mkdir("a") == 0);
    CHECK(sys_cd("a") == 0);
    CHECK(sys_mkdir("b") == 0);
    CHECK(sys_cd("./b") == 0);
    CHECK(sys_mkdir("c") == 0);
    CHECK(sys_cd("c") == 0);
    CHECK(sys_touch("marker") == 0);
    CHECK(write_marker("marker", 'P') == 0);

    CHECK(sys_cd("../../..") == 0);
    CHECK(sys_rmdir("a") < 0);
    CHECK(sys_ls("a/./b/c") == 0);
    CHECK(sys_cd("a/./b/c") == 0);
    CHECK(check_marker("marker", 'P') == 0);
    CHECK(sys_cd("..") == 0);
    CHECK(sys_rmdir("c") < 0);
    CHECK(sys_cd("./c") == 0);
    CHECK(sys_rm("marker") == 0);
    CHECK(sys_cd("..") == 0);
    CHECK(sys_rmdir("c") == 0);
    CHECK(sys_cd("..") == 0);
    CHECK(sys_rmdir("b") == 0);
    CHECK(sys_cd("..") == 0);
    CHECK(sys_rmdir("a") == 0);
    return 0;
}

// 5. 两个别名共享数据，最后一个名字删除后核对空间回收。
static int hard_links(void){
    CHECK(print_usage("5 before") == 0);
    CHECK(sys_touch("original") == 0);
    CHECK(write_marker("original", 'A') == 0);
    CHECK(sys_ln("original", "alias1") == 0);
    CHECK(sys_ln("original", "alias2") == 0);
    CHECK(sys_rm("original") == 0);
    CHECK(sys_open("original", O_RDONLY) < 0);
    CHECK(check_marker("alias1", 'A') == 0);
    CHECK(write_marker("alias1", 'B') == 0);
    CHECK(check_marker("alias2", 'B') == 0);

    CHECK(sys_rm("alias1") == 0);
    CHECK(check_marker("alias2", 'B') == 0);
    CHECK(print_usage("5 last link") == 0);
    CHECK(sys_rm("alias2") == 0);
    CHECK(sys_open("alias2", O_RDONLY) < 0);
    CHECK(print_usage("5 after") == 0);
    return 0;
}

// 6. 写直接/一级/二级边界和128 MiB处，验证空洞、文件尾和索引回收。
static int sparse_file(void){
    const int first_indirect = DIRECT_BLOCKS*BLOCK_BYTES;
    const int first_double = (DIRECT_BLOCKS+(int)INDEX_ENTRIES)*BLOCK_BYTES;
    const int offsets[] = {0, first_indirect-1, first_indirect,
                           first_double-1, first_double, LARGE_OFFSET};
    const int points = (int)(sizeof(offsets)/sizeof(offsets[0]));

    CHECK(print_usage("6 before") == 0);
    CHECK(sys_touch("sparse") == 0);
    int fd = sys_open("sparse", O_RDWR);
    CHECK(fd >= 0);

    for(int i=0; i<points; ++i){
        char value = 'A'+i;
        CHECK(sys_lseek(fd, offsets[i], SEEK_SET) == offsets[i]);
        CHECK(sys_write(fd, &value, 1) == 1);
    }
    CHECK(sys_lseek(fd, 0, SEEK_END) == LARGE_OFFSET+1);

    for(int i=0; i<points; ++i){
        CHECK(sys_lseek(fd, offsets[i], SEEK_SET) == offsets[i]);
        CHECK(sys_read(fd, output, 1) == 1);
        CHECK(output[0] == 'A'+i);
    }

    // 尾部跨块读，前一字节位于未分配的空洞，后一字节是写过的标记。
    CHECK(sys_lseek(fd, -2, SEEK_END) == LARGE_OFFSET-1);
    CHECK(sys_read(fd, output, 2) == 2);
    CHECK(output[0]==0 && output[1]=='A'+points-1);
    CHECK(sys_read(fd, output, 1) == 0);
    sys_close(fd);

    CHECK(print_usage("6 allocated") == 0);
    CHECK(sys_rm("sparse") == 0);
    CHECK(print_usage("6 after") == 0);
    return 0;
}

static int read_policy_file(const char *path, char text[VM_SIZE]){
    int fd = sys_open(path, O_RDONLY);
    CHECK(fd >= 0);
    int length = sys_read(fd, text, (int)VM_SIZE);
    char extra;
    int tail = sys_read(fd, &extra, 1);
    int closed = sys_close(fd);
    CHECK(length>0 && length<=(int)VM_SIZE && tail==0 && closed==0);
    memset(text+length, ' ', VM_SIZE-length);
    return 0;
}

// 7. 在写回模式下反复修改数据和目录项，再切到写透。
static int prepare_cache_switch(void){
    char policy[VM_SIZE];
    CHECK(read_policy_file(VM_PATH, policy) == 0);
    CHECK(sys_touch(SAVED_POLICY) == 0);
    int fd = sys_open(SAVED_POLICY, O_WRONLY);
    CHECK(fd >= 0);
    int written = sys_write(fd, policy, (int)sizeof(policy));
    int closed = sys_close(fd);
    CHECK(written==(int)sizeof(policy) && closed==0);

    // 先持久化旧名字及数据，作为之后重启读取的对照。
    CHECK(vm_set_policy(1, "30") == 0);
    CHECK(sys_touch(OLD_NAME) == 0);
    CHECK(write_marker(OLD_NAME, 'A') == 0);
    CHECK(check_marker(OLD_NAME, 'A') == 0);

    // 延长周期写回间隔，使本轮脏块由策略切换刷盘。
    CHECK(vm_set_policy(0, "3600") == 0);
    CHECK(sys_ln(OLD_NAME, NEW_NAME) == 0);
    CHECK(sys_rm(OLD_NAME) == 0);
    CHECK(sys_open(OLD_NAME, O_RDONLY) < 0);
    CHECK(check_marker(NEW_NAME, 'A') == 0);
    CHECK(write_marker(NEW_NAME, 'B') == 0);

    // 重用刚删除的名字，检查它和保留下来的文件各自读取正确。
    CHECK(sys_touch(OLD_NAME) == 0);
    CHECK(write_marker(OLD_NAME, 'X') == 0);
    CHECK(check_marker(OLD_NAME, 'X') == 0);
    CHECK(check_marker(NEW_NAME, 'B') == 0);
    CHECK(sys_rm(OLD_NAME) == 0);
    CHECK(sys_open(OLD_NAME, O_RDONLY) < 0);
    CHECK(write_marker(NEW_NAME, 'C') == 0);
    CHECK(check_marker(NEW_NAME, 'C') == 0);

    CHECK(vm_set_policy(1, "30") == 0);
    return 0;
}

// 重启后运行这一阶段，从重新挂载的文件系统核对目录项和最终内容。
static int verify_cache_switch(void){
    CHECK(sys_cd(TEST_DIRECTORY) == 0);
    CHECK(sys_open(OLD_NAME, O_RDONLY) < 0);
    CHECK(check_marker(NEW_NAME, 'C') == 0);

    char policy[VM_SIZE];
    CHECK(read_policy_file(SAVED_POLICY, policy) == 0);
    CHECK(sys_rm(NEW_NAME) == 0);
    CHECK(sys_rm(SAVED_POLICY) == 0);
    CHECK(sys_cd("..") == 0);
    CHECK(sys_rmdir(TEST_DIRECTORY) == 0);
    CHECK(vm_apply_text(policy) == 0);

    printf("CASE 7 assertions passed after restart\n");
    return 0;
}

int main(int argc, char *argv[]){
    static const struct{
        const char *name;
        int (*run)(void);
    } cases[] = {
        {"cross-block and unaligned I/O", cross_block_io},
        {"allocation and reuse", allocation_reuse},
        {"invalid operations", invalid_operations},
        {"directory paths", directory_paths},
        {"hard links", hard_links},
        {"large sparse file", sparse_file},
        {"cache consistency and policy switch", prepare_cache_switch}
    };

    if(argc==2 && strcmp(argv[1], "verify")==0){
        return verify_cache_switch()<0 ? 1 : 0;
    }

    int first = 0;
    int end = (int)(sizeof(cases)/sizeof(cases[0]));
    if(argc > 1){
        if(argc!=2 || argv[1][0]<'1' || argv[1][0]>'0'+end || argv[1][1]!='\0'){
            printf("Usage: fsmutual [1-7|verify]\n");
            return 1;
        }
        first = argv[1][0]-'1';
        end = first+1;
    }

    if(sys_mkdir(TEST_DIRECTORY) != 0){
        printf("Cannot create %s. Use a directory without that test entry.\n", TEST_DIRECTORY);
        return 1;
    }
    CHECK(sys_cd(TEST_DIRECTORY) == 0);

    for(int i=first; i<end; ++i){
        printf("CASE %d: %s\n", i+1, cases[i].name);
        if(cases[i].run() < 0){
            printf("CASE %d failed; see %s for remaining files.\n", i+1, TEST_DIRECTORY);
            return 1;
        }
        if(i+1 == CACHE_CASE){
            if(first+1 < CACHE_CASE){
                printf("Compare statfs before/after counts for cases 2, 5 and 6.\n");
            }
            printf("CASE 7 prepared. Restart using the same disk.\n");
            printf("From the same directory, run: exec fsmutual verify\n");
            return 0;
        }
        printf("CASE %d assertions passed\n", i+1);
    }

    CHECK(sys_cd("..") == 0);
    CHECK(sys_rmdir(TEST_DIRECTORY) == 0);
    printf("Compare statfs before/after counts for cases 2, 5 and 6.\n");
    return 0;
}
