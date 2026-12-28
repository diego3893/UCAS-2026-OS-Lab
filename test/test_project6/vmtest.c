#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "vm_policy.h"

// 同一张实验卡上依次执行 prepare、重启、run、断电重启、verify。
#define TEST_DIR "/p6vmtest"
#define BLOCK_SIZE 4096
#define BLOCKS 128
#define FILES 500
#define CHECK(expr) do{ \
    if(!(expr)){ \
        printf("vmtest FAIL line %d: %s\n", __LINE__, #expr); \
        return -1; \
    } \
}while(0)

static uint8_t data[BLOCK_SIZE] __attribute__((aligned(BLOCK_SIZE)));
static char saved[VM_SIZE];

static int put_bytes(const char *name, const void *src, int size){
    int fd = sys_open(name, O_WRONLY);
    CHECK(fd >= 0);
    int n = sys_write(fd, src, size);
    CHECK(sys_close(fd) == 0);
    CHECK(n == size);
    return 0;
}

static int get_bytes(const char *name, void *dst, int size){
    int fd = sys_open(name, O_RDONLY);
    CHECK(fd >= 0);
    int n = sys_read(fd, dst, size);
    char extra;
    int tail = sys_read(fd, &extra, 1);
    CHECK(sys_close(fd) == 0);
    CHECK(n>0 && tail==0);
    return n;
}

static void file_name(char *name, int id){
    name[0] = 'f';
    name[1] = '0'+id/100;
    name[2] = '0'+id/10%10;
    name[3] = '0'+id%10;
    name[4] = '\0';
}

static int create_dataset(void){
    CHECK(vm_set_policy(0, "3600") == 0);
    CHECK(sys_touch("data") == 0);
    int fd = sys_open("data", O_WRONLY);
    CHECK(fd >= 0);
    for(int i=0; i<BLOCKS; ++i){
        memset(data, i, BLOCK_SIZE);
        CHECK(sys_write(fd, data, BLOCK_SIZE) == BLOCK_SIZE);
    }
    CHECK(sys_close(fd) == 0);

    CHECK(sys_mkdir("meta") == 0);
    CHECK(sys_cd("meta") == 0);
    for(int i=0; i<FILES; ++i){
        char name[5];
        file_name(name, i);
        CHECK(sys_touch(name) == 0);
    }
    CHECK(sys_cd("..") == 0);
    // 三个文件各占一个已分配的数据块，后续只覆盖内容。
    const char *markers[] = {"through", "timer", "pending"};
    for(int i=0; i<3; ++i){
        CHECK(sys_touch(markers[i]) == 0);
        CHECK(put_bytes(markers[i], "0", 1) == 0);
    }
    CHECK(sys_touch("ready") == 0);
    CHECK(put_bytes("ready", "P", 1) == 0);
    CHECK(vm_set_policy(1, "30") == 0);
    return 0;
}

static int prepare(void){
    // 原配置可能不足128字节，沿用vmset的空格填充方式。
    memset(saved, ' ', VM_SIZE);
    CHECK(get_bytes(VM_PATH, saved, VM_SIZE) > 0);
    CHECK(sys_mkdir(TEST_DIR) == 0);
    CHECK(sys_cd(TEST_DIR) == 0);
    CHECK(sys_touch("policy") == 0);
    CHECK(put_bytes("policy", saved, VM_SIZE) == 0);
    int result = create_dataset();
    CHECK(vm_apply_text(saved) == 0);
    CHECK(result == 0);
    printf("Prepared. Reboot on the SAME disk, then exec vmtest run\n");
    return 0;
}

// 只累计read调用耗时，逐字节校验放在计时区间外。
static int read_pass(int fd, int pattern, long *ticks){
    CHECK(sys_lseek(fd, 0, SEEK_SET) == 0);
    *ticks = 0;
    for(int i=0; i<BLOCKS; ++i){
        long start = sys_get_tick();
        int n = sys_read(fd, data, BLOCK_SIZE);
        *ticks += sys_get_tick()-start;
        CHECK(n == BLOCK_SIZE);
        uint8_t expected = pattern<0 ? i : pattern;
        for(int j=0; j<BLOCK_SIZE; ++j){
            CHECK(data[j] == expected);
        }
    }
    CHECK(sys_read(fd, data, 1) == 0);
    return 0;
}

static int metadata_pass(long *ticks){
    long start = sys_get_tick();
    for(int i=0; i<FILES; ++i){
        // 137与500互质，两轮用相同的非顺序访问序列，每个文件恰好一次。
        char name[5];
        file_name(name, i*137%FILES);
        int fd = sys_open(name, O_RDONLY);
        CHECK(fd >= 0);
        CHECK(sys_close(fd) == 0);
    }
    *ticks = sys_get_tick()-start;
    return 0;
}

