# Project 6 文件系统（A-Core）

本项目在 UCAS_OS 上实现了基于 SD 卡的文件系统，包含多级目录、普通文件读写、硬链接、详细目录列表和大文件读写。验收按 P6 指导书第 5 节的 A-Core 要求进行，互测程序覆盖表 P6-6 的前六项。

## 1 文件系统实现

文件系统从启动介质的 512 MiB 偏移处开始，占 512 MiB，块大小为 4 KiB。区域内依次存放超级块、inode 位图、块位图、inode 表和数据区。目录项保存名字和 inode 编号，查找路径时逐级用名字找到下一个 inode，支持绝对路径、相对路径、 `.` 和 `..` 。

- 普通文件的 inode 有 12 个直接块号，以及一级、二级间接索引各一个。文件逻辑大小上限为 512 MiB，实际可写入的数据量取决于剩余空间。跳过的区域可以保留为空洞，读出来的字节值为零。
- 每个进程有 16 个 fd 槽位，同一进程的线程共享。 `lseek` 支持 `SEEK_SET` 、 `SEEK_CUR` 和 `SEEK_END` ，成功后同时设置读、写偏移。 `SEEK_CUR` 以最近一次读写所用的偏移为基准。
- `ln` 给普通文件新增一个目录项，原名和新名共享同一个 inode。 `rm` 删除一个名字。当链接数和打开的 fd 数都归零时，回收 inode、数据块和间接索引块。最后一个线程退出时关闭进程剩余的 fd，挂载时清理上次留下的无链接文件。

主要源码见 [kernel/fs/fs.c](kernel/fs/fs.c)、[test/shell.c](test/shell.c) 和 [tiny_libc/include/unistd.h](tiny_libc/include/unistd.h)。

## 2 编译与启动

在 Linux 实验环境的仓库根目录执行 `make` 。当前 `PROJECT_IDX = 6` ，默认交叉编译器为 `riscv64-unknown-linux-gnu-gcc` 。输出镜像为 `build/image` ，会自动包含 `rwfile` 和 `fsmutual` 。 [Makefile](Makefile)

### 2.1 开发板

用 `lsblk -b -o NAME,PATH,SIZE,TYPE,MOUNTPOINT` 确认课程 SD 卡的整盘设备名。以下以整盘 `/dev/sdb` 为例， `make floppy` 会把镜像写入它的第三分区 `/dev/sdb3` 。SD 卡使用本身的空间存放文件系统，直接写入 `make` 生成的启动镜像即可。

```sh
make floppy DISK=/dev/sdb
sync
make minicom
```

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
```

1. `exec rwfile` 打印 10 行 `hello world!` 。第一次 `ls -l .` 显示两个名字，inode 编号相同，链接数都为 2，大小都为 130 字节。
2. `ls -l alias.txt` 只显示别名这一行。删除原名后，目录只剩 `alias.txt` ，inode 编号和大小保持，链接数降到 1， `cat` 仍能读出原内容。
3. 用同一块 SD 卡或同一个 QEMU 镜像重启，执行 `ls -l /p6check/sub` 和 `cat /p6check/sub/alias.txt` ，检查别名、inode 编号、链接数和数据是否保留。

测试后切回 `/` ，依次用 `rm /p6check/sub/alias.txt` 、 `rmdir /p6check/sub` 、 `rmdir /p6check` 清理。

### 4.2 A-Core 六项互测

在没有 `p6mutual` 条目的目录中运行 `exec fsmutual` 可测试全部六项。下面三条命令单独测试 Task 2 之后的新增功能。

```text
exec fsmutual 4
exec fsmutual 5
exec fsmutual 6
```

| 编号 | 检查内容 |
| --- | --- |
| 1 | 非对齐偏移下跨多个块读写，逐字节比较，并检查 `SEEK_CUR` 。 |
| 2 | 反复创建和删除目录、文件，用 `statfs` 核对空间回收。 |
| 3 | 不存在的路径、重复创建、非法 fd、读写权限和非法偏移。 |
| 4 | 多级目录、 `.` 和 `..` 寻址、拒绝删除非空目录。 |
| 5 | 创建多个硬链接，删除原名后经别名读写同一份数据，删除最后一个名字后回收空间。 |
| 6 | 使用 `SEEK_SET` 和 `SEEK_END` 测试索引边界和 128 MiB 偏移处的读写，验证空洞读零及间接索引回收。 |

每项断言通过会打印 `CASE N assertions passed` 。第 2、5、6 项还需要人工对照同一项 `before` 和 `after` 的 `statfs` 输出，已使用的 inode 数和数据块数应分别回到该项的起始值。成功结束后会清理临时目录。若出现 `FAIL line ...` ，可按行号在 [fsmutual.c](test/test_project6/fsmutual.c) 定位检查点，并查看留下的 `p6mutual` 。
