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

// 从用户页表取发包的数据
static int copy_tx_from_user(uint8_t *dst, uintptr_t va, uint32_t length){ 
    uintptr_t pgdir = current_running->pgdir;
    const PTE required = _PAGE_PRESENT|_PAGE_USER|_PAGE_READ;

    while(length > 0){
        PTE *entry = walk_user_pte(pgdir, va, 0);
        if(entry == NULL){
            return -1;
        }
        if(!(*entry&_PAGE_PRESENT) && (*entry&_PAGE_SWAPPED)){
            if(swap_handle_fault(pgdir, va, _PAGE_READ) != 0){
                return -1;
            }
        }
        if((*entry&required) != required){
            return -1;
        }

        uintptr_t offset = va&(PAGE_SIZE-1);
        uint32_t chunk = PAGE_SIZE-offset; // 按页对齐进行搬运
        if(chunk > length){
            chunk = length;
        }
        // 用kva访问va的数据
        const uint8_t *src = (const uint8_t *)(pa2kva(get_pa(*entry))+offset); 
        memcpy(dst, src, chunk);
        dst += chunk;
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

    if(copy_tx_from_user(tx_stage, va, (uint32_t)length) != 0){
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

int do_net_recv(void *rxbuffer, int pkt_num, int *pkt_lens)
{
    // TODO: [p5-task2] Receive one network packet via e1000 device
    // TODO: [p5-task3] Call do_block when there is no packet on the way

    return 0;  // Bytes it has received
}

void net_handle_irq(void)
{
    // TODO: [p5-task4] Handle interrupts from network device
}