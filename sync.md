# P6 C-Core自选功能与测试手册：sync

按P6指导书第5节（正文第15页）提交。本文记录AI辅助开发所用的模型、提示词、实现代码位置和复测方法。以下输出为根据源码给出的预期结果，尚未编译或上板验证。

## 1 AI辅助开发记录

使用模型为GPT-6.3 Astra，开发工具为Codex。AI辅助设计了复用现有块缓存的同步方法，接入系统调用与Shell，并编写了重启前后对照测试。开发时使用的提示词原文如下。

> 完成sync功能的实现。参考linux sync的效果：‌Linux sync 命令用于强制把内存缓冲区中的未写入数据立即同步到磁盘*，确保文件内容和元数据真正落盘，避免断电、重启或拔盘时数据丢失。其中内核函数名do_sync，用户封装函数sys_sync，系统调用号SYSCALL_SYNC，shell应当支持sync指令，该指令无参数。实现该功能后，编写一个用于测试sync功能的测试程序

## 2 功能与代码

默认的write back策略每30秒启动一次写回。应用程序写入成功时，最新内容可能仍在内存中。需要立即重启时，可以在UCAS_OS的Shell输入 `sync` ，等待命令成功返回。这次同步覆盖整个文件系统，包括未关闭文件的数据、inode、目录项、位图和索引块。同步后仍沿用原来的缓存策略和写回周期。

| 调用环节 | 随仓库提交的代码 | 作用 |
| --- | --- | --- |
| Shell | [test/shell.c](test/shell.c) | 检查参数个数，调用 `sys_sync()` |
| 用户接口 | [unistd.h](tiny_libc/include/unistd.h) 、 [syscall.c](tiny_libc/syscall.c) | 声明并实现 `int sys_sync(void)` |
| 系统调用号 | [用户态编号](tiny_libc/include/syscall.h) 、 [内核态编号](arch/riscv/include/asm/unistd.h) | 两端均定义 `SYSCALL_SYNC` 为81 |
| 内核入口 | [init/main.c](init/main.c) 、 [fs.h](include/os/fs.h) | 注册并声明 `long do_sync(void)` |
| 同步实现 | [kernel/fs/fs.c](kernel/fs/fs.c) | 通过 `flush_cache()` 将脏块写回SD卡 |
| 测试 | [synctest.c](test/test_project6/synctest.c) 、 [vm_policy.h](test/test_project6/vm_policy.h) | 准备数据、切换策略、重启后校验和清理 |

内核实现如下。

```c
long do_sync(void){
    if(!fs_ready){
        return -1;
    }
    return flush_cache(FS_CACHE_SLOTS)==0 ? 0 : -1;
}
```

定时器每次最多写4个脏块。主动同步把预算设为全部4096个缓存槽，从当前扫描位置循环检查，直到没有脏块或遇到错误。每块在BIOS写入成功后才清除脏标记，缓存内容仍可用于后续读取。

- 成功返回0，Shell不打印成功信息。没有脏块时重复执行也应成功。
- 文件系统未就绪或写回未完成时返回-1，Shell打印 `sync failed.` 。失败块仍保留脏标记，可在排除故障后重试。
- 同步完成以SD卡写入接口报告成功为准。写回途中断电可能只保存部分修改，同步返回后产生的新写入仍受当前策略控制。

## 3 测试准备

1. 按 [README第2节](README.md#2-编译与启动) 在Linux仓库根目录执行 `make` 并启动开发板或QEMU。Makefile会自动把 `synctest.c` 编入镜像。以下命令均在UCAS_OS的Shell执行。
2. 使用可重启的实验介质。每轮测试从准备到验证必须使用同一张SD卡或同一个镜像。QEMU退出后直接用 `make run-smp` 启动原镜像，期间不要重新生成镜像。
3. 依次执行以下命令，确认挂载成功、配置可读，记下原策略与周期。确认根目录下没有 `p6synctest` 。测试会临时修改全局策略，期间不要同时运行其他文件系统测试。

```text
cd /
statfs
cat /proc/sys/vm
ls /
```

两轮测试共用 `/p6synctest` ，先完成第一轮验证和清理，再开始第二轮。程序将原配置备份到 `policy` ，通过切换到写穿保存备份，然后切回write back并将周期设为3600秒，避免定时写回干扰。每轮都要在周期到达前重启。

## 4 第一轮：验证Shell命令

先执行参数检查，再准备测试文件。

```text
sync 123
exec synctest shell
```

第一条命令应输出 `Usage: sync` 。第二条命令写入20517字节，覆盖6个数据块，给 `original` 创建硬链接 `kept` 后删除原名。看到以下提示时，程序已关闭文件，正在等待手动同步。

```text
Run sync in the shell, then reboot and exec synctest verify
```

在Shell输入以下命令，等待提示符重新出现并确认没有报错。

```text
sync
```

**立即重启，再执行第6节的验证。** 如果跳过重启，读取可能命中缓存，无法证明数据已写入SD卡。

## 5 第二轮：验证打开文件的同步边界

第一轮出现 `synctest PASS` 后执行以下命令。

```text
exec synctest prepare
```

这一轮保持文件描述符打开，直接调用 `sys_sync()` 。同步时首字节为 `0x07` 。随后程序把首字节改为 `0xff` 并读回确认，但不再主动写回。看到以下提示后立即重启。

```text
Synced. Reboot NOW without another sync, then exec synctest verify
```

**这轮不要再输入 `sync` 或切换缓存策略。** 重启后应读到同步时的 `0x07` 。如果读到 `0xff` ，应检查是否漏掉重启、发生了额外刷盘或写回周期已到。

## 6 每轮重启后的验证与清理

重启后在UCAS_OS执行以下命令。

```text
ls -l /p6synctest
exec synctest verify
```

目录中应有 `policy` 和 `kept` ，没有 `original` 。检查 `kept` 的链接数为1、大小为20517字节。程序检查原名无法打开、保留的名字可以打开，用 `SEEK_END` 核对长度，再逐字节比较内容。链接数需从上面的列表人工核对。

预期输出如下。

```text
Verified 20517 bytes, file size and directory entries.
synctest PASS. Policy restored, test files removed.
```

第一行表示数据、长度和名字检查通过。程序随后恢复原策略，删除测试文件和目录，连续两次调用 `sys_sync()` ，两次均成功才打印第二行。最后执行 `cat /proc/sys/vm` 和 `ls /` ，确认策略和周期与测试前相同，测试目录已移除。

若出现 `synctest FAIL line` 或 `Mismatch at` ，保留输出和目录，按 [测试源码](test/test_project6/synctest.c) 中的行号或字节偏移定位。中途失败可能留下临时配置。可用 `cat /p6synctest/policy` 查看原值，按原值执行 `exec vmset back 秒数` 或 `exec vmset through 秒数` 。检查目录归属后只删除本轮残留的测试文件，再删除空目录并同步。不要用格式化处理测试失败。
