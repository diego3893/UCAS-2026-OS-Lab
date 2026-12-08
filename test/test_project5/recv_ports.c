#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#define FRAME_SIZE 2048

static uint8_t frames[2][FRAME_SIZE];
static int ports[2] = {50001, 58688};

static int parse_port(const char *text){
    int port = 0;

    while(*text){
        if(*text<'0' || *text>'9'){
            return -1;
        }

        port = port*10+(*text-'0');
        if(port > 65535){
            return -1;
        }
        ++text;
    }

    return port==0 ? -1 : port;
}

static void recv_worker(void *arg){
    unsigned index = (unsigned)(uintptr_t)arg;
    int port = ports[index];
    int row = 5+(int)index;
    unsigned count = 0;

    while(1){
        int frame_len = 0;
        int size = sys_net_recv_port(frames[index], 1, &frame_len, port);

        sys_move_cursor(0, row);
        if(size<54 || size>FRAME_SIZE || size!=frame_len){
            printf("[PORT %d] recv error %d           ", port, size);
            return;
        }

        int actual = (frames[index][36]<<8)|frames[index][37];
        if(actual != port){
            printf("[PORT %d] wrong port %d           ", port, actual);
            return;
        }

        ++count;
        printf("[PORT %d] received %u, len %d      ", port, count, frame_len);
    }
}

int main(int argc, char *argv[]){
    // argv[0] 是程序名，因此无参数时 argc 为1，两个参数时为3
    if(argc!=1 && argc!=3){
        printf("Usage: recv_ports [port1 port2]\n");
        return 1;
    }

    if(argc == 3){
        int first_port = parse_port(argv[1]);
        int second_port = parse_port(argv[2]);
        if(first_port<0 || second_port<0 || first_port==second_port){
            printf("[PORT] Expected two distinct ports in 1-65535.\n");
            return 1;
        }

        ports[0] = first_port;
        ports[1] = second_port;
    }

    pthread_t first, second;
    pthread_create(&first, recv_worker, (void *)(uintptr_t)0);
    pthread_create(&second, recv_worker, (void *)(uintptr_t)1);

    if(first<=0 || second<=0){
        printf("[PORT] pthread_create failed\n");
        return 1;
    }

    pthread_join(first);
    pthread_join(second);
    return 0;
}