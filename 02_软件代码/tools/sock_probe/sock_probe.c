/*==============================================================================
 * sock_probe.c —— Unix 域 socket 自检（板子上直接跑）
 *
 * 作用：把 cmd_socket_open() 做的事【原样重做一遍】，每一步都打印结果。
 *      用来区分两种可能：
 *        A. 板子环境不支持（/tmp 不能建 socket 等）
 *        B. 网关代码没跑到那一步
 *
 * 编译（Ubuntu 交叉编译）：
 *     arm-linux-gnueabi-gcc -O2 -static -o sock_probe sock_probe.c
 *
 * 用法（板子上）：
 *     ./sock_probe                    # 用默认路径
 *     ./sock_probe /tmp/test.sock     # 指定路径
 *==============================================================================*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>

#define DEF_PATH  "/tmp/warehouse-cmd.sock"

int main(int argc, char **argv)
{
    const char        *path = (argc >= 2) ? argv[1] : DEF_PATH;
    int                fd;
    int                rc;
    struct sockaddr_un addr;
    struct stat        st;

    printf("========================================\n");
    printf(" Unix 域 socket 自检\n");
    printf("========================================\n");
    printf("  目标路径 : %s\n", path);
    printf("  路径长度 : %d (上限 %d)\n",
           (int)strlen(path), (int)sizeof(addr.sun_path));
    printf("\n");

    /* ---- 1) 检查路径长度 ---- */
    if (strlen(path) >= sizeof(addr.sun_path)) {
        printf("[1] 路径长度检查  ★ 太长，失败\n");
        return 1;
    }
    printf("[1] 路径长度检查  通过\n");

    /* ---- 2) 检查旧文件 ---- */
    if (stat(path, &st) == 0) {
        printf("[2] 旧文件存在    mode=0%o  %s\n", (unsigned)st.st_mode,
               S_ISSOCK(st.st_mode) ? "(是 socket，会先 unlink)" : "(不是 socket！)");
        if (S_ISSOCK(st.st_mode)) {
            if (unlink(path) == 0) {
                printf("    已 unlink\n");
            } else {
                printf("    ★ unlink 失败: %s\n", strerror(errno));
            }
        } else {
            printf("    ★ 不是 socket 文件，网关会拒绝覆盖\n");
            return 1;
        }
    } else {
        printf("[2] 旧文件不存在   (正常)\n");
    }

    /* ---- 3) socket() ---- */
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        printf("[3] socket()      ★ 失败: %s\n", strerror(errno));
        return 1;
    }
    printf("[3] socket()      成功 fd=%d\n", fd);

    /* ---- 4) bind() ---- */
    (void)memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

    rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0) {
        printf("[4] bind()        ★ 失败: %s (errno=%d)\n", strerror(errno), errno);
        (void)close(fd);
        return 1;
    }
    printf("[4] bind()        成功\n");

    /* ---- 5) chmod ---- */
    rc = chmod(path, 0666);
    printf("[5] chmod 0666    %s\n", (rc == 0) ? "成功" : strerror(errno));

    /* ---- 6) listen() ---- */
    rc = listen(fd, 4);
    if (rc < 0) {
        printf("[6] listen()      ★ 失败: %s\n", strerror(errno));
        (void)close(fd);
        (void)unlink(path);
        return 1;
    }
    printf("[6] listen()      成功\n");

    /* ---- 7) 确认文件真的在 ---- */
    printf("\n========================================\n");
    printf(" ★ socket 已创建，请【另开一个终端】确认：\n");
    printf("     ls -l %s\n", path);
    printf("========================================\n");
    printf("\n");

    /* 打印目录内容（自己能看到的证据）*/
    printf("--- /tmp 目录内容 ---\n");
    (void)fflush(stdout);
    rc = system("ls -l /tmp/ | head -20");
    (void)rc;

    printf("\n--- 本进程的 fd ---\n");
    (void)fflush(stdout);
    {
        char cmd[128];
        (void)snprintf(cmd, sizeof(cmd), "ls -l /proc/%d/fd 2>/dev/null", (int)getpid());
        rc = system(cmd);
        (void)rc;
    }

    printf("\n--- 保持 30 秒，你可以在另一个终端检查 ---\n");
    (void)fflush(stdout);
    sleep(30);

    printf("\n清理并退出\n");
    (void)close(fd);
    (void)unlink(path);
    return 0;
}
