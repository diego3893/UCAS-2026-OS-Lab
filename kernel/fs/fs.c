#include <os/fs.h>
#include <os/kernel.h>
#include <os/mm.h>
#include <os/sched.h>
#include <os/string.h>
#include <os/time.h>
#include <printk.h>

#define FS_MAGIC          0x50465336U
#define FS_VERSION        1U
#define FS_SECTOR_SIZE    512U
#define FS_START_SECTOR   1048576U
#define FS_BLOCK_SIZE     4096U
#define FS_BLOCK_SECTORS  (FS_BLOCK_SIZE/FS_SECTOR_SIZE)
#define FS_BLOCK_COUNT    131072U
#define FS_INODE_COUNT    8192U

#define FS_INODE_MAP      1U
#define FS_BLOCK_MAP      2U
#define FS_INODE_TABLE    6U
#define FS_DATA_START     262U

#define FS_BITS_PER_BLOCK (FS_BLOCK_SIZE*8U)
#define FS_DIRECT_COUNT   12U // 12个直接块号
#define FS_PATH_SIZE      256U // 路径缓冲区大小
#define FS_NAME_SIZE      60U
#define FS_TYPE_DIR       1U
#define FS_TYPE_FILE 2U
// #define FS_FILE_MAX (FS_DIRECT_COUNT*FS_BLOCK_SIZE)
#define FS_CHANGE_LIMIT   12 // 一次修改时的暂存块个数

#define FS_PTRS_PER_BLOCK (FS_BLOCK_SIZE/sizeof(uint32_t))
#define FS_FILE_MAX (512ULL*1024*1024)


typedef struct{
    uint32_t magic;
    uint32_t version;
    uint32_t start_sector;
    uint32_t block_size;
    uint32_t block_count;
    uint32_t inode_count;
    uint32_t inode_map;
    uint32_t block_map;
    uint32_t inode_table;
    uint32_t data_start;
    uint32_t root_inode;
}fs_super_t;

typedef struct{
    uint16_t type;
    uint16_t mode;
    uint32_t links;
    uint64_t size;
    uint64_t mtime;
    uint32_t direct[FS_DIRECT_COUNT];
    uint32_t indirect;
    uint32_t double_indirect;
    uint8_t reserved[48];
}fs_inode_t;

typedef struct{
    uint32_t inode;
    char name[FS_NAME_SIZE];
}fs_dentry_t;

#define FS_INODES_PER_BLOCK (FS_BLOCK_SIZE/sizeof(fs_inode_t))
#define FS_DENTRIES_PER_BLOCK (FS_BLOCK_SIZE/sizeof(fs_dentry_t))

typedef union{
    uint8_t bytes[FS_BLOCK_SIZE]; // 按字节访问
    fs_inode_t inodes[FS_INODES_PER_BLOCK]; // 按inode访问
    fs_dentry_t entries[FS_DENTRIES_PER_BLOCK]; // 按目录项访问
    uint32_t pointers[FS_PTRS_PER_BLOCK]; // 按间接索引项访问
}fs_block_t;

// {块号, 块内的目录项idx, 父目录的直接索引号}
typedef struct{
    uint32_t block;
    uint32_t index;
    uint32_t direct_index;
}fs_dir_slot_t;

static const fs_super_t expected_super = {
    .magic = FS_MAGIC,
    .version = FS_VERSION,
    .start_sector = FS_START_SECTOR,
    .block_size = FS_BLOCK_SIZE,
    .block_count = FS_BLOCK_COUNT,
    .inode_count = FS_INODE_COUNT,
    .inode_map = FS_INODE_MAP,
    .block_map = FS_BLOCK_MAP,
    .inode_table = FS_INODE_TABLE,
    .data_start = FS_DATA_START,
    .root_inode = FS_ROOT_INODE
};

static fs_block_t io __attribute__((aligned(FS_BLOCK_SIZE))); // 4KB块缓冲
static fs_block_t before[FS_CHANGE_LIMIT] __attribute__((aligned(FS_BLOCK_SIZE))); // 保存原内容，便于恢复
static fs_block_t changes[FS_CHANGE_LIMIT] __attribute__((aligned(FS_BLOCK_SIZE))); // 修改后块buffer，检查后写回
static uint32_t change_blocks[FS_CHANGE_LIMIT]; // 修改块idx
static uint16_t open_refs[FS_INODE_COUNT]; // 每个inode当前被多少个fd打开
static int change_count;
static int fs_allowed; // 能否使用，若恢复失败则为0
static int fs_ready; // 是否成功加载

static int disk_read_block(uint32_t block, fs_block_t *buffer){
    if(block >= FS_BLOCK_COUNT){
        return -1;
    }
    unsigned sector = FS_START_SECTOR+block*FS_BLOCK_SECTORS;
    unsigned pa = (unsigned)kva2pa((uintptr_t)buffer);
    return bios_sd_read(pa, FS_BLOCK_SECTORS, sector)<0 ? -1 : 0;
}

static int write_block(uint32_t block, const fs_block_t *buffer){
    if(block >= FS_BLOCK_COUNT){
        return -1;
    }
    unsigned sector = FS_START_SECTOR+block*FS_BLOCK_SECTORS;
    unsigned pa = (unsigned)kva2pa((uintptr_t)buffer);
    return bios_sd_write(pa, FS_BLOCK_SECTORS, sector)<0 ? -1 : 0;
}

#define FS_CACHE_SLOTS 4096U

typedef struct{
    fs_block_t *data; // 指向块
    uint32_t block; // 块号
    int valid;
    int dirty;
} fs_cache_entry_t;

static fs_cache_entry_t cache[FS_CACHE_SLOTS];
static uint32_t cache_dirty; // 还有多少缓存块未写回
static uint32_t flush_cursor; // 当前扫描缓存的光标
static int cache_online; // 是否启用cache
static uint64_t flush_due; // cache刷新时间

enum { FS_WRITE_THROUGH, FS_WRITE_BACK };
static int page_cache_policy = FS_WRITE_THROUGH;
static uint32_t write_back_freq = 30;

/**
 * @brief 查找cache槽位
 * 
 * @param block 块号
 * @param fill 是否分配
 * @return fs_cache_entry_t* 找到的cache槽位
 */
static fs_cache_entry_t *cache_entry(uint32_t block, int fill){
    if(!cache_online || block>=FS_BLOCK_COUNT){
        return NULL;
    }
    uint32_t first = (block*2654435761U)>>(32-12); // 乘一个哈希乘法常数，分散查找起始点
    for(uint32_t i=0; i<FS_CACHE_SLOTS; ++i){
        fs_cache_entry_t *entry = &cache[(first+i)&(FS_CACHE_SLOTS-1)];
        if(entry->valid){
            if(entry->block == block){
                return entry;
            }
            continue;
        }
        if(!fill){
            return NULL;
        }
        if(entry->data == NULL){
            entry->data = (fs_block_t *)allocPage(1);
        }
        if(entry->data==NULL || disk_read_block(block, entry->data)<0){
            return NULL;
        }
        entry->block = block;
        entry->valid = 1;
        entry->dirty = 0;
        return entry;
    }
    return NULL;
}

static int read_block(uint32_t block, fs_block_t *buffer){
    fs_cache_entry_t *entry = cache_entry(block, 1);
    if(entry == NULL){ // 无有效槽位直接从磁盘读取
        return disk_read_block(block, buffer);
    }
    memcpy(buffer->bytes, entry->data->bytes, FS_BLOCK_SIZE);
    return 0;
}

/**
 * @brief 将buffer的修改传给cache
 * 
 * @param block 块号
 * @param data buffer的数据
 * @param dirty 是否有修改
 */
