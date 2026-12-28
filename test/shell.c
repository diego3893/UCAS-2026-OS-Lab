/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *  * * * * * * * * * * *
 *            Copyright (C) 2018 Institute of Computing Technology, CAS
 *               Author : Han Shukai (email : hanshukai@ict.ac.cn)
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *  * * * * * * * * * * *
 *                  The shell acts as a task running in user mode.
 *       The main function is to make system calls through the user's output.
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *  * * * * * * * * * * *
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify,
 * merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
 * persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *  * * * * * * * * * * */

#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include <string.h>
#include <ctype.h>
#include <stddef.h>

#define SHELL_BEGIN 20
#define SHELL_BUFFER_SIZE 256

// exec命令本身占一个位置，其余最多16个程序参数。
#define SHELL_MAX_TOKENS 17

#define SHELL_PATH_SIZE 1024

static char shell_path[SHELL_PATH_SIZE] = "/";

static void print_prompt(){
    printf("root@UCAS_OS:%s# ", shell_path[0] ? shell_path : "?");
}

// cd后才更新shell显示的绝对路径
static void update_shell_path(const char *path){
    if(*path == '/'){ // 绝对路径
        shell_path[0] = '/';
        shell_path[1] = '\0';
    }
    if(shell_path[0] == '\0'){
        return;
    }

    size_t length = strlen(shell_path);

    while(*path){
        if(*path == '/'){
            ++path;
            continue;
        }
        const char *part = path;
        while(*path && *path!='/'){
            ++path;
        }
        size_t part_length = path-part;
        if(part_length==1 && part[0]=='.'){ // 当前目录，忽略，不修改绝对路径
            continue;
        }
        if(part_length==2 && part[0]=='.' && part[1]=='.'){ // 路径回退到父目录
            while(length>1 && shell_path[length-1]!='/'){
                --length;
            }
            if(length > 1){ // 去掉 /
                --length;
            }
            shell_path[length] = '\0';
            continue;
        }

        size_t separator = length>1 ? 1 : 0;
        if(length+separator+part_length >= sizeof(shell_path)){ // buffer不足
            shell_path[0] = '\0';
            return;
        }
        if(separator){
            shell_path[length++] = '/';
        }
        for(size_t i=0; i<part_length; ++i){
            shell_path[length++] = part[i]; // 复制path
        }
        shell_path[length] = '\0';
    }
}

 /**
  * @brief 按空格或制表符拆分命令，直接修改输入缓冲区
  * 
  * @param line 命令行
  * @param tokens 命令+参数
  * @return int 单词数，失败返回-1
  */
static int split_command(char *line, char **tokens){
    int count = 0;
    char *p = line;

    while(*p){
        while(*p==' ' || *p=='\t'){
            p++;
        }

        if(*p == '\0'){
            break;
        }

        if(count >= SHELL_MAX_TOKENS){
            return -1;
        }

        tokens[count++] = p;

        while(*p && *p!=' ' && *p!='\t'){
            p++;
        }

        if(*p){
            *p++ = '\0';
        }
    }

    return count;
}

/**
 * @brief 将十进制字符串转换为正pid
 * 
 * @param str 字符串
 * @param pid 结果pid
 * @return int 1成功，0失败
 */
static int parse_pid(const char *str, pid_t *pid){
    int value = 0;

    if(*str == '\0'){
        return 0;
    }

    while(*str){
        if(*str<'0' || *str>'9'){
            return 0;
        }

        int digit = *str-'0';

        if(value > (2147483647-digit)/10){
            return 0;
        }

        value = value*10+digit;
        str++;
    }

    if(value <= 0){
        return 0;
    }

    *pid = value;
    return 1;
}

/**
 * @brief 解析十六进制CPU掩码
 *
 * @param str 输入串
 * @param mask 掩码
 * @return int 1成功，0失败
 */
static int parse_mask(const char *str, int *mask){
    int value = 0;

    if(str[0]=='0' && (str[1]=='x' || str[1]=='X')){
        str += 2;
    }
    if(*str == '\0'){
        return 0;
    }

    while(*str){
        int digit;

        if(*str>='0' && *str<='9'){
            digit = *str-'0';
        }else if(*str>='a' && *str<='f'){
            digit = *str-'a'+10;
        }else if(*str>='A' && *str<='F'){
            digit = *str-'A'+10;
        }else{
            return 0;
        }
        value = value*16+digit;

        if(value > 3){
            return 0;
        }
        str++;
    }
    if(value == 0){
        return 0;
    }
    *mask = value;
    return 1;
}

