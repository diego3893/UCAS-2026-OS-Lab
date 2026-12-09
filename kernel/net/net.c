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

// static uint8_t rx_queue[PKT_NUM][RX_PKT_SIZE]; // 中断处理从接收队列中取出数据的buffer
// static int rx_queue_len[PKT_NUM]; // 上述每帧的长度
// static unsigned rx_queue_head; // 队头
// static unsigned rx_queue_count; // 队列长度
// 将FIFO分为三组，对应默认收发包，监听端口0和1
enum {
    RX_DEFAULT,
    RX_LISTENER_0,
    RX_LISTENER_1,
    RX_QUEUE_COUNT
};

// typedef struct {
//     uint8_t frames[PKT_NUM][RX_PKT_SIZE];
//     int lengths[PKT_NUM];
//     unsigned head;
//     unsigned count;
//     pid_t owner;
//     uint16_t port;
// } net_rx_queue_t;

// static net_rx_queue_t rx_queues[RX_QUEUE_COUNT];

#define RX_POOL_SIZE (PKT_NUM*RX_QUEUE_COUNT)

typedef struct {
    unsigned slots[RX_POOL_SIZE]; // 改为共享槽位，每个FIFO保存下标
    unsigned head;
    unsigned count;
    pid_t owner;
    uint16_t port;
} net_rx_queue_t;

static net_rx_queue_t rx_queues[RX_QUEUE_COUNT];

static uint8_t rx_frames[RX_POOL_SIZE][RX_PKT_SIZE]; // 帧buffer
static int rx_lengths[RX_POOL_SIZE];
static unsigned rx_free_slots[RX_POOL_SIZE]; // 空闲槽位复用，存下标
static unsigned rx_free_count;
static unsigned rx_next_unused;

static bool rx_pool_full(void){
    return rx_free_count==0 && rx_next_unused==RX_POOL_SIZE;
}

static LIST_HEAD(recv_listener0_block_queue);
static LIST_HEAD(recv_listener1_block_queue);

static list_head *const rx_wait_queues[RX_QUEUE_COUNT] = {
    [RX_DEFAULT] = &recv_block_queue,
    [RX_LISTENER_0] = &recv_listener0_block_queue,
    [RX_LISTENER_1] = &recv_listener1_block_queue
};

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
// static int net_recv_one(void){
//     if(rx_queue_count == 0){
//         return e1000_poll(rx_stage);
//     }
//     int length = rx_queue_len[rx_queue_head];
//     memcpy(rx_stage, rx_queue[rx_queue_head], (uint32_t)length);
//     rx_queue_head = (rx_queue_head+1)%PKT_NUM;
//     --rx_queue_count;
//     return length;
// }

// 根据端口号找FIFO
static int rx_queue_index(int port){
    for(int i=RX_LISTENER_0; i<RX_QUEUE_COUNT; ++i){
        if(rx_queues[i].owner!=0 && rx_queues[i].port==port){
            return i;
        }
    }
    return RX_DEFAULT;
}

// 分配FIFO，绑定端口和pid。返回-1表示出错
static int rx_bind_port(int port, pid_t pid){
    if(port == 0){
        return RX_DEFAULT;
    }
    if(port<0 || port>65535){
        return -1;
    }

    int free_index = -1;
    for(int i=RX_LISTENER_0; i<RX_QUEUE_COUNT; ++i){
        net_rx_queue_t *queue = &rx_queues[i];
        if(queue->owner == 0){
            if(free_index < 0){
                free_index = i;
            }
            continue;
        }
        if(queue->port == port){
            return queue->owner==pid ? i : -1;
        }
        if(queue->owner == pid){
            return -1;
        }
    }
    if(free_index < 0){
        return -1;
    }

    rx_queues[free_index].port = (uint16_t)port;
    rx_queues[free_index].owner = pid;
    return free_index;
}