static void update_cache(uint32_t block, const fs_block_t *data, int dirty){
    fs_cache_entry_t *entry = cache_entry(block, 0);
    if(entry == NULL){
        return;
    }
    memcpy(entry->data->bytes, data->bytes, FS_BLOCK_SIZE);
    if(dirty && !entry->dirty){
        entry->dirty = 1;
        ++cache_dirty;
    }
}

/**
 * @brief 刷新至多budge个脏块
 * 
 * @param budget 刷新块上限
 * @return int 返回0表示没有脏块，1表示下一批继续，-1表示SD写入失败
 */
static int flush_cache(uint32_t budget){
    for(uint32_t scanned=0; scanned<FS_CACHE_SLOTS && budget>0 && cache_dirty>0; ++scanned){
        fs_cache_entry_t *entry = &cache[flush_cursor];
        flush_cursor = (flush_cursor+1)&(FS_CACHE_SLOTS-1);
        if(!entry->dirty){
            continue;
        }
        if(write_block(entry->block, entry->data) < 0){
            return -1;
        }
        entry->dirty = 0;
        --cache_dirty;
        --budget;
    }
    return cache_dirty>0 ? 1 : 0;
}

// 同步所有脏数据块和元数据块，保留当前策略及定时写回时间。
long do_sync(void){
    if(!fs_ready){
        return -1;
    }
    return flush_cache(FS_CACHE_SLOTS)==0 ? 0 : -1;
}

// 获取下一次刷新cache的定时器
static void schedule_flush(void){
    flush_due = get_ticks()+(uint64_t)write_back_freq*time_base;
}

void fs_timer(void){
    if(!fs_ready || page_cache_policy!=FS_WRITE_BACK || get_ticks()<flush_due){
        return;
    }
    if(flush_cache(4) != 1){ // 脏块处理未完成，不刷新定时器，这样每次时间中断都可以写回，不需要等完整周期
        schedule_flush();
    }
}

// 是否是数据区
static int is_data_block(uint32_t block){
    return block>=FS_DATA_START && block<FS_BLOCK_COUNT;
}

// 确定block在buffer中的idx
static int find_change(uint32_t block){
    for(int i=0; i<change_count; ++i){
        if(change_blocks[i] == block){
            return i;
        }
    }
    return -1;
}

// 将准备被修改的块放入change buf
static fs_block_t *edit_block(uint32_t block){
    int index = find_change(block);
    if(index >= 0){
        return &changes[index];
    }
    
    index = change_count;
    if(index==FS_CHANGE_LIMIT || read_block(block, &before[index])<0){
        return NULL;
    }
    memcpy(changes[index].bytes, before[index].bytes, FS_BLOCK_SIZE);
    change_blocks[index] = block;
    ++change_count;
    return &changes[index];
}

// 写回一轮change buf
static int commit_changes(void){
    if(cache_online && page_cache_policy==FS_WRITE_BACK){ // 如果是写穿透，就直接写盘，然后更新cache
        int cached = 0;
        while(cached<change_count && cache_entry(change_blocks[cached], 1)!=NULL){
            ++cached;
        }
        // 能全部分配到cache，就直接写入cache即可
        if(cached == change_count){
            for(int i=0; i<change_count; ++i){
                update_cache(change_blocks[i], &changes[i], 1);
            }
            change_count = 0;
            return 0;
        }

        // 缓存容不下整批修改时，先刷掉旧脏块，再走下面的直接写盘
        if(flush_cache(FS_CACHE_SLOTS) != 0){
            change_count = 0;
            return -1;
        }
    }
    for(int i=0; i<change_count; ++i){
        if(write_block(change_blocks[i], &changes[i]) == 0){
            continue;
        }
        // 写入失败，从当前块开始恢复
        for(int j=i; j>=0; --j){
            if(write_block(change_blocks[j], &before[j]) < 0){ // 恢复失败，fs标记为不可用
                fs_ready = 0;
                fs_allowed = 0;
            }
        }
        if(!fs_allowed){
            printk("fs: rollback failed\n");
        }
        return -1;
    }
    for(int i=0; i<change_count; ++i){ // 保持缓存和磁盘内容一致
        update_cache(change_blocks[i], &changes[i], 0);
    }
    change_count = 0;
    return 0;
}

// 检查bit是否置1
static int bit_is_set(const fs_block_t *map, uint32_t bit){
    return (map->bytes[bit/8]&(1U<<(bit%8)))!=0;
}

// 按照used分别置为1或0
static void update_bit(fs_block_t *map, uint32_t bit, int used){
    uint8_t mask = 1U<<(bit%8);
    if(used){
        map->bytes[bit/8] |= mask;
    }else{
        map->bytes[bit/8] &= (uint8_t)~mask;
    }
}

// 找位图区间中的第一个非1 bit，置1后返回bit
static uint32_t alloc_bit(uint32_t map_base, uint32_t first, uint32_t end){
    for(uint32_t bit=first; bit<end; ){
        uint32_t block = map_base+bit/FS_BITS_PER_BLOCK;
        uint32_t offset = bit%FS_BITS_PER_BLOCK;
        int index = find_change(block);
        const fs_block_t *map = &io; // io作为单块buf放入待修改块
        if(index >= 0){
            map = &changes[index];
        }else if(read_block(block, &io) < 0){
            return 0;
        }

        for(; bit<end && offset<FS_BITS_PER_BLOCK; ++bit, ++offset){
            if(bit_is_set(map, offset)){
                continue;
            }
            fs_block_t *edited = edit_block(block);
            if(edited == NULL){
                return 0;
            }
            update_bit(edited, offset, 1);
            return bit;
        }
    }
    return 0;
}

// 将bit位置0
static int free_bit(uint32_t map_base, uint32_t bit){
    uint32_t offset = bit%FS_BITS_PER_BLOCK;
    fs_block_t *map = edit_block(map_base+bit/FS_BITS_PER_BLOCK);
    if(map==NULL || !bit_is_set(map, offset)){
        return -1;
    }
    update_bit(map, offset, 0);
    return 0;
}

// 将目标inode读入*node，并判断合法性
static int read_inode(uint32_t inode, fs_inode_t *node){
    if(inode==0 || inode>=FS_INODE_COUNT){
        return -1;
    }
    uint32_t block = FS_INODE_TABLE+inode/FS_INODES_PER_BLOCK;
    if(read_block(block, &io) < 0){
        return -1;
    }
    *node = io.inodes[inode%FS_INODES_PER_BLOCK];
    return node->type==0 ? -1 : 0;
}

static int read_dir_inode(uint32_t inode, fs_inode_t *node){
    // dir_inode检查
    if(read_inode(inode, node)<0 || node->type!=FS_TYPE_DIR || !is_data_block(node->direct[0])){
        return -1;
    }
    return 0;
}

// 将*node写入inode中，并放回块buf中
static int stage_inode(uint32_t inode, const fs_inode_t *node){
    uint32_t block = FS_INODE_TABLE+inode/FS_INODES_PER_BLOCK;
    fs_block_t *edited = edit_block(block);
    if(edited == NULL){
        return -1;
    }
    edited->inodes[inode%FS_INODES_PER_BLOCK] = *node;
    return 0;
}

static void set_dentry(fs_dentry_t *entry, uint32_t inode, const char *name){
    memset(entry, 0, sizeof(*entry));
    entry->inode = inode;
    strcpy(entry->name, name);
}

// 将dentry的修改写回数据块，从mkdir中抽出给其他功能复用
static int stage_dentry(fs_inode_t *parent, fs_dir_slot_t slot, uint32_t inode, const char *name){
    int new_parent_block = slot.block==0; // slot未取到有效槽位
    if(new_parent_block){ // 父目录当前块目录项已满，需要扩容
        uint32_t i = 0;
        while(i<FS_DIRECT_COUNT && parent->direct[i]!=0){
            ++i;
        }
        if(i == FS_DIRECT_COUNT){
            return -1;
        }
        uint32_t block = alloc_bit(FS_BLOCK_MAP, FS_DATA_START, FS_BLOCK_COUNT);
        if(block == 0){
            return -1;
        }
        parent->direct[i] = block;
        slot = (fs_dir_slot_t){block, 0, i};
    }
    fs_block_t *parent_data = edit_block(slot.block);
    if(parent_data == NULL){
        return -1;
    }
    if(new_parent_block){
        memset(parent_data, 0, sizeof(*parent_data));
    }
    set_dentry(&parent_data->entries[slot.index], inode, name); // 父目录写入新文件的dentry
    return 0;
}

