/*==============================================================================
 * reactor.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：★ 一阶段：单线程事件循环（epoll + timerfd + eventfd）
 *
 * 【职责】
 *   ① epoll 统一监听：串口 fd、MQTT socket fd、timerfd、eventfd
 *   ② timerfd 驱动周期任务：轮询推进、心跳、遥测刷盘、MQTT 退避
 *   ③ eventfd 承接信号 —— 信号处理函数只 write 一个 8 字节，
 *      真正的优雅退出在事件循环里做（信号上下文里不能干复杂活）
 *
 * 【边界】
 *   epoll 只报告"就绪"，【不解决粘包】。字节流怎么切帧是
 *   protocol/frame_parser.c 的事，reactor 不碰协议。
 *==============================================================================*/

#ifndef __REACTOR_H__
#define __REACTOR_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* reactor 错误码 */
#define REACTOR_OK             0
#define REACTOR_ERR_PARAM      (-1)
#define REACTOR_ERR_EPOLL      (-2)
#define REACTOR_ERR_FULL       (-3)     /* 监听项满了 */

#define REACTOR_MAX_FDS        16U      /* 一阶段就串口 + MQTT 两个 */
#define REACTOR_MAX_TIMERS     8U

/* 事件掩码 */
#define REACTOR_IN             0x01U    /* 可读 / 有连接 */
#define REACTOR_OUT            0x02U    /* 可写 */
#define REACTOR_ERR            0x04U    /* 出错或挂断 */

/* fd 就绪回调。ctx 是注册时给的用户指针。 */
typedef void (*reactor_fd_fn)(int fd, uint32_t events, void *ctx);

/* 定时器回调。now_ms 是本次到期时刻（单调毫秒）。 */
typedef void (*reactor_timer_fn)(uint64_t now_ms, void *ctx);

typedef struct {
    int          fd;
    reactor_fd_fn on_event;
    void         *ctx;
    const char   *name;      /* 日志用，静态字符串 */
} reactor_fd_cb_t;

/* 定时器标志 */
#define REACTOR_TIMER_REPEAT   0x01U    /* 不加就是一次性 */
#define REACTOR_TIMER_ARMED    0x02U    /* 内部用：timerfd 已建 */

typedef struct {
    reactor_timer_fn on_timer;
    void            *ctx;
    uint32_t         interval_ms;
    uint8_t          flags;
    int              tfd;           /* 内部：timerfd */
    const char      *name;
} reactor_timer_t;

/*==============================================================================
 * 事件循环
 *
 * 结构体放在头文件里，是因为信号处理函数要能直接读 wake_fd ——
 * 信号上下文里不能调任何非 async-signal-safe 的函数（包括 getter）。
 * 除 wake_fd 外，其余字段外部只读不可写。
 *==============================================================================*/
struct reactor {
    int                epfd;
    int                wake_fd;      /* eventfd：信号 -> 事件循环 */
    volatile int       running;      /* 1 = 继续跑 */
    void             (*shutdown_hook)(void *ctx);
    void              *shutdown_ctx;

    reactor_fd_cb_t    fds[REACTOR_MAX_FDS];
    reactor_timer_t   *timers[REACTOR_MAX_TIMERS];

    uint32_t           loop_count;
    uint8_t            fd_count;
};

typedef struct reactor reactor_t;


/*==============================================================================
 * 生命周期
 *==============================================================================*/

/* 创建：epoll fd + eventfd 一起建好。
 * eventfd 是给信号处理函数用的，信号里只能 write 它。 */
int  reactor_init(reactor_t *r);
void reactor_deinit(reactor_t *r);

/*==============================================================================
 * 注册
 *
 * add_fd 返回：>=0 成功（返回 slot 下标）；<0 见错误码
 * 重复注册同一个 fd 返回 REACTOR_ERR_FULL（不覆盖，避免悄悄换掉回调）
 *==============================================================================*/
int reactor_add_fd(reactor_t *r, int fd, uint32_t events,
                   reactor_fd_fn cb, void *ctx, const char *name);

/* 改关心的事件（如 MQTT 有数据要发时加 EPOLLOUT） */
int reactor_mod_fd(reactor_t *r, int fd, uint32_t events);

int reactor_del_fd(reactor_t *r, int fd);

/*==============================================================================
 * 定时器
 *
 * init 只填参数不建 fd；真正创建 timerfd 在 add_timer 里。
 * flags 给 REACTOR_TIMER_REPEAT 就是周期，否则一次性（回调后可 rearm）。
 *==============================================================================*/
void reactor_timer_init(reactor_timer_t *t, reactor_timer_fn cb, void *ctx,
                        uint32_t interval_ms, uint8_t flags, const char *name);
int  reactor_add_timer(reactor_t *r, reactor_timer_t *t);
int  reactor_del_timer(reactor_t *r, reactor_timer_t *t);

/* 重新武装定时器（一次性定时器回调里调；周期定时器也可用来重置相位） */
int  reactor_timer_rearm(reactor_timer_t *t, uint32_t interval_ms);

/*==============================================================================
 * 退出
 *
 * reactor_stop 可以【在信号处理函数里】调用吗？—— 不可以。
 *   信号里请 write(r->wake_fd, ...)；本函数给主线程/回调里调。
 *==============================================================================*/
void     reactor_stop(reactor_t *r);
int      reactor_is_running(const reactor_t *r);

/* 给信号处理函数用的 eventfd。写 8 字节即可唤醒循环并触发退出。 */
int      reactor_wake_fd(const reactor_t *r);

/* 注册退出钩子：reactor 收到 eventfd 后先跑它再返回（优雅退出用） */
void     reactor_set_shutdown_hook(reactor_t *r, void (*hook)(void *ctx), void *ctx);

/*==============================================================================
 * 主循环
 *
 * 返回：REACTOR_OK（正常 stop）/ 负错误码
 *
 * ⚠️ 所有业务回调都在【这一个线程】里跑。
 *    任何回调里都不许阻塞（不许 sleep、不许等锁），否则整条链路停摆。
 *==============================================================================*/
int reactor_run(reactor_t *r);

/* 单次迭代（测试用：跑一轮就返回） */
int reactor_poll_once(reactor_t *r, int timeout_ms);

/* 统计 */
uint32_t reactor_loop_count(const reactor_t *r);
uint32_t reactor_fd_count(const reactor_t *r);

#ifdef __cplusplus
}
#endif

#endif /* __REACTOR_H__ */