/**
 * @brief 解析并执行一条完整命令
 * 
 * @param line 命令行
 */
static void execute_command(char *line){
    char *tokens[SHELL_MAX_TOKENS];
    int length = strlen(line);

    // 去掉末尾空白，再判断是否后台运行。
    while(length>0 && (line[length-1]==' ' || line[length-1]=='\t')){
        line[--length] = '\0';
    }

    int background = length>0 && line[length-1]=='&';

    if(background){
        line[--length] = '\0';
    }

    for(int i=0; i<length; ++i){
        if(line[i] == '&'){
            printf("Invalid use of &.\n");
            return;
        }
    }

    int count = split_command(line, tokens);

    const char *command = tokens[0];

    if(count < 0){
        printf("Too many arguments.\n");
        return;
    }

    if(count == 0){
        if(background){
            printf("Missing command.\n");
        }
        return;
    }

    if(background && strcmp(command, "exec")!=0){
        printf("& is only supported for exec.\n");
        return;
    }

    if(strcmp(command, "ps") == 0){
        if(count != 1){
            printf("Usage: ps\n");
            return;
        }

        sys_ps(); // 显示进程列表
        return;
    }

    if(strcmp(command, "clear") == 0){
        if(count != 1){
            printf("Usage: clear\n");
            return;
        }

        sys_clear(); // 清屏
        sys_move_cursor(0, SHELL_BEGIN);
        printf("------------------- COMMAND -------------------\n");
        return;
    }

    if(strcmp(command, "taskset") == 0){
        int mask;
        pid_t pid = 0;
        char *name = NULL;

        if(count==4 && strcmp(tokens[1], "-p")==0){
            if(!parse_mask(tokens[2], &mask) || !parse_pid(tokens[3], &pid)){
                printf("Usage: taskset -p mask positive_pid\n");
                return;
            }
        }else if(count == 3){
            if(!parse_mask(tokens[1], &mask)){
                printf("Usage: taskset mask name\n");
                return;
            }
            name = tokens[2];
        }else{
            printf("Usage: taskset mask name | taskset -p mask pid\n");
            return;
        }

        pid_t result = sys_taskset(mask, pid, name);

        if(result == 0){
            printf("taskset failed.\n");
            return;
        }

        if(pid == 0){
            printf("Started pid=%d, mask=0x%x\n", result, mask);
        }else{
            printf("Set pid=%d, mask=0x%x\n", result, mask);
        }

        return;
    }

    if(strcmp(command, "exec") == 0){
        if(count < 2){
            printf("Usage: exec name [args...] [&]\n");
            return;
        }

        pid_t pid;
        if(count==2 && strcmp(tokens[1], "shell")==0 && shell_path[0]=='/' && strlen(shell_path)+sizeof("shell")+1<=1024){
            char *child_argv[] = {tokens[1], shell_path};
            pid = sys_exec(tokens[1], 2, child_argv); // 子shell继承路径显示
        }else{
            pid = sys_exec(tokens[1], count-1, &tokens[1]);
        }

        if(pid == 0){
            printf("exec failed.\n");
            return;
        }

        if(background){
            printf("Started pid=%d\n", pid);
        }else{
            sys_waitpid(pid);
        }

        return;
    }

    if(strcmp(command, "kill") == 0){
        pid_t pid;

        if(count!=2 || !parse_pid(tokens[1], &pid)){
            printf("Usage: kill positive_pid\n");
            return;
        }

        if(sys_kill(pid)){ // 杀进程
            printf("Killed pid=%d\n", pid);
        }else{
            printf("No such process.\n");
        }

        return;
    }

    //////////// fs
    if(strcmp(command, "sync") == 0){
        if(count != 1){
            printf("Usage: sync\n");
            return;
        }
        if(sys_sync() < 0){
            printf("sync failed.\n");
        }
        return;
    }

    if(strcmp(command, "mkfs")==0 || strcmp(command, "statfs")==0){
        if(count != 1){
            printf("Usage: %s\n", command);
            return;
        }
        int result = strcmp(command, "mkfs")==0 ? sys_mkfs() : sys_statfs();
        if(result < 0){
            printf("%s failed.\n", command);
        }
        return;
    }

    if(strcmp(command, "ls") == 0){
        int detail = count>=2 && strcmp(tokens[1], "-l")==0;
        int path_index = detail ? 2 : 1;
        if(count > path_index+1){
            printf("Usage: ls [-l] [path]\n");
            return;
        }
        const char *path = count>path_index ? tokens[path_index] : NULL;
        int result = detail ? sys_ls_long(path) : sys_ls(path);
        if(result < 0){
            printf("ls failed.\n");
        }
        return;
    }

    if(strcmp(command, "cd")==0 || strcmp(command, "mkdir")==0 || strcmp(command, "rmdir")==0){
        if(count != 2){
            printf("Usage: %s path\n", command);
            return;
        }
        int result;
        if(strcmp(command, "cd") == 0){
            result = sys_cd(tokens[1]);
            if(result == 0){
                update_shell_path(tokens[1]); // cd后更新path
            }
        }else if(strcmp(command, "mkdir") == 0){
            result = sys_mkdir(tokens[1]);
        }else{
            result = sys_rmdir(tokens[1]);
        }
        if(result < 0){
            printf("%s failed.\n", command);
        }
        return;
    }

    if(strcmp(command, "touch")==0 || strcmp(command, "cat")==0){
        if(count != 2){
            printf("Usage: %s path\n", command);
            return;
        }
        int result = strcmp(command, "touch")==0 ? sys_touch(tokens[1]) : sys_cat(tokens[1]);
        if(result < 0){
            printf("%s failed.\n", command);
        }
        return;
    }

    if(strcmp(command, "ln") == 0){
        if(count != 3){
            printf("Usage: ln old_path new_path\n");
            return;
        }
        if(sys_ln(tokens[1], tokens[2]) < 0){
            printf("ln failed.\n");
        }
        return;
    }

    if(strcmp(command, "rm") == 0){
        if(count != 2){
            printf("Usage: rm path\n");
            return;
        }
        if(sys_rm(tokens[1]) < 0){
            printf("rm failed.\n");
        }
        return;
    }

    printf("unknown command\n");
}