// 为目录新建inode，first_block由调用者分配
static fs_inode_t new_dir_inode(uint32_t first_block){
    fs_inode_t node = {0};
    node.type = FS_TYPE_DIR;
    node.mode = 0755;
    node.links = 2;
    node.size = 2*sizeof(fs_dentry_t); // 已存在. 和.. 两项
    node.mtime = get_ticks();
    node.direct[0] = first_block;
    return node;
}

static void print_layout(void){
    printk("fs: start sector %u, %u blocks of %u bytes\n",
           FS_START_SECTOR, FS_BLOCK_COUNT, FS_BLOCK_SIZE);
    printk("fs: inode map=%u, block map=%u, inode table=%u, data=%u\n",
           FS_INODE_MAP, FS_BLOCK_MAP, FS_INODE_TABLE, FS_DATA_START);
    printk("fs: inode=%u bytes, dentry=%u bytes\n",
           (unsigned)sizeof(fs_inode_t), (unsigned)sizeof(fs_dentry_t));
}

// 格式化fs
static int format_fs(void){
    // 设置inode
    memset(&io, 0, sizeof(io));
    update_bit(&io, 0, 1); // inode0无效
    update_bit(&io, FS_ROOT_INODE, 1); // root inode used
    if(write_block(FS_INODE_MAP, &io) < 0){ // inode位图中前两位置1
        return -1;
    }
    // 设置block map
    for(uint32_t block=FS_BLOCK_MAP; block<FS_INODE_TABLE; ++block){
        memset(&io, 0, sizeof(io));
        if(block == FS_BLOCK_MAP){
            // 前262个为fs占用，263为root_inode的第一个数据区
            for(uint32_t bit=0; bit<=FS_DATA_START; ++bit){
                update_bit(&io, bit, 1);
            }
        }
        if(write_block(block, &io) < 0){
            return -1;
        }
    }
    // 设置inode，为根目录分配
    for(uint32_t block=FS_INODE_TABLE; block<FS_DATA_START; ++block){
        memset(&io, 0, sizeof(io));
        if(block == FS_INODE_TABLE){
            io.inodes[FS_ROOT_INODE] = new_dir_inode(FS_DATA_START);
        }
        if(write_block(block, &io) < 0){
            return -1;
        }
    }
    // 设置根目录初始项目
    memset(&io, 0, sizeof(io));
    set_dentry(&io.entries[0], FS_ROOT_INODE, ".");
    set_dentry(&io.entries[1], FS_ROOT_INODE, "..");
    if(write_block(FS_DATA_START, &io) < 0){
        return -1;
    }
    // 写入superblock
    memset(&io, 0, sizeof(io));
    memcpy(io.bytes, (const uint8_t *)&expected_super, sizeof(expected_super));
    unsigned pa = (unsigned)kva2pa((uintptr_t)&io);
    return bios_sd_write(pa, 1, FS_START_SECTOR)<0 ? -1 : 0;
}

static int collect_unlinked_files(void);
static int finish_mount(void);

long do_mkfs(void){
    if(!fs_allowed){
        return -1;
    }
    unsigned pa = (unsigned)kva2pa((uintptr_t)&io);
    ///////// 添加输出 ///////////
    int rc = bios_sd_read(pa, 1, FS_START_SECTOR);
    if(rc < 0){
        printk("fs: read superblock sector=%u rc=%d\n", FS_START_SECTOR, rc);
        return -1;
    }
    fs_super_t super;
    memcpy((uint8_t *)&super, io.bytes, sizeof(super));
    printk("fs: superblock magic=0x%x\n", super.magic);
    if(super.magic == FS_MAGIC){
        const uint8_t *expected = (const uint8_t *)&expected_super;
        for(uint32_t i=0; i<sizeof(super); ++i){
            if(io.bytes[i] != expected[i]){
                return -1;
            }
        }
        fs_inode_t root;
        if(read_dir_inode(FS_ROOT_INODE, &root) < 0){
            return -1;
        }
        if(!fs_ready && (collect_unlinked_files()<0 || finish_mount()<0)){
            return -1;
        }
        printk("fs: existing filesystem\n");
        return 0;
    }

    if(fs_ready){
        return -1;
    }
    if(format_fs()<0 || finish_mount()<0){
        return -1;
    }
    printk("fs: filesystem created\n");
    print_layout();
    return 0;
}

// 使用mkfs初始化fs
void fs_init(uint64_t swap_end_sector){
    fs_allowed = swap_end_sector<=FS_START_SECTOR;
    if(!fs_allowed){
        printk("fs: filesystem overlaps the image or swap area\n");
        return;
    }
    if(do_mkfs() < 0){
        printk("fs: startup mount failed\n");
    }
}

// 对区间内的1计数
static int count_used(uint32_t map_base, uint32_t first, uint32_t end){
    int used = 0;
    for(uint32_t bit=first; bit<end; ){
        uint32_t block = map_base+bit/FS_BITS_PER_BLOCK;
        uint32_t offset = bit%FS_BITS_PER_BLOCK;
        if(read_block(block, &io) < 0){
            return -1;
        }
        for(; bit<end && offset<FS_BITS_PER_BLOCK; ++bit, ++offset){
            used += bit_is_set(&io, offset);
        }
    }
    return used;
}

long do_statfs(void){
    if(!fs_ready){
        return -1;
    }
    int used_inodes = count_used(FS_INODE_MAP, 1, FS_INODE_COUNT);
    int used_data = count_used(FS_BLOCK_MAP, FS_DATA_START, FS_BLOCK_COUNT);
    if(used_inodes<0 || used_data<0){
        return -1;
    }
    print_layout();
    printk("fs: %u sectors, data blocks %d/%u, inodes %d/%u\n",
           FS_BLOCK_COUNT*FS_BLOCK_SECTORS, used_data,
           FS_BLOCK_COUNT-FS_DATA_START, used_inodes, FS_INODE_COUNT-1);
    return 0;
}

// 拷贝用户传入的路径到内核态buf
static int copy_path(uintptr_t va, char *path){
    if(va == 0){
        return -1;
    }
    uintptr_t pgdir = current_running->pgdir;
    const PTE required = _PAGE_PRESENT|_PAGE_USER|_PAGE_READ;
    uint32_t copied = 0;
    while(copied<FS_PATH_SIZE && va<USER_VA_LIMIT){
        PTE *entry = walk_user_pte(pgdir, va, 0);
        if(entry!=NULL && (*entry&_PAGE_SWAPPED)){
            if(swap_handle_fault(pgdir, va, _PAGE_READ) < 0){
                return -1;
            }
            entry = walk_user_pte(pgdir, va, 0);
        }
        if(entry==NULL || (*entry&required)!=required){
            return -1;
        }
        uintptr_t offset = va&(PAGE_SIZE-1);
        const char *src = (const char *)(pa2kva(get_pa(*entry))+offset);
        uint32_t available = PAGE_SIZE-offset;
        for(uint32_t i=0; i<available && copied<FS_PATH_SIZE; ++i){
            char ch = src[i];
            path[copied] = ch;
            if(ch == '\0'){
                return copied>0 ? 0 : -1;
            }
            ++copied;
            ++va;
        }
    }
    return -1;
}

