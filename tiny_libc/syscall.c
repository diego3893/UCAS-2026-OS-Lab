#include <syscall.h>
#include <stdint.h>
#include <kernel.h>
#include <unistd.h>

static const long IGNORE = 0L;

static long invoke_syscall(long sysno, long arg0, long arg1, long arg2,
                           long arg3, long arg4)
{
    /* TODO: [p2-task3] implement invoke_syscall via inline assembly */
    register long a0 asm("a0") = arg0;
    register long a1 asm("a1") = arg1;
    register long a2 asm("a2") = arg2;
    register long a3 asm("a3") = arg3;
    register long a4 asm("a4") = arg4;
    register long a7 asm("a7") = sysno;

    asm volatile(
        "ecall"
        : "+r"(a0)
        : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a7)
        : "memory"
    );

    return a0;
}

void sys_yield(void)
{
    /* TODO: [p2-task1] call call_jmptab to implement sys_yield */
    invoke_syscall(SYSCALL_YIELD, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
    /* TODO: [p2-task3] call invoke_syscall to implement sys_yield */
}

void sys_move_cursor(int x, int y)
{
    /* TODO: [p2-task1] call call_jmptab to implement sys_move_cursor */
    invoke_syscall(SYSCALL_CURSOR, (long)x, (long)y, IGNORE, IGNORE, IGNORE);
    /* TODO: [p2-task3] call invoke_syscall to implement sys_move_cursor */
}

void sys_screen_write(char *buff)
{
    /* TODO: [p2-task1] call call_jmptab to implement sys_write */
    invoke_syscall(SYSCALL_SCREEN_WRITE, (long)buff, IGNORE, IGNORE, IGNORE, IGNORE);
    /* TODO: [p2-task3] call invoke_syscall to implement sys_write */
}

void sys_reflush(void)
{
    /* TODO: [p2-task1] call call_jmptab to implement sys_reflush */
    invoke_syscall(SYSCALL_REFLUSH, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
    /* TODO: [p2-task3] call invoke_syscall to implement sys_reflush */
}

int sys_mutex_init(int key)
{
    /* TODO: [p2-task2] call call_jmptab to implement sys_mutex_init */
    return invoke_syscall(SYSCALL_LOCK_INIT, (long)key, IGNORE, IGNORE, IGNORE, IGNORE);
    /* TODO: [p2-task3] call invoke_syscall to implement sys_mutex_init */
}

void sys_mutex_acquire(int mutex_idx)
{
    /* TODO: [p2-task2] call call_jmptab to implement sys_mutex_acquire */
    invoke_syscall(SYSCALL_LOCK_ACQ, (long)mutex_idx, IGNORE, IGNORE, IGNORE, IGNORE);
    /* TODO: [p2-task3] call invoke_syscall to implement sys_mutex_acquire */
}

void sys_mutex_release(int mutex_idx)
{
    /* TODO: [p2-task2] call call_jmptab to implement sys_mutex_release */
    invoke_syscall(SYSCALL_LOCK_RELEASE, (long)mutex_idx, IGNORE, IGNORE, IGNORE, IGNORE);
    /* TODO: [p2-task3] call invoke_syscall to implement sys_mutex_release */
}

long sys_get_timebase(void)
{
    /* TODO: [p2-task3] call invoke_syscall to implement sys_get_timebase */
    return invoke_syscall(SYSCALL_GET_TIMEBASE, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}

long sys_get_tick(void)
{
    /* TODO: [p2-task3] call invoke_syscall to implement sys_get_tick */
    return invoke_syscall(SYSCALL_GET_TICK, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_sleep(uint32_t time)
{
    /* TODO: [p2-task3] call invoke_syscall to implement sys_sleep */
    invoke_syscall(SYSCALL_SLEEP, (long)time, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_set_sche_workload(int workload)
{
    invoke_syscall(SYSCALL_SET_SCHE_WORKLOAD, (long)workload, IGNORE, IGNORE, IGNORE, IGNORE);
}

/************************************************************/
#ifdef S_CORE
pid_t  sys_exec(int id, int argc, uint64_t arg0, uint64_t arg1, uint64_t arg2)
{
    /* TODO: [p3-task1] call invoke_syscall to implement sys_exec for S_CORE */
}    
#else
pid_t sys_exec(char *name, int argc, char **argv){
    /* TODO: [p3-task1] call invoke_syscall to implement sys_exec */
    return invoke_syscall(SYSCALL_EXEC, (long)name, (long)argc, (long)argv, IGNORE, IGNORE);
}
#endif

void sys_exit(void){
    /* TODO: [p3-task1] call invoke_syscall to implement sys_exit */
    invoke_syscall(SYSCALL_EXIT, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_kill(pid_t pid){
    /* TODO: [p3-task1] call invoke_syscall to implement sys_kill */
    return invoke_syscall(SYSCALL_KILL, (long)pid, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_waitpid(pid_t pid){
    /* TODO: [p3-task1] call invoke_syscall to implement sys_waitpid */
    return invoke_syscall(SYSCALL_WAITPID, (long)pid, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_ps(void){
    /* TODO: [p3-task1] call invoke_syscall to implement sys_ps */
    invoke_syscall(SYSCALL_PS, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
    sys_reflush();
}

pid_t sys_getpid(void){
    /* TODO: [p3-task1] call invoke_syscall to implement sys_getpid */
    return invoke_syscall(SYSCALL_GETPID, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_getchar(void){
    /* TODO: [p3-task1] call invoke_syscall to implement sys_getchar */
    return invoke_syscall(SYSCALL_READCH, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_clear(void){
    invoke_syscall(SYSCALL_CLEAR, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_barrier_init(int key, int goal){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_barrier_init */
    return invoke_syscall(SYSCALL_BARR_INIT, (long)key, (long)goal, IGNORE, IGNORE, IGNORE);
}

void sys_barrier_wait(int bar_idx){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_barrie_wait */
    invoke_syscall(SYSCALL_BARR_WAIT, (long)bar_idx, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_barrier_destroy(int bar_idx){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_barrie_destory */
    invoke_syscall(SYSCALL_BARR_DESTROY, (long)bar_idx, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_condition_init(int key){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_condition_init */
    return invoke_syscall(SYSCALL_COND_INIT, (long)key, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_condition_wait(int cond_idx, int mutex_idx){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_condition_wait */
    invoke_syscall(SYSCALL_COND_WAIT, (long)cond_idx, (long)mutex_idx, IGNORE, IGNORE, IGNORE);
}

void sys_condition_signal(int cond_idx){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_condition_signal */
    invoke_syscall(SYSCALL_COND_SIGNAL, (long)cond_idx, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_condition_broadcast(int cond_idx){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_condition_broadcast */
    invoke_syscall(SYSCALL_COND_BROADCAST, (long)cond_idx, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_condition_destroy(int cond_idx){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_condition_destroy */
    invoke_syscall(SYSCALL_COND_DESTROY, (long)cond_idx, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_semaphore_init(int key, int init)
{
    /* TODO: [p3-task2] call invoke_syscall to implement sys_semaphore_init */
}

void sys_semaphore_up(int sema_idx)
{
    /* TODO: [p3-task2] call invoke_syscall to implement sys_semaphore_up */
}

void sys_semaphore_down(int sema_idx)
{
    /* TODO: [p3-task2] call invoke_syscall to implement sys_semaphore_down */
}

void sys_semaphore_destroy(int sema_idx)
{
    /* TODO: [p3-task2] call invoke_syscall to implement sys_semaphore_destroy */
}

int sys_mbox_open(char *name){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_mbox_open */
    return invoke_syscall(SYSCALL_MBOX_OPEN, (long)name, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_mbox_close(int mbox_id){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_mbox_close */
    invoke_syscall(SYSCALL_MBOX_CLOSE, (long)mbox_id, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_mbox_send(int mbox_idx, void *msg, int msg_length){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_mbox_send */
    return invoke_syscall(SYSCALL_MBOX_SEND, (long)mbox_idx, (long)msg, (long)msg_length, IGNORE, IGNORE);
}

int sys_mbox_recv(int mbox_idx, void *msg, int msg_length){
    /* TODO: [p3-task2] call invoke_syscall to implement sys_mbox_recv */
    return invoke_syscall(SYSCALL_MBOX_RECV, (long)mbox_idx, (long)msg, (long)msg_length, IGNORE, IGNORE);
}

pid_t sys_taskset(int mask, pid_t pid, char *name){
    return invoke_syscall(SYSCALL_TASKSET, (long)mask, (long)pid, (long)name, IGNORE, IGNORE);
}

void* sys_shmpageget(int key){
    /* TODO: [p4-task4] call invoke_syscall to implement sys_shmpageget */
    return (void*)invoke_syscall(SYSCALL_SHM_GET, (long)key, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_shmpagedt(void *addr){
    /* TODO: [p4-task4] call invoke_syscall to implement sys_shmpagedt */
    invoke_syscall(SYSCALL_SHM_DT, (long)addr, IGNORE, IGNORE, IGNORE, IGNORE);
}
/************************************************************/

pid_t sys_thread_create(uintptr_t trampoline, uintptr_t start_routine, uintptr_t arg){
    return (pid_t)invoke_syscall(SYSCALL_THREAD_CREATE, 
        (long)trampoline, (long)start_routine, (long)arg, IGNORE, IGNORE);
}

int sys_thread_join(pthread_t thread){
    return (int)invoke_syscall(SYSCALL_THREAD_JOIN, (long)thread, IGNORE, IGNORE, IGNORE, IGNORE);
}

void sys_thread_exit(void){
    invoke_syscall(SYSCALL_THREAD_EXIT, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_net_send(void *txpacket, int length){
    /* TODO: [p5-task1] call invoke_syscall to implement sys_net_send */
    return (int)invoke_syscall(SYSCALL_NET_SEND, (long)txpacket, (long)length, IGNORE, IGNORE, IGNORE);
}

int sys_net_recv_port(void *rxbuffer, int pkt_num, int *pkt_lens, int port){
    return (int)invoke_syscall(SYSCALL_NET_RECV, (long)rxbuffer, (long)pkt_num, (long)pkt_lens, (long)port, IGNORE);
}

int sys_net_recv(void *rxbuffer, int pkt_num, int *pkt_lens)
{
    /* TODO: [p5-task2] call invoke_syscall to implement sys_net_recv */
    return sys_net_recv_port(rxbuffer, pkt_num, pkt_lens, 0);
}

int sys_mkfs(void){
    return invoke_syscall(SYSCALL_MKFS, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_statfs(void){
    return invoke_syscall(SYSCALL_STATFS, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_cd(const char *path){
    return invoke_syscall(SYSCALL_CD, (long)path, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_mkdir(const char *path){
    return invoke_syscall(SYSCALL_MKDIR, (long)path, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_rmdir(const char *path){
    return invoke_syscall(SYSCALL_RMDIR, (long)path, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_ls(const char *path){
    return invoke_syscall(SYSCALL_LS, (long)path, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_touch(const char *path){
    return invoke_syscall(SYSCALL_TOUCH, (long)path, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_cat(const char *path){
    return invoke_syscall(SYSCALL_CAT, (long)path, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_open(const char *path, int access){
    return invoke_syscall(SYSCALL_OPEN, (long)path, access, IGNORE, IGNORE, IGNORE);
}

int sys_read(int fd, void *buffer, int count){
    return invoke_syscall(SYSCALL_READ, fd, (long)buffer, count, IGNORE, IGNORE);
}

int sys_write(int fd, const void *buffer, int count){
    return invoke_syscall(SYSCALL_WRITE, fd, (long)buffer, count, IGNORE, IGNORE);
}

int sys_close(int fd){
    return invoke_syscall(SYSCALL_CLOSE, fd, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_ln(const char *old_path, const char *new_path){
    return invoke_syscall(SYSCALL_LN, (long)old_path, (long)new_path, IGNORE, IGNORE, IGNORE);
}

int sys_rm(const char *path){
    return invoke_syscall(SYSCALL_RM, (long)path, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_lseek(int fd, int offset, int whence){
    return invoke_syscall(SYSCALL_LSEEK, fd, offset, whence, IGNORE, IGNORE);
}

int sys_ls_long(const char *path){
    return invoke_syscall(SYSCALL_LS, (long)path, 1, IGNORE, IGNORE, IGNORE);
}

int sys_vm_apply(void){
    return invoke_syscall(SYSCALL_VM_APPLY, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}

int sys_sync(void){
    return invoke_syscall(SYSCALL_SYNC, IGNORE, IGNORE, IGNORE, IGNORE, IGNORE);
}
/************************************************************/
