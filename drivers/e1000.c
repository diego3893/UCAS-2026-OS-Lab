#include <e1000.h>
#include <type.h>
#include <os/string.h>
#include <os/time.h>
#include <assert.h>
#include <pgtable.h>

// E1000 Registers Base Pointer
volatile uint8_t *e1000;  // use virtual memory address

// E1000 Tx & Rx Descriptors
static struct e1000_tx_desc tx_desc_array[TXDESCS] __attribute__((aligned(16)));
static struct e1000_rx_desc rx_desc_array[RXDESCS] __attribute__((aligned(16)));

// E1000 Tx & Rx packet buffer
static char tx_pkt_buffer[TXDESCS][TX_PKT_SIZE];
static char rx_pkt_buffer[RXDESCS][RX_PKT_SIZE];

static unsigned tx_tail; // 发送队列尾指针
static unsigned tx_clean; // 发送队列头指针
static unsigned rx_next; // 接受队列 软件接下来处理的描述符
static unsigned rx_frame_len; // 接受帧长度
static bool rx_discarding; // 是否跳过当前接受描述符
static uint8_t rx_frame[RX_PKT_SIZE]; // 处理EOP=0
// static bool test_tx_hold = true;

// Fixed Ethernet MAC Address of E1000
static const uint8_t enetaddr[6] = {0x00, 0x0a, 0x35, 0x00, 0x1e, 0x53};

/**
 * e1000_reset - Reset Tx and Rx Units; mask and clear all interrupts.
 **/
static void e1000_reset(void)
{
	/* Turn off the ethernet interface */
    e1000_write_reg(e1000, E1000_RCTL, 0);
    e1000_write_reg(e1000, E1000_TCTL, 0);

	/* Clear the transmit ring */
    e1000_write_reg(e1000, E1000_TDH, 0);
    e1000_write_reg(e1000, E1000_TDT, 0);

	/* Clear the receive ring */
    e1000_write_reg(e1000, E1000_RDH, 0);
    e1000_write_reg(e1000, E1000_RDT, 0);

	/**
     * Delay to allow any outstanding PCI transactions to complete before
	 * resetting the device
	 */
    latency(1);

	/* Clear interrupt mask to stop board from generating interrupts */
    e1000_write_reg(e1000, E1000_IMC, 0xffffffff);

    /* Clear any pending interrupt events. */
    while (0 != e1000_read_reg(e1000, E1000_ICR)) ;
}

/**
 * e1000_configure_tx - Configure 8254x Transmit Unit after Reset
 **/
static void e1000_configure_tx(void){
    /* TODO: [p5-task1] Initialize tx descriptors */
    memset(tx_desc_array, 0, sizeof(tx_desc_array));
    for(unsigned i=0; i<TXDESCS; ++i){
        // 初始化每个描述符的buffer地址
        tx_desc_array[i].addr = kva2pa((uintptr_t)tx_pkt_buffer[i]); 
    }
    tx_tail = 0;
    tx_clean = 0;

    /* TODO: [p5-task1] Set up the Tx descriptor base address and length */
    uintptr_t tx_array_base_pa = kva2pa((uintptr_t)tx_desc_array);
    local_flush_dcache();
    e1000_write_reg(e1000, E1000_TDBAL, (uint32_t)tx_array_base_pa);
    e1000_write_reg(e1000, E1000_TDBAH, (uint32_t)(tx_array_base_pa>>32));
    e1000_write_reg(e1000, E1000_TDLEN, (uint32_t)sizeof(tx_desc_array));

    /* TODO: [p5-task1] Set up the HW Tx Head and Tail descriptor pointers */
    e1000_write_reg(e1000, E1000_TDH, 0);
    e1000_write_reg(e1000, E1000_TDT, 0);

    /* TODO: [p5-task1] Program the Transmit Control Register */
    uint32_t tctl = E1000_TCTL_EN|E1000_TCTL_PSP|(0x10U<<4)|(0x40U<<12); // 参见guidebook
    e1000_write_reg(e1000, E1000_TCTL, tctl);
}

/**
 * e1000_configure_rx - Configure 8254x Receive Unit after Reset
 **/
static void e1000_configure_rx(void){
    /* TODO: [p5-task2] Set e1000 MAC Address to RAR[0] */
    // 配置MAC，开启使能
    uint32_t ral = (uint32_t)enetaddr[0]|((uint32_t)enetaddr[1]<<8)|
                   ((uint32_t)enetaddr[2]<<16)|((uint32_t)enetaddr[3]<<24);
    uint32_t rah = (uint32_t)enetaddr[4]|((uint32_t)enetaddr[5]<<8)|E1000_RAH_AV;
    e1000_write_reg_array(e1000, E1000_RA, 0, ral);
    e1000_write_reg_array(e1000, E1000_RA, 1, rah);

    /* TODO: [p5-task2] Initialize rx descriptors */
    memset(rx_desc_array, 0, sizeof(rx_desc_array));
    for(unsigned i=0; i<RXDESCS; ++i){
        rx_desc_array[i].addr = kva2pa((uintptr_t)rx_pkt_buffer[i]);
    }
    rx_next = 0;
    rx_frame_len = 0;
    rx_discarding = false;

    /* TODO: [p5-task2] Set up the Rx descriptor base address and length */
    uintptr_t rx_array_base_pa = kva2pa((uintptr_t)rx_desc_array);
    local_flush_dcache();
    e1000_write_reg(e1000, E1000_RDBAL, (uint32_t)rx_array_base_pa);
    e1000_write_reg(e1000, E1000_RDBAH, (uint32_t)(rx_array_base_pa>>32));
    e1000_write_reg(e1000, E1000_RDLEN, (uint32_t)sizeof(rx_desc_array));

    /* TODO: [p5-task2] Set up the HW Rx Head and Tail descriptor pointers */
    e1000_write_reg(e1000, E1000_RDH, 0);
    e1000_write_reg(e1000, E1000_RDT, RXDESCS-1);

    /* TODO: [p5-task2] Program the Receive Control Register */
    e1000_write_reg(e1000, E1000_RCTL, E1000_RCTL_EN|E1000_RCTL_BAM|E1000_RCTL_SZ_2048);

    /* TODO: [p5-task4] Enable RXDMT0 Interrupt */
    e1000_write_reg(e1000, E1000_IMS, E1000_IMS_RXDMT0);
}