// 返回目录项中的inode号。0表示没有该名字，-1表示读盘或目录内容有误。
static int scan_name(const fs_inode_t *dir, const char *name, fs_dir_slot_t *found, fs_dir_slot_t *vacant){
    for(uint32_t i=0; i<FS_DIRECT_COUNT; ++i){
        uint32_t block = dir->direct[i];
        if(block == 0){
            continue;
        }
        if(!is_data_block(block) || read_block(block, &io)<0){
            return -1;
        }

        for(uint32_t j=0; j<FS_DENTRIES_PER_BLOCK; ++j){
            const fs_dentry_t *entry = &io.entries[j];
            if(entry->inode == 0){
                if(vacant!=NULL && vacant->block==0){
                    *vacant = (fs_dir_slot_t){block, j, i}; // 记录首个空槽
                }
                continue;
            }
            if(entry->inode>=FS_INODE_COUNT || entry->name[FS_NAME_SIZE-1]!='\0'){
                return -1;
            }
            if(strcmp(entry->name, name) == 0){
                if(found != NULL){
                    *found = (fs_dir_slot_t){block, j, i}; // dir->direct[i]指向block，其中第j条目录项是所需的
                }
                return (int)entry->inode;
            }
        }
    }
    return 0;
}

#define FS_NAME_BUCKETS 1024U

typedef struct{
    uint32_t generation;
    uint32_t parent;
    uint32_t inode;
    char name[FS_NAME_SIZE];
} fs_name_entry_t; // 名字缓存，根据名字直接获得inode号以及父节点

static fs_name_entry_t name_cache[FS_NAME_BUCKETS];
static uint32_t name_generation = 1;

static void forget_names(void){ // 全局代数+1，旧缓存失效
    ++name_generation;
    if(name_generation == 0){
        memset(name_cache, 0, sizeof(name_cache));
        name_generation = 1;
    }
}

// 与scan name相比，多传入一个parent，用于计算哈希
static int find_name(uint32_t parent, const fs_inode_t *dir, const char *name,
                     fs_dir_slot_t *found, fs_dir_slot_t *vacant){
    if(!cache_online || found!=NULL || vacant!=NULL){
        return scan_name(dir, name, found, vacant);
    }
    uint32_t hash = parent;
    for(const char *p=name; *p; ++p){
        hash = hash*31U+(uint8_t)*p; // 计算哈希
    }
    fs_name_entry_t *entry = &name_cache[hash&(FS_NAME_BUCKETS-1)];
    if(entry->generation==name_generation && entry->parent==parent && strcmp(entry->name, name)==0){ // hash hit
        return (int)entry->inode;
    }
    //hash miss
    int inode = scan_name(dir, name, NULL, NULL);
    if(inode > 0){
        entry->generation = name_generation;
        entry->parent = parent;
        entry->inode = (uint32_t)inode;
        strcpy(entry->name, name);
    }
    return inode;
}

static int commit_directory_changes(void){
    int result = commit_changes();
    if(result == 0){
        forget_names(); // write_file只调用commit_changes，不会触发缓存失效
    }
    return result;
}

// 解析路径，获取目标inode
static int resolve_dir(const char *path, uint32_t cwd){
    uint32_t inode = *path=='/' ? FS_ROOT_INODE : cwd; // 判断绝对路径还是相对路径
    fs_inode_t dir;
    while(*path){
        if(*path == '/'){
            ++path;
            continue;
        }
        char name[FS_NAME_SIZE];
        uint32_t length = 0;
        while(*path && *path!='/'){
            if(length == FS_NAME_SIZE-1){
                return -1;
            }
            name[length++] = *path++;
        }
        name[length] = '\0';
        if(read_dir_inode(inode, &dir) < 0){
            return -1;
        }
        int next = find_name(inode, &dir, name, NULL, NULL); // 根据名字读取目录项的inode
        if(next <= 0){
            return -1;
        }
        inode = (uint32_t)next;
    }
    return read_dir_inode(inode, &dir)<0 ? -1 : (int)inode;
}

// 处理父目录，name返回子目录项
static int resolve_parent(char *path, uint32_t cwd, char **name){
    char *end = path+strlen(path);
    while(end>path && end[-1]=='/'){ // 去除末尾的 /
        *--end = '\0';
    }
    char *leaf = end;
    while(leaf>path && leaf[-1]!='/'){
        --leaf;
    }
    if(leaf==end || end-leaf>=FS_NAME_SIZE || strcmp(leaf, ".")==0 || strcmp(leaf, "..")==0){ // 子目录不能是. 或者..
        return -1;
    }
    *name = leaf;
    if(leaf == path){
        return (int)cwd;
    }
    if(leaf == path+1){
        return FS_ROOT_INODE;
    }
    leaf[-1] = '\0'; // 父目录末尾写\0
    return resolve_dir(path, cwd);
}

long do_cd(uintptr_t user_path){
    address_space_t *space = current_running->space;
    char path[FS_PATH_SIZE];
    if(!fs_ready || space==NULL || copy_path(user_path, path)<0){
        return -1;
    }
    int inode = resolve_dir(path, space->cwd_inode);
    if(inode < 0){
        return -1;
    }
    space->cwd_inode = (uint32_t)inode; // 进程cwd更新
    return 0;
}

// 从mkdir中抽出来的核心功能
static long make_dir(char *path, uint32_t cwd){
    char *name;
    int parent_inode = resolve_parent(path, cwd, &name);
    fs_inode_t parent;
    fs_dir_slot_t slot = {0};
    if(parent_inode<0 || read_dir_inode((uint32_t)parent_inode, &parent)<0 
        || find_name((uint32_t)parent_inode, &parent, name, NULL, &slot)!=0){
        // 保证父目录下没有name文件，slot保存空dentry槽位
        return -1;
    }

    change_count = 0;
    // 为新建文件分配inode和数据块
    uint32_t inode = alloc_bit(FS_INODE_MAP, FS_ROOT_INODE+1, FS_INODE_COUNT);
    uint32_t child_block = alloc_bit(FS_BLOCK_MAP, FS_DATA_START, FS_BLOCK_COUNT);
    if(inode==0 || child_block==0){
        return -1;
    }

    // 建立两个默认目录项
    fs_block_t *child_data = edit_block(child_block);
    if(child_data == NULL){
        return -1;
    }
    memset(child_data, 0, sizeof(*child_data));
    set_dentry(&child_data->entries[0], inode, ".");
    set_dentry(&child_data->entries[1], (uint32_t)parent_inode, "..");

    if(stage_dentry(&parent, slot, inode, name) < 0){
        return -1;
    }

    fs_inode_t child = new_dir_inode(child_block);
    parent.size += sizeof(fs_dentry_t);
    ++parent.links;
    parent.mtime = get_ticks();

    if(stage_inode(inode, &child)<0 || stage_inode((uint32_t)parent_inode, &parent)<0){
        return -1;
    }
    return commit_directory_changes();
}

long do_mkdir(uintptr_t user_path){
    address_space_t *space = current_running->space;
    char path[FS_PATH_SIZE];
    if(!fs_ready || space==NULL || copy_path(user_path, path)<0){
        return -1;
    }
    return make_dir(path, space->cwd_inode);
}

static int block_has_entry(const fs_block_t *block, uint32_t first){
    for(uint32_t i=first; i<FS_DENTRIES_PER_BLOCK; ++i){
        if(block->entries[i].inode != 0){
            return 1;
        }
    }
    return 0;
}

static int remove_dentry(fs_inode_t *parent, fs_dir_slot_t slot){
    fs_block_t *parent_data = edit_block(slot.block);
    if(parent_data == NULL){
        return -1;
    }

    memset(&parent_data->entries[slot.index], 0, sizeof(fs_dentry_t));
    // 父目录的扩展块如果已空，也归还
    if(slot.direct_index!=0 && !block_has_entry(parent_data, 0)){
        if(free_bit(FS_BLOCK_MAP, slot.block) < 0){
            return -1;
        }
        parent->direct[slot.direct_index] = 0;
    }
    return 0;
}

