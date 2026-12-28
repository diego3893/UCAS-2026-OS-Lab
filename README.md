# Project 6 文件系统（C-Core）

本项目在UCAS_OS上实现了基于SD卡的文件系统，支持多级目录、普通文件读写、硬链接、大文件和文件系统缓存。按P6指导书第4、5节准备C-Core验收，互测程序覆盖表P6-6的七项。本文给出复测步骤和预期结果，尚未完成当前版本的上板验证。

**自选功能验收请看 [sync功能与测试手册](sync.md)** ，其中包含模型版本、提示词、实现源码和两轮重启测试。

## 1 文件系统实现

文件系统从启动介质的 512 MiB 偏移处开始，占 512 MiB，块大小为 4 KiB。区域内依次存放超级块、inode 位图、块位图、inode 表和数据区。目录项保存名字和 inode 编号，查找路径时逐级用名字找到下一个 inode，支持绝对路径、相对路径、 `.` 和 `..` 。

- 普通文件的 inode 有 12 个直接块号，以及一级、二级间接索引各一个。文件逻辑大小上限为 512 MiB，实际可写入的数据量取决于剩余空间。跳过的区域可以保留为空洞，读出来的字节值为零。
- 每个进程有 16 个 fd 槽位，同一进程的线程共享。 `lseek` 支持 `SEEK_SET` 、 `SEEK_CUR` 和 `SEEK_END` ，成功后同时设置读、写偏移。 `SEEK_CUR` 以最近一次读写所用的偏移为基准。
- `ln` 给普通文件新增一个目录项，原名和新名共享同一个 inode。 `rm` 删除一个名字。当链接数和打开的 fd 数都归零时，回收 inode、数据块和间接索引块。最后一个线程退出时关闭进程剩余的 fd，挂载时清理上次留下的无链接文件。
- 文件数据和元数据共用块缓存，目录项查找使用哈希表。首次格式化时创建 `/proc/sys/vm` ，默认采用write back，写回周期为30秒。切换到write through时会先写回已有脏块，此后每次修改也会写盘。主动执行 `sync` 可以立即写回全部脏块，保留原策略。

主要源码见 [kernel/fs/fs.c](kernel/fs/fs.c) 、 [test/shell.c](test/shell.c) 和 [tiny_libc/include/unistd.h](tiny_libc/include/unistd.h) 。

## 2 编译与启动

在Linux实验环境的仓库根目录执行 `make` 。当前 `PROJECT_IDX = 6` ，默认交叉编译器为 `riscv64-unknown-linux-gnu-gcc` 。 [Makefile](Makefile) 自动收集P6用户程序，输出镜像 `build/image` 包含 `rwfile` 、 `fsmutual` 、 `vmset` 、 `vmtest` 和 `synctest` 。

### 2.1 开发板

用 `lsblk -b -o NAME,PATH,SIZE,TYPE,MOUNTPOINT` 确认课程 SD 卡的整盘设备名。以下以整盘 `/dev/sdb` 为例， `make floppy` 会把镜像写入它的第三分区 `/dev/sdb3` 。SD 卡使用本身的空间存放文件系统，直接写入 `make` 生成的启动镜像即可。

```sh
make floppy DISK=/dev/sdb
sync
make minicom
```

这里的 `sync` 在Linux主机执行，用于完成写卡。自选功能的 `sync` 在开发板启动后的UCAS_OS中执行。

插卡启动后，在 UCAS_OS Shell 运行 `statfs` ，确认能读出文件系统布局、inode 和数据块用量。启动时会自动初始化或挂载。读到有效超级块时会挂载现有文件系统。若尚未挂载、能读到超级块位置，但 magic 与本项目不符，就会初始化该区域。上板前应确认这个区域属于实验卡的专用空间。

### 2.2 QEMU

使用课程环境的 QEMU 和 U-Boot。每次重新生成镜像后，把它扩到 1 GiB，为 512 MiB 偏移之后的文件系统留足空间，再启动双核 QEMU。

```sh
truncate -s 1G build/image
make run-smp
```

重启验证持久化时，退出 QEMU 后直接用同一个 `build/image` 再执行 `make run-smp` 。重新执行 `make` 会重建镜像。

## 3 Shell 命令

| 命令 | 行为 |
| --- | --- |
| `mkfs` 、 `statfs` | 初始化或挂载文件系统，查看空间用量。 |
| `cd path` 、 `mkdir path` 、 `rmdir path` | 切换、创建和删除目录。删除非空目录时返回失败。 |
| `ls [path]` | 列出目录中的名字，省略路径时使用当前目录。 |
| `ls -l [path]` | 每行依次显示 inode 编号、硬链接数、大小（字节）、名字。指定普通文件时只显示该文件。 |
| `touch path` 、 `cat path` | 创建空文件、显示文件内容。 |
| `ln old_path new_path` 、 `rm path` | 给普通文件建立硬链接、删除一个文件名。 |
| `sync` | 无参数，立即写回文件数据和元数据，成功时静默返回。 |
| `cat /proc/sys/vm` | 查看缓存策略和写回周期。 |
| `exec vmset back 30` | 设置write back，写回周期为30秒。 |
| `exec vmset through 30` | 切换到write through并写回已有脏块。 |

普通和详细目录列表均跳过 `.` 和 `..` 。 `lseek` 由用户程序通过 `sys_lseek()` 调用，测试入口见下文。

