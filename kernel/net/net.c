#include <e1000.h>
#include <type.h>
#include <os/sched.h>
#include <os/string.h>
#include <os/list.h>
#include <os/smp.h>
#include <os/mm.h>
#include <os/net.h>

static LIST_HEAD(send_block_queue);
static LIST_HEAD(recv_block_queue);

static uint8_t tx_stage[TX_PKT_SIZE]; // 临时buffer
static uint8_t rx_stage[RX_PKT_SIZE];

// 在内核缓冲区与用户缓冲区之间逐页拷贝
static int copy_net_user(void *buffer, uintptr_t va, uint32_t length, PTE access){
    uintptr_t pgdir = current_running->pgdir;
    const PTE required = _PAGE_PRESENT|_PAGE_USER|_PAGE_READ|access;
    uint8_t *kernel_buffer = buffer;

    while(length > 0){
        PTE *entry = walk_user_pte(pgdir, va, 0);
        if(entry==NULL || !(*entry&_PAGE_PRESENT)){
            bool swapped = entry!=NULL && (*entry&_PAGE_SWAPPED);
            // 收包需要写入的地址未分配
            bool new_dst = access==_PAGE_WRITE && (entry==NULL || *entry==0);
            if((!swapped && !new_dst) || swap_handle_fault(pgdir, va, access)!=0){
                return -1;
            }
            entry = walk_user_pte(pgdir, va, 0);
        }

        if(entry==NULL || (*entry&required)!=required){
            return -1;
        }

        uintptr_t offset = va&(PAGE_SIZE-1);
        uint32_t chunk = PAGE_SIZE-offset;
        if(chunk > length){
            chunk = length;
        }
        uint8_t *user_kva = (uint8_t *)(pa2kva(get_pa(*entry))+offset); // 内核态用kva访问
        if(access == _PAGE_WRITE){
            memcpy(user_kva, kernel_buffer, chunk);
        }else{
            memcpy(kernel_buffer, user_kva, chunk);
        }
        kernel_buffer += chunk;
        va += chunk;
        length -= chunk;
    }

    return 0;
}

int do_net_send(void *txpacket, int length){
    // TODO: [p5-task1] Transmit one network packet via e1000 device
    // TODO: [p5-task3] Call do_block when e1000 transmit queue is full
    // TODO: [p5-task4] Enable TXQE interrupt if transmit queue is full
    uintptr_t va = (uintptr_t)txpacket;
    if(e1000==NULL || length<=0 || length>TX_PKT_SIZE || current_running->pid==0){
        return -1;
    }
    if(va>=USER_VA_LIMIT || (uintptr_t)length>USER_VA_LIMIT-va){
        return -1;
    }
    // task1：直接阻塞
    while(e1000_tx_available() == 0){
        do_block(&current_running->list, &send_block_queue);
    }
    if(copy_net_user(tx_stage, va, (uint32_t)length, _PAGE_READ) != 0){
        return -1;
    }

    return e1000_transmit(tx_stage, length);
}

// 唤醒发包阻塞进程，随时间中断
void net_poll_tx(){
    if(list_empty(&send_block_queue)){
        return;
    }
    unsigned slots = e1000_tx_available();
    while(slots>0 && !list_empty(&send_block_queue)){
        do_unblock(send_block_queue.next);
        --slots;
    }
}

int do_net_recv(void *rxbuffer, int pkt_num, int *pkt_lens){
    // TODO: [p5-task2] Receive one network packet via e1000 device
    // TODO: [p5-task3] Call do_block when there is no packet on the way
    if(e1000==NULL || current_running->pid==0 || rxbuffer==NULL ||
       pkt_lens==NULL || pkt_num<=0){
        return -1;
    }

    uintptr_t data_va = (uintptr_t)rxbuffer;
    uintptr_t lens_va = (uintptr_t)pkt_lens;
    uintptr_t lens_size = (uintptr_t)pkt_num*sizeof(*pkt_lens);
    if(data_va>=USER_VA_LIMIT || lens_va>=USER_VA_LIMIT ||
       lens_size>USER_VA_LIMIT-lens_va){
        return -1;
    }

    int total = 0;
    for(int i=0; i<pkt_num; ++i){
        int length = e1000_poll(rx_stage);
        // task1: 没有接受包则阻塞
        while(length == 0){
            do_block(&current_running->list, &recv_block_queue);
            length = e1000_poll(rx_stage);
        }

        if(length<0 || length>INT32_MAX-total || (uintptr_t)length>USER_VA_LIMIT-data_va){
            return -1;
        }

        if(copy_net_user(rx_stage, data_va, (uint32_t)length, _PAGE_WRITE)!=0 ||
           copy_net_user(&length, lens_va, sizeof(length), _PAGE_WRITE)!=0){
            return -1;
        }

        data_va += length;
        lens_va += sizeof(length);
        total += length;
    }

    return total;
}

void net_poll_rx(){
    if(!list_empty(&recv_block_queue)){
        do_unblock(recv_block_queue.next);
    }
}

void net_handle_irq(void)
{
    // TODO: [p5-task4] Handle interrupts from network device
}