static int dir_is_empty(const fs_inode_t *dir){
    for(uint32_t i=0; i<FS_DIRECT_COUNT; ++i){
        uint32_t block = dir->direct[i];
        if(block == 0){
            continue;
        }
        if(!is_data_block(block) || read_block(block, &io)<0){
            return 0;
        }
        if(block_has_entry(&io, i==0 ? 2 : 0)){ // 首块跳过默认两项
            return 0;
        }
    }
    return 1;
}

long do_rmdir(uintptr_t user_path){
    address_space_t *space = current_running->space;
    char path[FS_PATH_SIZE];
    char *name;
    if(!fs_ready || space==NULL || copy_path(user_path, path)<0){
        return -1;
    }

    int parent_inode = resolve_parent(path, space->cwd_inode, &name);
    fs_inode_t parent;
    if(parent_inode<0 || read_dir_inode((uint32_t)parent_inode, &parent)<0){
        return -1;
    }
    fs_dir_slot_t slot;
    int inode = find_name((uint32_t)parent_inode, &parent, name, &slot, NULL); // 父目录中查找name，slot指向name的dentry
    fs_inode_t child;
    if(inode<=(int)FS_ROOT_INODE || inode==parent_inode || read_dir_inode((uint32_t)inode, &child)<0 || !dir_is_empty(&child)){
        return -1;
    }
    // 被删除的路径上不能有进程
    for(int i=0; i<NUM_MAX_TASK; ++i){
        address_space_t *owner = pcb[i].space;
        if(owner!=NULL && owner->live>0 && owner->cwd_inode==(uint32_t)inode){
            return -1;
        }
    }
    if(parent.size<3*sizeof(fs_dentry_t) || parent.links<3){ // 父目录至少有两个links，即. 和..
        return -1;
    }

    change_count = 0;
    if(remove_dentry(&parent, slot) < 0){
        return -1;
    }
    for(uint32_t i=0; i<FS_DIRECT_COUNT; ++i){ // 清空child
        uint32_t block = child.direct[i];
        if(block!=0 && free_bit(FS_BLOCK_MAP, block)<0){
            return -1;
        }
    }
    parent.size -= sizeof(fs_dentry_t);
    --parent.links;
    parent.mtime = get_ticks();
    fs_inode_t empty = {0};

    if(free_bit(FS_INODE_MAP, (uint32_t)inode)<0 || stage_inode((uint32_t)inode, &empty)<0 || stage_inode((uint32_t)parent_inode, &parent)<0){
        return -1;
    }
    return commit_directory_changes();
}

// 从touch中抽出来的核心功能
static long create_file(char *path, uint32_t cwd){
    if(path[strlen(path)-1] == '/'){ // touch对象不能是目录
        return -1;
    }

    char *name;
    int parent_inode = resolve_parent(path, cwd, &name);
    fs_inode_t parent;
    fs_dir_slot_t slot = {0};
    if(parent_inode<0 || read_dir_inode((uint32_t)parent_inode, &parent)<0 
        || find_name((uint32_t)parent_inode, &parent, name, NULL, &slot)!=0){ // slot为目录项空槽
        return -1;
    }

    change_count = 0;
    uint32_t inode = alloc_bit(FS_INODE_MAP, FS_ROOT_INODE+1, FS_INODE_COUNT);
    if(inode==0 || stage_dentry(&parent, slot, inode, name)<0){ // 父目录中写入
        return -1;
    }

    fs_inode_t file = {0};
    file.type = FS_TYPE_FILE;
    file.mode = 0666;
    file.links = 1;
    file.mtime = get_ticks();
    parent.size += sizeof(fs_dentry_t);
    parent.mtime = get_ticks();

    if(stage_inode(inode, &file)<0 || stage_inode((uint32_t)parent_inode, &parent)<0){ // 写回inode
        return -1;
    }
    return commit_directory_changes();
}

long do_touch(uintptr_t user_path){
    address_space_t *space = current_running->space;
    char path[FS_PATH_SIZE];
    if(!fs_ready || space==NULL || copy_path(user_path, path)<0){
        return -1;
    }
    return create_file(path, space->cwd_inode);
}

// 寻找文件，返回inode
static int lookup_file(char *path, uint32_t cwd, fs_inode_t *file){
    if(path[strlen(path)-1] == '/'){
        return -1;
    }
    char *name;
    int parent_inode = resolve_parent(path, cwd, &name); // 分割父目录和子目录
    fs_inode_t parent;
    if(parent_inode<0 || read_dir_inode((uint32_t)parent_inode, &parent)<0){
        return -1;
    }
    int inode = find_name((uint32_t)parent_inode, &parent, name, NULL, NULL);
    if(inode<=0 || read_inode((uint32_t)inode, file)<0 || file->type!=FS_TYPE_FILE){
        return -1;
    }
    return inode;
}

static fs_block_t release_table[2] __attribute__((aligned(FS_BLOCK_SIZE)));

/**
 * @brief 释放索引项及数据块
 * 
 * @param block 数据块号
 * @param level 索引级数
 * @return int 正常返回0
 */
static int release_file_tree(uint32_t block, int level){
    if(block == 0){
        return 0;
    }
    if(!is_data_block(block)){
        return -1;
    }
    if(level > 0){
        fs_block_t *table = &release_table[level-1];
        if(read_block(block, table) < 0){
            return -1;
        }
        for(uint32_t i=0; i<FS_PTRS_PER_BLOCK; ++i){
            if(release_file_tree(table->pointers[i], level-1) < 0){ // 递归处理下级索引
                return -1;
            }
        }
    }
    return free_bit(FS_BLOCK_MAP, block); // 释放当前块
}

// 释放inode，同时释放数据块
static int release_file_inode(uint32_t inode, const fs_inode_t *node){
    for(uint32_t i=0; i<FS_DIRECT_COUNT; ++i){ // 释放直接索引块
        if(release_file_tree(node->direct[i], 0) < 0){
            return -1;
        }
    }
    if(release_file_tree(node->indirect, 1)<0 || release_file_tree(node->double_indirect, 2)<0 || free_bit(FS_INODE_MAP, inode)<0){ // 释放间接索引以及位图
        return -1;
    }
    fs_inode_t empty = {0};
    return stage_inode(inode, &empty); // 清空inode
}

// 重启后清理一次文件。断电时可能存在持有fd且无硬链接的文件
static int collect_unlinked_files(void){
    static fs_block_t table __attribute__((aligned(FS_BLOCK_SIZE)));

    for(uint32_t block=FS_INODE_TABLE; block<FS_DATA_START; ++block){
        if(read_block(block, &table) < 0){
            return -1;
        }
        for(uint32_t i=0; i<FS_INODES_PER_BLOCK; ++i){
            const fs_inode_t *node = &table.inodes[i];
            if(node->type!=FS_TYPE_FILE || node->links!=0){
                continue;
            }
            uint32_t inode = (block-FS_INODE_TABLE)*FS_INODES_PER_BLOCK+i; // 计算inode编号
            if(inode<=FS_ROOT_INODE || read_block(FS_INODE_MAP, &io)<0){
                return -1;
            }
            if(!bit_is_set(&io, inode)){ // 已回收则跳过
                continue;
            }
            change_count = 0;
            if(release_file_inode(inode, node)<0 || commit_changes()<0){
                return -1;
            }
        }
    }
    return 0;
}