## 4 测试

下面的命令在 UCAS_OS Shell 中执行。输出描述是判定标准。

### 4.1 基础读写、硬链接和持久化

在根目录下新建一个空的测试目录。课程提供的 [rwfile.c](test/test_project6/rwfile.c) 会打开当前目录的 `1.txt` ，所以先用 `touch` 创建它。

```text
cd /
mkdir p6check
cd p6check
mkdir sub
cd sub
touch 1.txt
exec rwfile
ln 1.txt alias.txt
ls -l .
ls -l alias.txt
rm 1.txt
ls -l .
cat alias.txt
sync
```

1. `exec rwfile` 打印 10 行 `hello world!` 。第一次 `ls -l .` 显示两个名字，inode 编号相同，链接数都为 2，大小都为 130 字节。
2. `ls -l alias.txt` 只显示别名这一行。删除原名后，目录只剩 `alias.txt` ，inode 编号和大小保持，链接数降到 1， `cat` 仍能读出原内容。
3. 用同一块 SD 卡或同一个 QEMU 镜像重启，执行 `ls -l /p6check/sub` 和 `cat /p6check/sub/alias.txt` ，检查别名、inode 编号、链接数和数据是否保留。

测试后切回 `/` ，依次用 `rm /p6check/sub/alias.txt` 、 `rmdir /p6check/sub` 、 `rmdir /p6check` 清理，最后执行 `sync` 。

### 4.2 C-Core七项互测

在没有 `p6mutual` 条目的目录中执行以下命令。单独测试某一项时，可在程序名后加1至7的编号，例如 `exec fsmutual 7` 。互测源码 [fsmutual.c](test/test_project6/fsmutual.c) 依赖同目录的 [vm_policy.h](test/test_project6/vm_policy.h) ，提交互测程序时需一并提供。

```text
cd /
exec fsmutual
```

| 编号 | 检查内容 |
| --- | --- |
| 1 | 非对齐偏移下跨多个块读写，逐字节比较，并检查 `SEEK_CUR` 。 |
| 2 | 反复创建和删除目录、文件，用 `statfs` 核对空间回收。 |
| 3 | 不存在的路径、重复创建、非法 fd、读写权限和非法偏移。 |
| 4 | 多级目录、 `.` 和 `..` 寻址、拒绝删除非空目录。 |
| 5 | 创建多个硬链接，删除原名后经别名读写同一份数据，删除最后一个名字后回收空间。 |
| 6 | 使用 `SEEK_SET` 和 `SEEK_END` 测试索引边界和 128 MiB 偏移处的读写，验证空洞读零及间接索引回收。 |
| 7 | 多次修改文件和目录项，从write back切换到write through后，重启检查最新数据和名字。 |

前六项逐项打印 `CASE N assertions passed` 。第2、5、6项还需人工对照各项 `before` 和 `after` 的 `statfs` 输出，已使用的inode数和数据块数应分别回到该项起始值。

看到 `CASE 7 prepared` 后，直接用原介质重启，避免额外执行 `sync` 干扰策略切换测试。回到启动测试时的目录，执行以下命令。

```text
cd /
exec fsmutual verify
```

看到 `CASE 7 assertions passed after restart` 才表示第7项通过。程序恢复原配置并清理临时目录。若出现 `FAIL line` ，按行号定位检查点并查看残留目录。指导书还要求C-Core通过公共测试库随机选出的5份互测程序。

### 4.3 Task 3三类缓存评测

[vmtest.c](test/test_project6/vmtest.c) 使用专用目录 `/p6vmtest` 。使用可断电的实验卡，确保此目录不存在。各测试程序会修改全局缓存配置，请分开运行。

1. 执行 `exec vmtest prepare` ，看到 `Prepared.` 后用同一介质重启，清空内存缓存。
2. 执行 `exec vmtest run` ，记录以下三组ticks。时间越短表示本轮操作越快，实际差异以输出为准。
3. 看到 `Power off NOW` 后立即断电，期间不要执行 `sync` 或 `vmset` 。用同一张卡重新启动，执行 `exec vmtest verify` 。

| 评测 | 比较方式 |
| --- | --- |
| 数据读缓存 | 比较512KiB文件首次读取和再次读取的耗时，逐字节校验放在计时区间外。 |
| 元数据读缓存 | 按相同顺序打开并关闭500个文件，比较第一轮和第二轮查找耗时。 |
| 写策略 | 比较两种策略覆盖写入512KiB的耗时，另用断电重启检查持久化。 |

预期看到 `through=W timer=T pending=0` 。写穿和定时写回保存了新值，尚未到写回周期的文件保留旧值。若最后一项为 `B` ，本次未观察到未同步写入丢失，需检查重启时机及是否发生额外刷盘。验证通过后程序清理目录并恢复原配置。

### 4.4 自选功能sync

两轮测试均使用 [synctest.c](test/test_project6/synctest.c) 。第一轮执行 `exec synctest shell` ，按提示手动输入 `sync` 后重启。第二轮执行 `exec synctest prepare` ，程序内部已同步，提示出现后直接重启，**不要再执行 `sync`** 。每轮重启后均须执行 `exec synctest verify` ，在看到 `synctest PASS` 后再开始下一项。完整操作及失败排查见 [sync测试手册](sync.md) 。
