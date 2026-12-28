#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "vm_policy.h"

// prepare直接调用sys_sync，shell模式留给用户输入sync。两种模式均需同卡重启。
#define TEST_DIR "/p6synctest"
#define TEST_BYTES (5*4096+37)
#define CHECK(expr) do{ \
    if(!(expr)){ \
        printf("synctest FAIL line %d: %s\n", __LINE__, #expr); \
        return -1; \
    } \
}while(0)

static uint8_t data[TEST_BYTES];
static char saved[VM_SIZE];

static uint8_t pattern(int offset){
    return (uint8_t)(offset*31+offset/4096+7);
}

static int read_policy(const char *path){
    memset(saved, ' ', VM_SIZE);
    int fd = sys_open(path, O_RDONLY);
    CHECK(fd >= 0);
    int n = sys_read(fd, saved, VM_SIZE);
    char extra;
    int tail = sys_read(fd, &extra, 1);
    CHECK(sys_close(fd) == 0);
    CHECK(n>0 && tail==0);
    return n;
}

static int write_test(int manual){
    // 基线已经写穿。延长周期，避免定时器代替sync完成写回。
    CHECK(vm_set_policy(0, "3600") == 0);
    CHECK(sys_touch("original") == 0);
    int fd = sys_open("original", O_RDWR);
    CHECK(fd >= 0);
    for(int i=0; i<TEST_BYTES; ++i){
        data[i] = pattern(i);
    }
    CHECK(sys_write(fd, data, TEST_BYTES) == TEST_BYTES);
    CHECK(sys_ln("original", "kept") == 0);
    CHECK(sys_rm("original") == 0);
    if(manual){
        CHECK(sys_close(fd) == 0);
        printf("Run sync in the shell, then reboot and exec synctest verify\n");
        return 0;
    }

    // fd仍打开时同步。随后只在缓存中覆盖首字节，重启应读回同步时的旧值。
    CHECK(sys_sync() == 0);
    CHECK(sys_lseek(fd, 0, SEEK_SET) == 0);
    uint8_t newer = 0xff;
    CHECK(sys_write(fd, &newer, 1) == 1);
    CHECK(sys_lseek(fd, 0, SEEK_SET) == 0);
    CHECK(sys_read(fd, data, 1)==1 && data[0]==newer);
    CHECK(sys_close(fd) == 0);
    printf("Synced. Reboot NOW without another sync, then exec synctest verify\n");
    return 0;
}

static int prepare(int manual){
    CHECK(read_policy(VM_PATH) > 0);
    CHECK(sys_mkdir(TEST_DIR) == 0);
    CHECK(sys_cd(TEST_DIR) == 0);
    CHECK(sys_touch("policy") == 0);
    int fd = sys_open("policy", O_WRONLY);
    CHECK(fd >= 0);
    CHECK(sys_write(fd, saved, VM_SIZE) == VM_SIZE);
    CHECK(sys_close(fd) == 0);
    // 使用已有的策略切换路径持久化备份，不依赖待测的sync。
    if(vm_set_policy(1, "30")<0 || write_test(manual)<0){
        CHECK(vm_apply_text(saved) == 0);
        return -1;
    }
    return 0;
}

static int verify(void){
    CHECK(sys_cd(TEST_DIR) == 0);
    CHECK(read_policy("policy") == VM_SIZE);
    CHECK(sys_open("original", O_RDONLY) < 0);
    int fd = sys_open("kept", O_RDONLY);
    CHECK(fd >= 0);
    CHECK(sys_lseek(fd, 0, SEEK_END) == TEST_BYTES);
    CHECK(sys_lseek(fd, 0, SEEK_SET) == 0);
    CHECK(sys_read(fd, data, TEST_BYTES) == TEST_BYTES);
    CHECK(sys_close(fd) == 0);
    for(int i=0; i<TEST_BYTES; ++i){
        if(data[i] != pattern(i)){
            printf("Mismatch at %d: expected %d got %d\n", i, pattern(i), data[i]);
            return -1;
        }
    }
    printf("Verified %d bytes, file size and directory entries.\n", TEST_BYTES);

    CHECK(vm_apply_text(saved) == 0);
    CHECK(sys_rm("kept") == 0);
    CHECK(sys_rm("policy") == 0);
    CHECK(sys_cd("/") == 0);
    CHECK(sys_rmdir(TEST_DIR) == 0);
    CHECK(sys_sync() == 0);
    CHECK(sys_sync() == 0); // 无脏块时重复同步也应成功
    printf("synctest PASS. Policy restored, test files removed.\n");
    return 0;
}

int main(int argc, char *argv[]){
    if(argc==2 && strcmp(argv[1], "prepare")==0){
        return prepare(0)<0;
    }
    if(argc==2 && strcmp(argv[1], "shell")==0){
        return prepare(1)<0;
    }
    if(argc==2 && strcmp(argv[1], "verify")==0){
        return verify()<0;
    }
    printf("Usage: exec synctest prepare|shell|verify\n");
    return 1;
}