long do_open(uintptr_t user_path, long access){
    address_space_t *space = current_running->space;
    char path[FS_PATH_SIZE];
    if(!fs_ready || space==NULL || access<FS_ACCESS_READ || access>(FS_ACCESS_READ|FS_ACCESS_WRITE) || copy_path(user_path, path)<0){
        return -1;
    }

    fs_inode_t file;
    int inode = lookup_file(path, space->cwd_inode, &file);
    if(inode < 0){
        return -1;
    }
    if(((access&FS_ACCESS_READ) && !(file.mode&0444)) ||
       ((access&FS_ACCESS_WRITE) && !(file.mode&0222))){ // 判断权限
        return -1;
    }

    for(int fd=0; fd<FS_FD_COUNT; ++fd){ // 返回描述符
        if(space->files[fd].inode == 0){
            space->files[fd] = (fs_fd_t){.inode = (uint32_t)inode, .access = access};
            ++open_refs[inode]; // inode被引用次数+1
            return fd;
        }
    }
    return -1;
}

// 根据fd获取地址空间的描述符
static fs_fd_t *get_file_fd(long fd){
    address_space_t *space = current_running->space;
    if(space==NULL || fd<0 || fd>=FS_FD_COUNT || space->files[fd].inode==0){
        return NULL;
    }
    return &space->files[fd];
}

// 关闭fd，同时处理引用数和执行回收
static int close_file_slot(fs_fd_t *file){
    uint32_t inode = file->inode;

    if(fs_ready && open_refs[inode]==1){ // 最后一个fd
        fs_inode_t node;
        if(read_inode(inode, &node) < 0){
            return -1;
        }
        if(node.links == 0){ // 不存在硬链接
            change_count = 0;
            if(release_file_inode(inode, &node)<0 || commit_changes()<0){
                return -1;
            }
        }
    }
    --open_refs[inode];
    *file = (fs_fd_t){0};
    return 0;
}

long do_close(long fd){
    fs_fd_t *file = get_file_fd(fd);
    if(file == NULL){
        return -1;
    }
    return close_file_slot(file);
}

void fs_close_all(fs_fd_t files[FS_FD_COUNT]){
    for(int fd=0; fd<FS_FD_COUNT; ++fd){
        uint32_t inode = files[fd].inode;
        if(inode == 0){
            continue;
        }
        if(close_file_slot(&files[fd]) < 0){
            // 若回收失败，就手动处理引用数和fd，交给启动时mkfs处理
            --open_refs[inode];
            files[fd] = (fs_fd_t){0};
            printk("fs: close on exit failed, inode=%u\n", inode);
        }
    }
}

static uint8_t file_buffer[FS_BLOCK_SIZE];

/**
 * @brief 在用户va和内核buffer之间拷贝数据
 * 
 * @param buffer 内核buffer
 * @param va 用户va
 * @param count 字节数
 * @param access 权限
 * @return int 正常返回为0，否则-1
 */
static int copy_file_user(uint8_t *buffer, uintptr_t va, uint32_t count, PTE access){
    uintptr_t pgdir = current_running->pgdir;
    const PTE required = _PAGE_PRESENT|_PAGE_USER|_PAGE_READ|access;

    while(count > 0){
        PTE *entry = walk_user_pte(pgdir, va, 0);
        if(entry==NULL || !(*entry&_PAGE_PRESENT)){
            int swapped = entry!=NULL && (*entry&_PAGE_SWAPPED);
            int new_dst = access==_PAGE_WRITE && (entry==NULL || *entry==0);
            if((!swapped && !new_dst) || swap_handle_fault(pgdir, va, access)!=0){ // 准备好va的页
                return -1;
            }
            entry = walk_user_pte(pgdir, va, 0);
        }
        if(entry==NULL || (*entry&required)!=required){
            return -1;
        }

        uintptr_t offset = va&(PAGE_SIZE-1);
        uint32_t chunk = PAGE_SIZE-offset;
        if(chunk > count){
            chunk = count;
        }
        uint8_t *user = (uint8_t *)(pa2kva(get_pa(*entry))+offset);
        if(access == _PAGE_WRITE){
            memcpy(user, buffer, chunk); // access为write，从buffer拷贝
        }else{
            memcpy(buffer, user, chunk); // access为read，从user拷贝
        }
        va += chunk;
        buffer += chunk;
        count -= chunk;
    }
    return 0;
}

// 为索引项分配并清零一个数据区块
static int prepare_file_block(uint32_t *block, int allocate){
    if(*block==0 && allocate){
        uint32_t number = alloc_bit(FS_BLOCK_MAP, FS_DATA_START, FS_BLOCK_COUNT);
        if(number == 0){
            return -1;
        }
        fs_block_t *data = edit_block(number);
        if(data == NULL){
            return -1;
        }
        memset(data, 0, sizeof(*data));
        *block = number;
    }
    return (*block==0||is_data_block(*block)) ? 0 : -1; // 此处保证allocate=0, 因此block=NULL返回0
}

/**
 * @brief 间接索引查询
 * 
 * @param table 间接索引块号
 * @param index 索引下标
 * @param allocate 是否分配
 * @param block 返回指向的数据块
 * @return int 正常返回为0
 */
static int lookup_index_block(uint32_t table, uint32_t index, int allocate, uint32_t *block){
    *block = 0;
    if(table == 0){ // 本层索引不存在，表示为文件空洞，上层作0填充
        return 0;
    }
    if(!is_data_block(table) || index>=FS_PTRS_PER_BLOCK){
        return -1;
    }

    // 优先查看暂存区内的间接索引块
    int changed = allocate ? find_change(table) : -1;
    const fs_block_t *data = &io;
    if(changed >= 0){
        data = &changes[changed];
    }else if(read_block(table, &io) < 0){
        return -1;
    }
    *block = data->pointers[index];
    if(*block==0 && allocate){
        fs_block_t *edited = edit_block(table);
        if(edited==NULL || prepare_file_block(&edited->pointers[index], 1)<0){
            return -1;
        }
        *block = edited->pointers[index];
    }

    return (*block==0||is_data_block(*block)) ? 0 : -1;
}

// 把文件逻辑块号映射为文件系统块号，由block返回块号
static int map_file_block(fs_inode_t *node, uint32_t logical, int allocate, uint32_t *block){
    if(logical < FS_DIRECT_COUNT){ // 小文件直接使用直接索引
        if(prepare_file_block(&node->direct[logical], allocate) < 0){
            return -1;
        }
        *block = node->direct[logical];
        return 0;
    }

    logical -= FS_DIRECT_COUNT;
    uint32_t *root = &node->indirect;
    int double_level = logical>=FS_PTRS_PER_BLOCK;
    if(double_level){
        logical -= FS_PTRS_PER_BLOCK;
        if(logical >= FS_PTRS_PER_BLOCK*FS_PTRS_PER_BLOCK){ // 文件过大，超出二级索引
            return -1;
        }
        root = &node->double_indirect;
    }
    if(prepare_file_block(root, allocate) < 0){
        return -1;
    }
    uint32_t table = *root;
    if(double_level){
        uint32_t branch;
        if(lookup_index_block(table, logical/FS_PTRS_PER_BLOCK, allocate, &branch) < 0){ // 先获取二级索引项
            return -1;
        }
        table = branch;
        logical %= FS_PTRS_PER_BLOCK;
    }

    return lookup_index_block(table, logical, allocate, block);
}

// 按块读取文件，调用者保证pos和count位于同一个块内
static int read_file_piece(fs_inode_t *node, uint64_t pos, uint32_t count){
    uint32_t block;
    if(map_file_block(node, (uint32_t)(pos/FS_BLOCK_SIZE), 0, &block) < 0){
        return -1;
    }
    if(block == 0){ // 空洞，做padding
        memset(file_buffer, 0, count);
        return 0;
    }
    if(read_block(block, &io) < 0){
        return -1;
    }
    memcpy(file_buffer, io.bytes+pos%FS_BLOCK_SIZE, count);
    return 0;
}

