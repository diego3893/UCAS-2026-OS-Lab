#include <stdio.h>
#include <stdint.h>
#include <unistd.h>

static uint32_t packet[] = {
    0xffffffff, 0x5500ffff, 0xf77db57d, 0x00450008, 0x0000d400, 0x11ff0040,
    0xa8c073d8, 0x00e00101, 0xe914fb00, 0x0004e914, 0x0000, 0x005e0001,
    0x2300fb00, 0x84b7f28b, 0x00450008, 0x0000d400, 0x11ff0040, 0xa8c073d8,
    0x00e00101, 0xe914fb00, 0x0801e914, 0x0000
};

int main(void){
    const int packet_count = 72;
    const int packet_length = sizeof(packet);
    int sent = 0;

    for(int i=0; i<packet_count; ++i){
        if(sys_net_send(packet, packet_length) == packet_length){
            ++sent;
        }
    }

    sys_move_cursor(0, 0);
    printf("> [SEND72] submitted %d/%d packets.\n", sent, packet_count);
    return sent==packet_count ? 0 : 1;
}