/**
 * e1000_init - Initialize e1000 device and descriptors
 **/
void e1000_init(void)
{
    /* Reset E1000 Tx & Rx Units; mask & clear all interrupts */
    e1000_reset();

    /* Configure E1000 Tx Unit */
    e1000_configure_tx();

    /* Configure E1000 Rx Unit */
    e1000_configure_rx();
}

unsigned e1000_tx_available(){
    if(e1000 == NULL){
        return 0;
    }
    local_flush_dcache();
    while(tx_clean != tx_tail){
        const volatile struct e1000_tx_desc *desc = &tx_desc_array[tx_clean];
        if(!(desc->status&E1000_TXD_STAT_DD)){
            break;
        }
        tx_clean = (tx_clean+1)%TXDESCS; // 回收所有DD=1的槽位
    }
    return (tx_clean+TXDESCS-tx_tail-1)%TXDESCS;
}

/**
 * e1000_transmit - Transmit packet through e1000 net device
 * @param txpacket - The buffer address of packet to be transmitted
 * @param length - Length of this packet
 * @return - Number of bytes that are transmitted successfully
 **/
int e1000_transmit(void *txpacket, int length){
    /* TODO: [p5-task1] Transmit one packet from txpacket */
    if(e1000==NULL || txpacket==NULL || length<=0 || length>TX_PKT_SIZE){
        return -1;
    }
    if(e1000_tx_available() == 0){
        return 0;
    }
    struct e1000_tx_desc *desc = &tx_desc_array[tx_tail];
    memcpy((uint8_t*)tx_pkt_buffer[tx_tail], txpacket, (uint32_t)length); 
    // 数据搬到发送buffer

    desc->length = (uint16_t)length;
    desc->cmd = E1000_TXD_CMD_EOP|E1000_TXD_CMD_IFCS|E1000_TXD_CMD_RS;
    desc->status = 0;
    local_flush_dcache();
    tx_tail = (tx_tail+1)%TXDESCS;
    e1000_write_reg(e1000, E1000_TDT, tx_tail); // TDT+1，交给网卡
    // if(!test_tx_hold){
    //     e1000_write_reg(e1000, E1000_TDT, tx_tail);
    // }
    return length;
}

// void e1000_test_release_tx(void){
//     if(test_tx_hold){
//         test_tx_hold = false;
//         e1000_write_reg(e1000, E1000_TDT, tx_tail);
//     }
// }

/**
 * e1000_poll - Receive packet through e1000 net device
 * @param rxbuffer - The address of buffer to store received packet
 * @return - Length of received packet
 **/
int e1000_poll(void *rxbuffer){
    /* TODO: [p5-task2] Receive one packet and put it into rxbuffer */
    if(e1000==NULL || rxbuffer==NULL){
        return -1;
    }
    for(unsigned scanned=0; scanned<RXDESCS; ++scanned){
        unsigned idx = rx_next;
        volatile struct e1000_rx_desc *desc = &rx_desc_array[idx];

        local_flush_dcache();
        uint8_t status = desc->status;
        if(!(status&E1000_RXD_STAT_DD)){
            return 0;
        }

        local_flush_dcache();
        uint16_t length = desc->length;
        bool end_of_packet = (status&E1000_RXD_STAT_EOP)!=0;

        if(!rx_discarding){
            if(length > sizeof(rx_frame)-rx_frame_len){ // 缓冲区空间不足，丢包处理
                rx_discarding = true;
            }else{
                memcpy(rx_frame+rx_frame_len, rx_pkt_buffer[idx], length);
                rx_frame_len += length;
            }
        }

        bool deliver = end_of_packet && !rx_discarding;
        desc->status = 0;
        local_flush_dcache();
        e1000_write_reg(e1000, E1000_RDT, idx);
        rx_next = (idx+1)%RXDESCS;
        if(!end_of_packet){
            continue;
        }

        unsigned frame_length = rx_frame_len;
        rx_frame_len = 0;
        rx_discarding = false;

        // 交付拼接之后的完整数据包
        if(deliver && frame_length>0){
            memcpy(rxbuffer, rx_frame, frame_length);
            return (int)frame_length;
        }
    }

    return 0;
}