// 对包做格式检查，并返回这个包端口对应的FIFO
static int rx_frame_queue(const uint8_t *frame, int length){
    // 14字节以太网头、20字节IPv4头、20字节TCP头
    if(length<54 || ((frame[12]<<8)|frame[13])!=ETH_P_IP || 
       frame[14]!=0x45 || frame[23]!=6 || (frame[46]>>4)!=5){ // 检查IPv4，IP头长度，TCP协议，TCP段长度
        return RX_DEFAULT;
    }

    int port = (frame[36]<<8)|frame[37];
    return rx_queue_index(port);
}

// 判断是否有端口监听
static bool rx_has_listener(void){
    return rx_queues[RX_LISTENER_0].owner!=0 ||
           rx_queues[RX_LISTENER_1].owner!=0;
}

static void net_fill_rx(int wanted){
    bool has_listener = rx_has_listener();

    for(unsigned i=0; i<RXDESCS; ++i){
        if(rx_pool_full() || (!has_listener && rx_queues[RX_DEFAULT].count>=PKT_NUM)){
            break;
        }
        unsigned slot = rx_free_count ? rx_free_slots[rx_free_count-1] : rx_next_unused; // 优先复用空闲槽位
        int length = e1000_poll(rx_frames[slot]); // 将数据放入槽位
        if(length <= 0){
            break;
        }
        if(rx_free_count > 0){
            --rx_free_count;
        }else{
            ++rx_next_unused;
        }

        int index = rx_frame_queue(rx_frames[slot], length);
        net_rx_queue_t *queue = &rx_queues[index];
        unsigned tail = (queue->head+queue->count)%RX_POOL_SIZE;

        rx_lengths[slot] = length;
        queue->slots[tail] = slot;
        ++queue->count;

        if(index == wanted){
            break;
        }
    }

    // 唤醒阻塞线程
    for(int i=0; i<RX_QUEUE_COUNT; ++i){
        unsigned ready = rx_queues[i].count;
        list_head *waiters = rx_wait_queues[i];
        while(ready>0 && !list_empty(waiters)){
            do_unblock(waiters->next);
            --ready;
        }
    }
}

static int net_recv_one(int index){
    net_rx_queue_t *queue = &rx_queues[index];
    if(queue->count == 0){
        if(!rx_has_listener()){
            return e1000_poll(rx_stage);
        }
        net_fill_rx(index);
        if(queue->count == 0){
            return 0;
        }
    }
    unsigned slot = queue->slots[queue->head];
    int length = rx_lengths[slot];
    memcpy(rx_stage, rx_frames[slot], (uint32_t)length);
    queue->head = (queue->head+1)%RX_POOL_SIZE;
    --queue->count;
    bool was_full = rx_pool_full();
    rx_free_slots[rx_free_count++] = slot;
    if(was_full){
        net_fill_rx(-1);
    }
    return length;
}

// FIFO解绑定
void net_release_rx_port(pid_t pid){
    for(int i=RX_LISTENER_0; i<RX_QUEUE_COUNT; ++i){
        net_rx_queue_t *queue = &rx_queues[i];
        if(queue->owner != pid){
            continue;
        }

        while(queue->count > 0){ // 清空该队列的包，归还槽位
            unsigned slot = queue->slots[queue->head];
            rx_free_slots[rx_free_count++] = slot;
            queue->head = (queue->head+1)%RX_POOL_SIZE;
            --queue->count;
        }

        queue->owner = 0;
        queue->port = 0;
        queue->head = 0;
    }
}

int do_net_recv(void *rxbuffer, int pkt_num, int *pkt_lens, int port){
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

    int index = rx_bind_port(port, current_running->pid);
    if(index < 0){
        return -1;
    }

    int total = 0;
    for(int i=0; i<pkt_num; ++i){
        int length = net_recv_one(index);
        // task1: 没有接受包则阻塞
        while(length == 0){
            do_block(&current_running->list, rx_wait_queues[index]);
            length = net_recv_one(index);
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

static void e1000_handle_rxdmt0(void){
    net_fill_rx(-1); // -1不可能匹配，因此处理所有帧
}

void net_poll_rx(void){
    for(int i=0; i<RX_QUEUE_COUNT; ++i){
        if(!list_empty(rx_wait_queues[i])){
            e1000_handle_rxdmt0();
            return;
        }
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