// 两种策略覆盖同一批已预热的块，计时不包含策略切换和读回检查。
static int write_pass(int fd, int through, long *ticks){
    CHECK(vm_set_policy(through, "3600") == 0);
    CHECK(sys_lseek(fd, 0, SEEK_SET) == 0);
    int pattern = through ? 0x55 : 0xaa;
    memset(data, pattern, BLOCK_SIZE);
    long start = sys_get_tick();
    for(int i=0; i<BLOCKS; ++i){
        CHECK(sys_write(fd, data, BLOCK_SIZE) == BLOCK_SIZE);
    }
    *ticks = sys_get_tick()-start;
    long ignored;
    return read_pass(fd, pattern, &ignored);
}

static int run_tests(void){
    long first, second;
    int fd = sys_open("data", O_RDWR);
    CHECK(fd >= 0);
    CHECK(read_pass(fd, -1, &first) == 0);
    CHECK(read_pass(fd, -1, &second) == 0);
    printf("Data 512 KiB: cold=%ld warm=%ld ticks, bytes OK\n", first, second);

    CHECK(sys_cd("meta") == 0);
    CHECK(metadata_pass(&first) == 0);
    CHECK(metadata_pass(&second) == 0);
    CHECK(sys_cd("..") == 0);
    printf("Metadata %d opens: first=%ld repeat=%ld ticks\n", FILES, first, second);

    CHECK(write_pass(fd, 0, &first) == 0);
    CHECK(write_pass(fd, 1, &second) == 0);
    CHECK(sys_close(fd) == 0);
    printf("Write 512 KiB: back=%ld through=%ld ticks, bytes OK\n", first, second);

    CHECK(put_bytes("ready", "R", 1) == 0);
    CHECK(put_bytes("through", "W", 1) == 0);
    CHECK(vm_set_policy(0, "2") == 0);
    CHECK(put_bytes("timer", "T", 1) == 0);
    sys_sleep(5);
    // 保持write back，避免切换到写穿时顺带刷掉待观察的数据。
    CHECK(vm_set_policy(0, "3600") == 0);
    CHECK(put_bytes("pending", "B", 1) == 0);
    char value;
    CHECK(get_bytes("pending", &value, 1)==1 && value=='B');
    printf("Power off NOW. No sync or vmset. Boot and exec vmtest verify\n");
    return 0;
}

static int verify(void){
    char through, timer, pending;
    CHECK(get_bytes("through", &through, 1) == 1);
    CHECK(get_bytes("timer", &timer, 1) == 1);
    CHECK(get_bytes("pending", &pending, 1) == 1);
    printf("Disk: through=%c timer=%c pending=%c (expected W T 0)\n", through, timer, pending);
    CHECK(through=='W' && timer=='T');
    CHECK(pending=='0' || pending=='B');
    if(pending == 'B'){
        printf("Pending write survived. Loss not demonstrated. Check reboot and flush.\n");
        return -1;
    }
    int fd = sys_open("data", O_RDONLY);
    CHECK(fd >= 0);
    long ignored;
    CHECK(read_pass(fd, 0x55, &ignored) == 0);
    CHECK(sys_close(fd) == 0);
    printf("Persistence PASS: through and timer saved, pending lost.\n");
    return 0;
}

static int cleanup(void){
    CHECK(vm_set_policy(0, "3600") == 0);
    CHECK(sys_cd("meta") == 0);
    for(int i=0; i<FILES; ++i){
        char name[5];
        file_name(name, i);
        CHECK(sys_rm(name) == 0);
    }
    CHECK(sys_cd("..") == 0);
    CHECK(sys_rmdir("meta") == 0);
    CHECK(sys_rm("data") == 0);
    CHECK(sys_rm("through") == 0);
    CHECK(sys_rm("timer") == 0);
    CHECK(sys_rm("pending") == 0);
    CHECK(sys_rm("ready") == 0);
    CHECK(sys_rm("policy") == 0);
    CHECK(sys_cd("/") == 0);
    CHECK(sys_rmdir(TEST_DIR) == 0);
    CHECK(vm_set_policy(1, "30") == 0);
    return 0;
}

int main(int argc, char *argv[]){
    if(argc == 2){
        if(strcmp(argv[1], "prepare") == 0){
            return prepare()<0;
        }
        int run = strcmp(argv[1], "run")==0;
        int check = strcmp(argv[1], "verify")==0;
        int clean = strcmp(argv[1], "clean")==0;
        if(run || check || clean){
            char stage;
            if(sys_cd(TEST_DIR)<0 || get_bytes("ready", &stage, 1)!=1 ||
               get_bytes("policy", saved, VM_SIZE)!=VM_SIZE || (stage!='P' && stage!='R')){
                printf("No complete vmtest setup. Check " TEST_DIR "\n");
                return 1;
            }
            if((run && stage!='P') || (check && stage!='R')){
                printf("Wrong stage. Use verify after run, or clean to discard.\n");
                return 1;
            }
            int result = run ? run_tests() : (check ? verify() : 0);
            if(run && result==0){
                return 0;
            }
            if(!run && result==0){
                result = cleanup();
            }
            if(vm_apply_text(saved) < 0){
                printf("Failed to restore " VM_PATH "\n");
                return 1;
            }
            if(result == 0){
                printf("vmtest cleaned up. Original policy restored.\n");
            }
            return result<0;
        }
    }
    printf("Usage: exec vmtest prepare|run|verify|clean\n");
    return 1;
}
