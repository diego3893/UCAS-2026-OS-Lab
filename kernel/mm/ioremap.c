#include <os/ioremap.h>
#include <os/mm.h>
#include <pgtable.h>
#include <type.h>

// maybe you can map it to IO_ADDR_START ?
static uintptr_t io_base = IO_ADDR_START;

/**
 * @brief 扫内核页表，找外设IO所需PTE
 * 
 * @param va 虚地址
 * @param create 是否创建新子表
 * @return PTE* va对应的PTE
 */
static PTE *walk_io_pte(uintptr_t va, int create){
    PTE *table = (PTE*)pa2kva(PGDIR_PA); // 扫内核页表
    for(int level=2; level>0; --level){
        unsigned shift = NORMAL_PAGE_SHIFT+level*PPN_BITS;
        unsigned index = (va>>shift)&(NUM_PTE_ENTRY-1);
        PTE *entry = &table[index];
        if(*entry == 0){
            if(!create){
                return NULL;
            }
            uintptr_t child = allocPage(1);
            if(child == 0){
                return NULL;
            }
            clear_pgdir(child);
            set_pfn(entry, kva2pa(child)>>NORMAL_PAGE_SHIFT);
            set_attribute(entry, _PAGE_PRESENT);
        }
        if(!(*entry&_PAGE_PRESENT) || (*entry&(_PAGE_READ|_PAGE_WRITE|_PAGE_EXEC))){
            return NULL;
        }
        table = (PTE *)pa2kva(get_pa(*entry));
    }

    return &table[(va>>NORMAL_PAGE_SHIFT)&(NUM_PTE_ENTRY-1)];
}

void *ioremap(unsigned long phys_addr, unsigned long size){
    // TODO: [p5-task1] map one specific physical region to virtual address
    const unsigned long io_end = IO_ADDR_START+(1UL<<30);
    const unsigned long pa_end = 1UL<<56;
    unsigned long page_offset = phys_addr&(PAGE_SIZE-1);
    unsigned long remaining = io_end-io_base;
    if(phys_addr==0 || phys_addr>=pa_end || size==0 || size>pa_end-phys_addr){
        return NULL;
    }
    if(page_offset>=remaining || size>remaining-page_offset){
        return NULL;
    }

    unsigned long pa_base = phys_addr-page_offset;
    unsigned long span = ROUND(page_offset+size, PAGE_SIZE); // 按4KB向上取整获得需要映射的字节数

    for(unsigned long off=0; off<span; off+=PAGE_SIZE){ // 逐页处理
        PTE *entry = walk_io_pte(io_base+off, 1);
        if(entry==NULL || *entry!=0){
            // 撤销本次映射的所有页
            while(off > 0){
                off -= PAGE_SIZE;
                *walk_io_pte(io_base+off, 0) = 0;
            }
            local_flush_tlb_all();
            return NULL;
        }
        set_pfn(entry, (pa_base+off)>>NORMAL_PAGE_SHIFT);
        set_attribute(entry, _PAGE_PRESENT|_PAGE_READ|_PAGE_WRITE|_PAGE_ACCESSED|_PAGE_DIRTY);
    }

    uintptr_t mapped = io_base+page_offset; // phys_addr的va
    io_base += span; // 分配起始位置后移，避免重复
    local_flush_tlb_all();
    return (void *)mapped;
}

void iounmap(void *io_addr)
{
    // TODO: [p5-task1] a very naive iounmap() is OK
    // maybe no one would call this function?
}