/**
 * @brief 将file_buffer中的前count个字节写入文件偏移pos的位置
 * 
 * @param inode 目标文件inode号
 * @param node 目标文件inode
 * @param pos 偏移
 * @param count 字节数
 * @return int 正常返回为0
 */
static int write_file_piece(uint32_t inode, fs_inode_t *node, uint64_t pos, uint32_t count){
    change_count = 0;
    fs_inode_t next = *node; // 先修改副本，修改提交之后再覆盖node
    uint32_t block;
    if(map_file_block(&next, (uint32_t)(pos/FS_BLOCK_SIZE), 1, &block) < 0){
        return -1;
    }
    fs_block_t *data = edit_block(block);
    if(data == NULL){
        return -1;
    }
    memcpy(data->bytes+pos%FS_BLOCK_SIZE, file_buffer, count);
    if(pos+count > next.size){ // size取较大值
        next.size = pos+count;
    }
    next.mtime = get_ticks();

    if(stage_inode(inode, &next)<0 || commit_changes()<0){
        return -1;
    }
    *node = next;
    return 0;
}

// 文件IO，返回成功字节数
static long file_io(long fd, uintptr_t buffer, long count, int writing){
    fs_fd_t *file = get_file_fd(fd);
    int access = writing ? FS_ACCESS_WRITE : FS_ACCESS_READ;
    if(!fs_ready || file==NULL || !(file->access&access) || count<0){
        return -1;
    }
    if(count == 0){
        return 0;
    }
    if(buffer==0 || buffer>=USER_VA_LIMIT || (uint64_t)count>USER_VA_LIMIT-buffer){
        return -1;
    }
    // 读入inode
    fs_inode_t node;
    if(read_inode(file->inode, &node)<0 || node.type!=FS_TYPE_FILE || node.size>FS_FILE_MAX){
        return -1;
    }

    uint64_t *pos = writing ? &file->write_pos : &file->read_pos;
    uint64_t limit = writing ? FS_FILE_MAX : node.size;
    if(*pos >= limit){
        return writing ? -1 : 0; // read pos > limit，读取到0字节
    }

    long done = 0;
    while(done<count && *pos<limit){
        // 按块处理
        uint32_t chunk = FS_BLOCK_SIZE-*pos%FS_BLOCK_SIZE;
        if((uint64_t)(count-done) < chunk){
            chunk = (uint32_t)(count-done);
        }
        if(limit-*pos < chunk){
            chunk = (uint32_t)(limit-*pos);
        }
        uint32_t page_left = PAGE_SIZE-((buffer+done)&(PAGE_SIZE-1)); // 在当前页中的剩余数
        if(!writing && chunk>page_left){
            chunk = page_left;
        }
        if(writing){
            if(copy_file_user(file_buffer, buffer+done, chunk, _PAGE_READ)<0 || // write调用，从用户buffer读数据到file_buffer
               write_file_piece(file->inode, &node, *pos, chunk)<0){
                break;
            }
        }else if(read_file_piece(&node, *pos, chunk)<0 ||
                 copy_file_user(file_buffer, buffer+done, chunk, _PAGE_WRITE)<0){ // read调用，将文件内容写入用户buffer
            break;
        }
        *pos += chunk;
        done += chunk;
        file->last_write = writing; // 更新读写类型
    }

    return done>0 ? done : -1;
}

long do_read(long fd, uintptr_t user_buffer, long count){
    return file_io(fd, user_buffer, count, 0);
}

long do_write(long fd, uintptr_t user_buffer, long count){
    return file_io(fd, user_buffer, count, 1);
}

long do_lseek(long fd, long offset, long whence){
    fs_fd_t *file = get_file_fd(fd);
    if(!fs_ready || file==NULL || offset<-(long)FS_FILE_MAX || offset>(long)FS_FILE_MAX){
        return -1;
    }

    long base = 0;
    if(whence == 1){ // SEEK_CUR
        base = (long)(file->last_write ? file->write_pos : file->read_pos); // 选择最后一次读写使用的指针
    }else if(whence == 2){ // SEEK_END
        fs_inode_t node;
        if(read_inode(file->inode, &node)<0 || node.size>FS_FILE_MAX){
            return -1;
        }
        base = (long)node.size;
    }else if(whence != 0){ // not SEEK_SET
        return -1;
    }

    long target = base+offset;
    if(target<0 || target>(long)FS_FILE_MAX){
        return -1;
    }
    file->read_pos = (uint64_t)target;
    file->write_pos = (uint64_t)target;
    return target;
}

long do_cat(uintptr_t user_path){
    address_space_t *space = current_running->space;
    char path[FS_PATH_SIZE];
    if(!fs_ready || space==NULL || copy_path(user_path, path)<0){
        return -1;
    }

    fs_inode_t file;
    if(lookup_file(path, space->cwd_inode, &file)<0 || !(file.mode&0444) || file.size>FS_FILE_MAX){
        return -1;
    }
    char text[129];
    uint32_t used = 0;
    for(uint64_t pos=0; pos<file.size; ){
        uint32_t count = FS_BLOCK_SIZE;
        if(file.size-pos < count){
            count = (uint32_t)(file.size-pos);
        }
        if(read_file_piece(&file, pos, count) < 0){ // 当前数据块读入file_buffer
            return -1;
        }
        for(uint32_t i=0; i<count; ++i){
            if(file_buffer[i] == 0){ // 跳过 \0
                continue;
            }
            text[used++] = (char)file_buffer[i];
            if(used == sizeof(text)-1){ // buffer用完则先输出并清空
                text[used] = '\0';
                printk("%s", text);
                used = 0;
            }
        }
        pos += count;
    }
    if(used > 0){ // 末端处理
        text[used] = '\0';
        printk("%s", text);
    }
    return 0;
}

long do_ln(uintptr_t old_path, uintptr_t new_path){
    address_space_t *space = current_running->space;
    char source[FS_PATH_SIZE];
    char target[FS_PATH_SIZE];

    if(!fs_ready || space==NULL || copy_path(old_path, source)<0 ||
       copy_path(new_path, target)<0 || target[strlen(target)-1]=='/'){
        return -1;
    }

    fs_inode_t file;
    int inode = lookup_file(source, space->cwd_inode, &file);
    if(inode<0 || file.links==UINT32_MAX){
        return -1;
    }

    char *name;
    int parent_inode = resolve_parent(target, space->cwd_inode, &name);
    fs_inode_t parent;
    fs_dir_slot_t slot = {0};
    if(parent_inode<0 || read_dir_inode((uint32_t)parent_inode, &parent)<0 ||
       find_name((uint32_t)parent_inode, &parent, name, NULL, &slot)!=0){ // 名称不可重复，slot保存空槽
        return -1;
    }

    change_count = 0;
    if(stage_dentry(&parent, slot, (uint32_t)inode, name) < 0){
        return -1;
    }

    ++file.links; // 处理inode信息
    parent.size += sizeof(fs_dentry_t);
    parent.mtime = get_ticks();

    if(stage_inode((uint32_t)inode, &file)<0 ||
       stage_inode((uint32_t)parent_inode, &parent)<0){
        return -1;
    }

    return commit_directory_changes();
}

long do_rm(uintptr_t user_path){
    address_space_t *space = current_running->space;
    char path[FS_PATH_SIZE];
    if(!fs_ready || space==NULL || copy_path(user_path, path)<0 ||
       path[strlen(path)-1]=='/'){ // 目录不适用
        return -1;
    }

    char *name;
    int parent_inode = resolve_parent(path, space->cwd_inode, &name);
    fs_inode_t parent;
    if(parent_inode<0 || read_dir_inode((uint32_t)parent_inode, &parent)<0 ||
       parent.size<3*sizeof(fs_dentry_t)){ // 父目录应至少有两项
        return -1;
    }

    fs_dir_slot_t slot;
    int inode = find_name((uint32_t)parent_inode, &parent, name, &slot, NULL);
    fs_inode_t file;
    if(inode<=0 || read_inode((uint32_t)inode, &file)<0 ||
       file.type!=FS_TYPE_FILE || file.links==0){
        return -1;
    }

    change_count = 0;
    if(remove_dentry(&parent, slot) < 0){
        return -1;
    }

    parent.size -= sizeof(fs_dentry_t);
    parent.mtime = get_ticks();
    --file.links;

    if(file.links==0 && open_refs[inode]==0){ // 无引用则回收
        if(release_file_inode((uint32_t)inode, &file) < 0){
            return -1;
        }
    }else if(stage_inode((uint32_t)inode, &file) < 0){
        return -1;
    }

    if(stage_inode((uint32_t)parent_inode, &parent) < 0){
        return -1;
    }

    return commit_directory_changes();
}

