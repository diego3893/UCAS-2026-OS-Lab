#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define VM_SIZE 128U

int main(int argc, char *argv[]){
    if(argc!=3 || (strcmp(argv[1], "back")!=0 && strcmp(argv[1], "through")!=0)){
        printf("Usage: vmset back|through seconds\n");
        return 1;
    }

    uint64_t seconds = 0;
    for(const char *p=argv[2]; *p; ++p){
        if(*p<'0' || *p>'9'){
            printf("Invalid write-back interval.\n");
            return 1;
        }
        seconds = seconds*10U+(uint32_t)(*p-'0');
        if(seconds > UINT32_MAX){
            printf("Invalid write-back interval.\n");
            return 1;
        }
    }
    if(seconds == 0){
        printf("Invalid write-back interval.\n");
        return 1;
    }

    const char *prefix = strcmp(argv[1], "back")==0
        ? "page_cache_policy = write back\nwrite_back_freq = "
        : "page_cache_policy = write through\nwrite_back_freq = ";
    char text[VM_SIZE];

    strcpy(text, prefix);
    char *end = text+strlen(text);
    strcpy(end, argv[2]);
    end += strlen(argv[2]);
    *end++ = '\n';
    memset(end, ' ', sizeof(text)-(end-text));

    int fd = sys_open("/proc/sys/vm", O_WRONLY);
    if(fd < 0){
        printf("Cannot open /proc/sys/vm.\n");
        return 1;
    }

    int written = sys_write(fd, text, (int)sizeof(text));
    int closed = sys_close(fd);
    if(written!=(int)sizeof(text) || closed<0 || sys_vm_apply()<0){
        printf("Cannot apply cache policy.\n");
        return 1;
    }

    printf("Cache policy applied.\n");
    return 0;
}