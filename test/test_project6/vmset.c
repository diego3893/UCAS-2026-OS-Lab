#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "vm_policy.h"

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

    if(vm_set_policy(strcmp(argv[1], "through")==0, argv[2]) < 0){
        printf("Cannot apply cache policy.\n");
        return 1;
    }

    printf("Cache policy applied.\n");
    return 0;
}
