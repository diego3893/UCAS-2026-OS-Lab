#ifndef P6_VM_POLICY_H
#define P6_VM_POLICY_H

#include <string.h>
#include <unistd.h>

#define VM_PATH "/proc/sys/vm"
#define VM_SIZE 128U

static inline int vm_apply_text(const char text[VM_SIZE]){
    int fd = sys_open(VM_PATH, O_WRONLY);
    if(fd < 0){
        return -1;
    }

    int written = sys_write(fd, text, (int)VM_SIZE);
    int closed = sys_close(fd);
    if(written!=(int)VM_SIZE || closed<0){
        return -1;
    }
    return sys_vm_apply();
}

static inline int vm_set_policy(int through, const char *seconds){
    const char *prefix = through
        ? "page_cache_policy = write through\nwrite_back_freq = "
        : "page_cache_policy = write back\nwrite_back_freq = ";
    char text[VM_SIZE];
    size_t prefix_length = strlen(prefix);
    size_t seconds_length = strlen(seconds);
    if(prefix_length+seconds_length+1 > sizeof(text)){
        return -1;
    }

    strcpy(text, prefix);
    strcpy(text+prefix_length, seconds);
    size_t end = prefix_length+seconds_length;
    text[end++] = '\n';
    // 覆盖整个配置区，避免较短的新配置留下旧内容的尾部。
    memset(text+end, ' ', sizeof(text)-end);
    return vm_apply_text(text);
}

#endif
