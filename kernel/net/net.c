#include <e1000.h>
#include <type.h>
#include <os/sched.h>
#include <os/string.h>
#include <os/list.h>
#include <os/smp.h>
#include <os/mm.h>
#include <os/net.h>
#include <printk.h>

static LIST_HEAD(send_block_queue);
static LIST_HEAD(recv_block_queue);

static uint8_t tx_stage[TX_PKT_SIZE]; // 临时buffer
static uint8_t rx_stage[RX_PKT_SIZE];

static bool txqe_retry; // 是否还有剩余的TXQE阻塞，即是否需要轮询进行补查

static uint8_t rx_queue[PKT_NUM][RX_PKT_SIZE]; // 中断处理从接收队列中取出数据的buffer
static int rx_queue_len[PKT_NUM]; // 上述每帧的长度
static unsigned rx_queue_head; // 队头
static unsigned rx_queue_count; // 队列长度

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
    // // task1：直接阻塞
    // while(e1000_tx_available() == 0){
    //     do_block(&current_running->list, &send_block_queue);
    // }
    while(e1000_tx_available() == 0){
        e1000_write_reg(e1000, E1000_IMS, E1000_IMS_TXQE); // 发送队列满，开TXQE中断

        if(e1000_tx_available() != 0){ // 若此时有槽位，且阻塞队列空，则关TXQE中断
            if(list_empty(&send_block_queue)){
                e1000_write_reg(e1000, E1000_IMC, E1000_IMC_TXQE);
            }
            break;
        }
        // lock_screen();
        // printv("\0337\033[18;1H> [NET] TX_BLOCK\0338");
        // unlock_screen();
        // e1000_test_release_tx();
        do_block(&current_running->list, &send_block_queue);
    }
    if(copy_net_user(tx_stage, va, (uint32_t)length, _PAGE_READ) != 0){
        return -1;
    }

    return e1000_transmit(tx_stage, length);
}

// // 唤醒发包阻塞进程，随时间中断
// void net_poll_tx(){
//     if(list_empty(&send_block_queue)){
//         return;
//     }
//     unsigned slots = e1000_tx_available();
//     while(slots>0 && !list_empty(&send_block_queue)){
//         do_unblock(send_block_queue.next);
//         --slots;
//     }
// }

static void e1000_handle_txqe(void){
    unsigned slots = e1000_tx_available();
    while(slots>0 && !list_empty(&send_block_queue)){
        do_unblock(send_block_queue.next);
        --slots;
    }
    txqe_retry = !list_empty(&send_block_queue);
    if(!txqe_retry){ // 无阻塞进程，关TXQE中断
        e1000_write_reg(e1000, E1000_IMC, E1000_IMC_TXQE);
    }
}

// task3只在TXQE到达后还有阻塞时补查
void net_poll_tx(void){
    if(txqe_retry){
        e1000_handle_txqe();
    }
}

// 从接受队列接受一个包，放到rx_queue
static int net_recv_one(void){
    if(rx_queue_count == 0){
        return e1000_poll(rx_stage);
    }
    int length = rx_queue_len[rx_queue_head];
    memcpy(rx_stage, rx_queue[rx_queue_head], (uint32_t)length);
    rx_queue_head = (rx_queue_head+1)%PKT_NUM;
    --rx_queue_count;
    return length;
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
        int length = net_recv_one();
        // task1: 没有接受包则阻塞
        while(length == 0){
            do_block(&current_running->list, &recv_block_queue);
            length = net_recv_one();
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

// void net_poll_rx(){
//     if(!list_empty(&recv_block_queue)){
//         do_unblock(recv_block_queue.next);
//     }
// }

static void e1000_handle_rxdmt0(void){
    while(rx_queue_count < PKT_NUM){
        unsigned tail = (rx_queue_head+rx_queue_count)%PKT_NUM;
        int length = e1000_poll(rx_queue[tail]);
        if(length <= 0){
            break;
        }

        rx_queue_len[tail] = length;
        ++rx_queue_count;
    }

    unsigned ready = rx_queue_count;
    while(ready>0 && !list_empty(&recv_block_queue)){
        do_unblock(recv_block_queue.next);
        --ready;
    }
}

void net_poll_rx(void){
    if(!list_empty(&recv_block_queue)){
        e1000_handle_rxdmt0();
    }
}

void net_handle_irq(void){
    // TODO: [p5-task4] Handle interrupts from network device
    uint32_t cause = e1000_read_reg(e1000, E1000_ICR);

    if(cause&E1000_ICR_TXQE){
        // list_node_t *first = send_block_queue.next;
        e1000_handle_txqe();
        // lock_screen();
        // printv("\0337\033[19;1H> [NET IRQ] TXQE wake=%d\0338", first!=send_block_queue.next);
        // unlock_screen();
    }
    if(cause&E1000_ICR_RXDMT0){
        // list_node_t *first = recv_block_queue.next;
        e1000_handle_rxdmt0();
        // lock_screen();
        // printv("\0337\033[20;1H> [NET IRQ] RXDMT0 wake=%d\0338", first!=recv_block_queue.next);
        // unlock_screen();
    }
}