int main(int argc, char *argv[]){
    char line[SHELL_BUFFER_SIZE];
    int length = 0;
    int too_long = 0;
    int skip_lf = 0;

    sys_move_cursor(0, SHELL_BEGIN);
    printf("------------------- COMMAND -------------------\n");

    if(argc==2 && argv[1][0]=='/' && strlen(argv[1])<sizeof(shell_path)){
        strcpy(shell_path, argv[1]);
    }else if(sys_getpid() != 1){
        shell_path[0] = '\0';
    }

    print_prompt();

    while(1){
        // TODO [P3-task1]: call syscall to read UART port
        int ch = sys_getchar();

        if(ch == -1){
            sys_yield();
            continue;
        }

        // TODO [P3-task1]: parse input
        // note: backspace maybe 8('\b') or 127(delete)

        // 将终端发送的\r\n作为一次回车处理。
        if(skip_lf && ch=='\n'){
            skip_lf = 0;
            continue;
        }

        skip_lf = 0;

        if(ch=='\r' || ch=='\n'){
            skip_lf = ch=='\r';

            line[length] = '\0';
            printf("\n");

            // TODO [P3-task1]: ps, exec, kill, clear
            if(too_long){
                printf("Command too long.\n");
            }else{
                execute_command(line);
            }

            length = 0;
            too_long = 0;

            print_prompt();
            continue;
        }

        if(ch=='\b' || ch==127){
            if(length > 0){
                length--;
                printf("\b");
            }
            continue;
        }

        // 输入制表符时按一个空格处理。
        if(ch == '\t'){
            ch = ' ';
        }

        if(ch>=32 && ch<=126){
            if(length < SHELL_BUFFER_SIZE-1){
                line[length++] = ch;
                printf("%c", ch);
            }else{
                too_long = 1;
            }
        }

        /************************************************************/
        /* Do not touch this comment. Reserved for future projects. */
        /************************************************************/
    }

    return 0;
}