static void print_file_info(const char *name, uint32_t inode, const fs_inode_t *node){
    printk("inode:%u links:%u size:%lu name: %s\n", inode, node->links, (unsigned long)node->size, name);
}

long do_ls(uintptr_t user_path, long detail){
    address_space_t *space = current_running->space;
    char path[FS_PATH_SIZE];
    if(!fs_ready || space==NULL){
        return -1;
    }

    int inode = (int)space->cwd_inode;
    if(user_path){
        if(copy_path(user_path, path) < 0){
            return -1;
        }

        inode = resolve_dir(path, space->cwd_inode);
        if(inode < 0){ // 不接受ls 文件
            if(!detail){
                return -1;
            }

            const char *name = path;
            for(const char *p=path; *p; ++p){
                if(*p == '/'){
                    name = p+1;
                }
            } // name指向文件名字，因为lookup_file会切割path，丢失末级文件名

            fs_inode_t file;
            inode = lookup_file(path, space->cwd_inode, &file);
            if(inode < 0){
                return -1;
            }
            print_file_info(name, (uint32_t)inode, &file);
            return 0;
        }
    }
    // 使用cwd作为路径
    fs_inode_t dir;
    if(read_dir_inode((uint32_t)inode, &dir) < 0){
        return -1;
    }

    static fs_block_t listing __attribute__((aligned(FS_BLOCK_SIZE)));
    for(uint32_t i=0; i<FS_DIRECT_COUNT; ++i){
        uint32_t block = dir.direct[i];
        if(block == 0){
            continue;
        }
        if(!is_data_block(block) || read_block(block, &listing)<0){
            return -1;
        }

        // 普通ls跳过目录内部的 "." 和 ".."。
        uint32_t first = i==0 ? 2 : 0;
        for(uint32_t j=first; j<FS_DENTRIES_PER_BLOCK; ++j){
            const fs_dentry_t *entry = &listing.entries[j];
            if(entry->inode == 0){
                continue;
            }
            if(entry->inode>=FS_INODE_COUNT || entry->name[FS_NAME_SIZE-1]!='\0'){
                return -1;
            }

            if(detail){
                fs_inode_t node;
                if(read_inode(entry->inode, &node) < 0){
                    return -1;
                }
                print_file_info(entry->name, entry->inode, &node);
            }else{
                printk("%s\n", entry->name);
            }
        }
    }

    return 0;
}

#define FS_VM_SIZE 128U

static const char default_vm[] = "page_cache_policy = write back\nwrite_back_freq = 30\n";  
// 处理/proc/sys/vm文件
static int ensure_vm(void){
    char proc[] = "/proc";
    char sys[] = "/proc/sys";
    if(resolve_dir(proc, FS_ROOT_INODE)<0 && make_dir(proc, FS_ROOT_INODE)<0){
        return -1;
    }
    if(resolve_dir(sys, FS_ROOT_INODE)<0 && make_dir(sys, FS_ROOT_INODE)<0){
        return -1;
    }
    char path[] = "/proc/sys/vm";
    fs_inode_t node;
    int inode = lookup_file(path, FS_ROOT_INODE, &node);
    if(inode < 0){ // 新建vm文件
        char new_path[] = "/proc/sys/vm";
        if(create_file(new_path, FS_ROOT_INODE) < 0){
            return -1;
        }
        // lookup_file() 会在缓冲区中切开路径，重查前恢复完整路径
        strcpy(path, "/proc/sys/vm");
        inode = lookup_file(path, FS_ROOT_INODE, &node);
        if(inode < 0){
            return -1;
        }
    }
    if(node.size == 0){
        memcpy(file_buffer, default_vm, sizeof(default_vm)-1);
        return write_file_piece((uint32_t)inode, &node, 0, sizeof(default_vm)-1);
    }
    return 0;
}

// 读取vm文件，获取其中的配置字段
static int read_vm(int *policy, uint32_t *seconds){
    char path[] = "/proc/sys/vm";
    fs_inode_t node;

    if(lookup_file(path, FS_ROOT_INODE, &node)<0 || node.size==0){
        return -1;
    }

    // 只读取配置前缀，第二行结束后的旧内容不参与解析
    uint32_t length = node.size>FS_VM_SIZE ? FS_VM_SIZE : (uint32_t)node.size;
    if(read_file_piece(&node, 0, length) < 0){
        return -1;
    }
    file_buffer[length] = '\0';
    const char *p = (const char *)file_buffer;
    const char policy_key[] = "page_cache_policy = ";
    const char freq_key[] = "write_back_freq = ";

    if(strncmp(p, policy_key, sizeof(policy_key)-1) != 0){
        return -1;
    }
    p += sizeof(policy_key)-1;

    int parsed_policy;
    if(strncmp(p, "write back", 10) == 0){
        parsed_policy = FS_WRITE_BACK;
        p += 10;
    }else if(strncmp(p, "write through", 13) == 0){
        parsed_policy = FS_WRITE_THROUGH;
        p += 13;
    }else{
        return -1;
    }

    while(*p == ' '){
        ++p;
    }
    if(*p!='\n' || strncmp(p+1, freq_key, sizeof(freq_key)-1)!=0){
        return -1;
    }
    p += sizeof(freq_key);

    uint64_t value = 0;
    while(*p>='0' && *p<='9'){
        value = value*10U+(uint32_t)(*p++-'0');
        if(value > UINT32_MAX){
            return -1;
        }
    }
    while(*p==' ' || *p=='\t' || *p=='\r'){
        ++p;
    }
    // 没有换行时必须确实到达文件末尾，不能把读取上限当成行尾
    int at_eof = length==node.size && p==(const char *)file_buffer+length;
    if(value==0 || (*p!='\n' && !at_eof)){
        return -1;
    }

    *policy = parsed_policy;
    *seconds = (uint32_t)value;
    return 0;
}

// 根据vm文件设置cache
static int finish_mount(void){
    int policy = FS_WRITE_BACK;
    uint32_t seconds = 30;
    if(ensure_vm() < 0){ // vm读取失败就用默认配置，避免挂载失败
        change_count = 0;
        if(!fs_allowed){
            return -1;
        }
        printk("fs: cannot prepare /proc/sys/vm, using defaults\n");
    }else if(read_vm(&policy, &seconds) < 0){
        printk("fs: invalid /proc/sys/vm, using defaults\n");
    }
    page_cache_policy = policy;
    write_back_freq = seconds;
    cache_online = 1;
    fs_ready = 1;
    schedule_flush();
    return 0;
}

// 应用/proc/sys/vm
long do_vm_apply(void){
    int policy;
    uint32_t seconds;
    if(!fs_ready || read_vm(&policy, &seconds)<0){
        return -1;
    }
    // 从写回到写穿透，需要写回所有脏块再切换
    if(page_cache_policy==FS_WRITE_BACK && policy==FS_WRITE_THROUGH &&
       flush_cache(FS_CACHE_SLOTS)!=0){
        return -1;
    }

    page_cache_policy = policy;
    write_back_freq = seconds;
    schedule_flush();
    return 0;
}