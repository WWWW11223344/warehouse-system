/*==============================================================================
 * reactor.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：★ 单线程事件循环实现（epoll + timerfd + eventfd）
 *==============================================================================*/

#include "reactor.h"
#include "logger.h"
#include "gateway_types.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>

#define REACTOR_MOD "reactor"

/* epoll_wait 一次最多带回多少事件 */
#define REACTOR_MAX_EVENTS 16

/* 事件来源标记，放在 epoll_data.u64 里 */
#define TAG_FD      0ULL
#define TAG_TIMER   1ULL

#define TAG_SHIFT   56U
#define IDX_MASK    0x00FFFFFFFFFFFFFFULL


static inline uint64_t ep_data(uint64_t tag, uint64_t idx)
{
    return (tag << TAG_SHIFT) | (idx & IDX_MASK);
}

static inline uint64_t ep_tag(uint64_t d)
{
    return (d >> TAG_SHIFT) & 0xFFULL;
}

static inline uint32_t ep_idx(uint64_t d)
{
    return (uint32_t)(d & IDX_MASK);
}


/*------------------------------------------------------------------------------
 * 内部：把 interval_ms 转成 itimerspec
 *------------------------------------------------------------------------------*/
static void set_its(struct itimerspec *its, uint32_t interval_ms)
{
    memset(its, 0, sizeof(*its));
    its->it_value.tv_sec     = (time_t)(interval_ms / 1000U);
    its->it_value.tv_nsec    = (long)(interval_ms % 1000U) * 1000000L;
    if (its->it_value.tv_sec == 0 && its->it_value.tv_nsec == 0) {
        its->it_value.tv_nsec = 1000000L;   /* 兜底 1ms，0 会 disarm */
    }
}


/*==============================================================================
 * 生命周期
 *==============================================================================*/
int reactor_init(reactor_t *r)
{
    struct epoll_event ev;

    if (r == NULL) {
        return REACTOR_ERR_PARAM;
    }
    memset(r, 0, sizeof(*r));
    r->epfd    = -1;
    r->wake_fd = -1;

    r->epfd = epoll_create1(EPOLL_CLOEXEC);
    if (r->epfd < 0) {
        LOG_ERROR(REACTOR_MOD, REACTOR_ERR_EPOLL, "epoll_create1 失败: %s", strerror(errno));
        return REACTOR_ERR_EPOLL;
    }

    /* eventfd 代替 signalfd：
     *   信号处理函数里只能做 async-signal-safe 的事，write() 是安全的；
     *   而 signalfd 的语义依赖信号被屏蔽的时机，跨线程容易漏。
     *   eventfd 语义最简单 —— 信号来了就 write 8 字节。 */
    r->wake_fd = eventfd(0U, EFD_CLOEXEC | EFD_NONBLOCK);
    if (r->wake_fd < 0) {
        LOG_ERROR(REACTOR_MOD, REACTOR_ERR_EPOLL, "eventfd 创建失败: %s", strerror(errno));
        (void)close(r->epfd);
        r->epfd = -1;
        return REACTOR_ERR_EPOLL;
    }

    memset(&ev, 0, sizeof(ev));
    ev.events   = EPOLLIN;
    ev.data.u64 = ep_data(TAG_FD, 0U);
    /* wake_fd 固定占 slot 0，不做删除 */
    if (epoll_ctl(r->epfd, EPOLL_CTL_ADD, r->wake_fd, &ev) != 0) {
        LOG_ERROR(REACTOR_MOD, REACTOR_ERR_EPOLL, "注册 eventfd 失败: %s", strerror(errno));
        (void)close(r->wake_fd);
        (void)close(r->epfd);
        r->wake_fd = -1;
        r->epfd    = -1;
        return REACTOR_ERR_EPOLL;
    }
    r->fds[0].fd       = r->wake_fd;
    r->fds[0].on_event = NULL;
    r->fds[0].ctx      = NULL;
    r->fds[0].name     = "wake";
    r->fd_count        = 1U;
    r->running         = 0;

    LOG_INFO(REACTOR_MOD, GW_OK, "reactor 就绪 (epfd=%d, wake_fd=%d)", r->epfd, r->wake_fd);
    return REACTOR_OK;
}


void reactor_deinit(reactor_t *r)
{
    uint8_t i;

    if (r == NULL) {
        return;
    }
    for (i = 0U; i < REACTOR_MAX_TIMERS; i++) {
        if (r->timers[i] != NULL) {
            (void)reactor_del_timer(r, r->timers[i]);
        }
    }
    if (r->wake_fd >= 0) {
        (void)close(r->wake_fd);
        r->wake_fd = -1;
    }
    if (r->epfd >= 0) {
        (void)close(r->epfd);
        r->epfd = -1;
    }
    r->fd_count = 0U;
}


/*==============================================================================
 * fd 注册
 *==============================================================================*/
static int reactor_find_fd(const reactor_t *r, int fd)
{
    uint8_t i;

    for (i = 1U; i < REACTOR_MAX_FDS; i++) {
        if (r->fds[i].on_event != NULL && r->fds[i].fd == fd) {
            return (int)i;
        }
    }
    return -1;
}


int reactor_add_fd(reactor_t *r, int fd, uint32_t events,
                   reactor_fd_fn cb, void *ctx, const char *name)
{
    struct epoll_event ev;
    uint32_t           epev = 0U;
    uint8_t            i;
    int                slot = -1;

    if (r == NULL || r->epfd < 0 || fd < 0 || cb == NULL) {
        return REACTOR_ERR_PARAM;
    }
    if (reactor_find_fd(r, fd) >= 0) {
        LOG_WARN(REACTOR_MOD, GW_OK, "fd %d 已注册，忽略重复注册", fd);
        return REACTOR_ERR_FULL;
    }

    for (i = 1U; i < REACTOR_MAX_FDS; i++) {
        if (r->fds[i].on_event == NULL) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        LOG_ERROR(REACTOR_MOD, REACTOR_ERR_FULL, "监听项已满(%u)", REACTOR_MAX_FDS);
        return REACTOR_ERR_FULL;
    }

    if ((events & REACTOR_IN) != 0U) {
        epev |= EPOLLIN;
    }
    if ((events & REACTOR_OUT) != 0U) {
        epev |= EPOLLOUT;
    }
    /* 常开 RDHUP：对端半关（MQTT broker 发 FIN）要能立刻知道 */
    epev |= EPOLLRDHUP;

    memset(&ev, 0, sizeof(ev));
    ev.events   = epev;
    ev.data.u64 = ep_data(TAG_FD, (uint64_t)slot);

    if (epoll_ctl(r->epfd, EPOLL_CTL_ADD, fd, &ev) != 0) {
        LOG_ERROR(REACTOR_MOD, REACTOR_ERR_EPOLL, "epoll_ctl ADD fd=%d 失败: %s",
                  fd, strerror(errno));
        return REACTOR_ERR_EPOLL;
    }

    r->fds[slot].on_event = cb;
    r->fds[slot].ctx      = ctx;
    r->fds[slot].name     = (name != NULL) ? name : "fd";
    r->fds[slot].fd       = fd;
    r->fd_count++;

    LOG_DEBUG(REACTOR_MOD, GW_OK, "注册 fd=%d (%s)", fd, r->fds[slot].name);
    return slot;
}


int reactor_mod_fd(reactor_t *r, int fd, uint32_t events)
{
    struct epoll_event ev;
    int                slot;
    uint32_t           epev = EPOLLRDHUP;

    if (r == NULL || r->epfd < 0 || fd < 0) {
        return REACTOR_ERR_PARAM;
    }
    slot = reactor_find_fd(r, fd);
    if (slot < 0) {
        return REACTOR_ERR_PARAM;
    }
    if ((events & REACTOR_IN) != 0U) {
        epev |= EPOLLIN;
    }
    if ((events & REACTOR_OUT) != 0U) {
        epev |= EPOLLOUT;
    }

    memset(&ev, 0, sizeof(ev));
    ev.events   = epev;
    ev.data.u64 = ep_data(TAG_FD, (uint64_t)slot);
    return (epoll_ctl(r->epfd, EPOLL_CTL_MOD, fd, &ev) == 0) ? REACTOR_OK : REACTOR_ERR_EPOLL;
}


int reactor_del_fd(reactor_t *r, int fd)
{
    int slot;

    if (r == NULL || r->epfd < 0 || fd < 0) {
        return REACTOR_ERR_PARAM;
    }
    slot = reactor_find_fd(r, fd);
    if (slot <= 0) {           /* <=0：不存在，或想删 wake_fd */
        return REACTOR_ERR_PARAM;
    }
    (void)epoll_ctl(r->epfd, EPOLL_CTL_DEL, fd, NULL);

    r->fds[slot].on_event = NULL;
    r->fds[slot].ctx      = NULL;
    r->fds[slot].name     = NULL;
    r->fds[slot].fd       = -1;
    if (r->fd_count > 0U) {
        r->fd_count--;
    }
    return REACTOR_OK;
}


/*==============================================================================
 * 定时器
 *==============================================================================*/
void reactor_timer_init(reactor_timer_t *t, reactor_timer_fn cb, void *ctx,
                        uint32_t interval_ms, uint8_t flags, const char *name)
{
    if (t == NULL) {
        return;
    }
    memset(t, 0, sizeof(*t));
    t->on_timer    = cb;
    t->ctx         = ctx;
    t->interval_ms = (interval_ms == 0U) ? 1U : interval_ms;
    t->flags       = (uint8_t)(flags & REACTOR_TIMER_REPEAT);
    t->tfd         = -1;
    t->name        = (name != NULL) ? name : "timer";
}


int reactor_add_timer(reactor_t *r, reactor_timer_t *t)
{
    struct epoll_event ev;
    struct itimerspec  its;
    uint8_t            i;
    int                slot = -1;

    if (r == NULL || r->epfd < 0 || t == NULL || t->on_timer == NULL) {
        return REACTOR_ERR_PARAM;
    }
    for (i = 0U; i < REACTOR_MAX_TIMERS; i++) {
        if (r->timers[i] == NULL) {
            slot = (int)i;
            break;
        }
        if (r->timers[i] == t) {
            return REACTOR_OK;      /* 已加过，幂等 */
        }
    }
    if (slot < 0) {
        LOG_ERROR(REACTOR_MOD, REACTOR_ERR_FULL, "定时器已满(%u)", REACTOR_MAX_TIMERS);
        return REACTOR_ERR_FULL;
    }

    if (t->tfd < 0) {
        t->tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (t->tfd < 0) {
            LOG_ERROR(REACTOR_MOD, REACTOR_ERR_EPOLL, "timerfd_create 失败: %s", strerror(errno));
            return REACTOR_ERR_EPOLL;
        }
    }

    set_its(&its, t->interval_ms);
    if ((t->flags & REACTOR_TIMER_REPEAT) != 0U) {
        its.it_interval = its.it_value;   /* 周期：自动重装 */
    }
    if (timerfd_settime(t->tfd, 0, &its, NULL) != 0) {
        LOG_ERROR(REACTOR_MOD, REACTOR_ERR_EPOLL, "timerfd_settime 失败: %s", strerror(errno));
        return REACTOR_ERR_EPOLL;
    }
    t->flags |= REACTOR_TIMER_ARMED;

    memset(&ev, 0, sizeof(ev));
    ev.events   = EPOLLIN;
    ev.data.u64 = ep_data(TAG_TIMER, (uint64_t)slot);
    if (epoll_ctl(r->epfd, EPOLL_CTL_ADD, t->tfd, &ev) != 0) {
        LOG_ERROR(REACTOR_MOD, REACTOR_ERR_EPOLL, "注册定时器失败: %s", strerror(errno));
        return REACTOR_ERR_EPOLL;
    }
    r->timers[slot] = t;
    LOG_DEBUG(REACTOR_MOD, GW_OK, "注册定时器 %s (%ums)", t->name, t->interval_ms);
    return REACTOR_OK;
}


int reactor_del_timer(reactor_t *r, reactor_timer_t *t)
{
    uint8_t i;

    if (r == NULL || t == NULL) {
        return REACTOR_ERR_PARAM;
    }
    for (i = 0U; i < REACTOR_MAX_TIMERS; i++) {
        if (r->timers[i] == t) {
            if (t->tfd >= 0) {
                (void)epoll_ctl(r->epfd, EPOLL_CTL_DEL, t->tfd, NULL);
                (void)close(t->tfd);
                t->tfd = -1;
            }
            t->flags &= (uint8_t)~REACTOR_TIMER_ARMED;
            r->timers[i] = NULL;
            return REACTOR_OK;
        }
    }
    return REACTOR_ERR_PARAM;
}


int reactor_timer_rearm(reactor_timer_t *t, uint32_t interval_ms)
{
    struct itimerspec its;

    if (t == NULL || t->tfd < 0) {
        return REACTOR_ERR_PARAM;
    }
    t->interval_ms = (interval_ms == 0U) ? 1U : interval_ms;
    set_its(&its, t->interval_ms);
    if ((t->flags & REACTOR_TIMER_REPEAT) != 0U) {
        its.it_interval = its.it_value;
    }
    return (timerfd_settime(t->tfd, 0, &its, NULL) == 0) ? REACTOR_OK : REACTOR_ERR_EPOLL;
}


/*==============================================================================
 * 退出控制
 *==============================================================================*/
void reactor_stop(reactor_t *r)
{
    if (r == NULL) {
        return;
    }
    r->running = 0;

    /* 唤醒正在 epoll_wait 的自己（如果是从回调里调，这次写是多余的，
     * 但代价极小，换来"任何上下文调都生效"） */
    if (r->wake_fd >= 0) {
        uint64_t one = 1U;
        ssize_t  n   = write(r->wake_fd, &one, sizeof(one));
        (void)n;
    }
}


int reactor_is_running(const reactor_t *r)
{
    return (r != NULL) ? r->running : 0;
}


int reactor_wake_fd(const reactor_t *r)
{
    return (r != NULL) ? r->wake_fd : -1;
}


void reactor_set_shutdown_hook(reactor_t *r, void (*hook)(void *ctx), void *ctx)
{
    if (r == NULL) {
        return;
    }
    r->shutdown_hook = hook;
    r->shutdown_ctx  = ctx;
}


uint32_t reactor_loop_count(const reactor_t *r)
{
    return (r != NULL) ? r->loop_count : 0U;
}


uint32_t reactor_fd_count(const reactor_t *r)
{
    return (r != NULL) ? (uint32_t)r->fd_count : 0U;
}


/*==============================================================================
 * 分发
 *
 * 注意 wake_fd 的处理：读掉计数值（不清的话 epoll 会一直报可读），
 * 然后跑退出钩子并结束循环。
 *==============================================================================*/
static void dispatch_fd(reactor_t *r, uint32_t idx, uint32_t revents)
{
    uint32_t mapped = 0U;

    if (idx >= REACTOR_MAX_FDS) {
        return;
    }
    if (idx == 0U) {
        uint64_t drain = 0U;
        ssize_t  n     = read(r->wake_fd, &drain, sizeof(drain));
        (void)n;
        LOG_INFO(REACTOR_MOD, GW_OK, "收到退出信号，开始优雅退出");
        if (r->shutdown_hook != NULL) {
            r->shutdown_hook(r->shutdown_ctx);
        }
        r->running = 0;
        return;
    }
    if (r->fds[idx].on_event == NULL) {
        return;         /* 已被删除，epoll 里的旧事件丢掉即可 */
    }

    if ((revents & EPOLLIN) != 0U) {
        mapped |= REACTOR_IN;
    }
    if ((revents & EPOLLOUT) != 0U) {
        mapped |= REACTOR_OUT;
    }
    if ((revents & (EPOLLERR | EPOLLHUP | EPOLLRDHUP)) != 0U) {
        mapped |= REACTOR_ERR;
    }

    r->fds[idx].on_event(r->fds[idx].fd, mapped, r->fds[idx].ctx);
}


static void dispatch_timer(reactor_t *r, uint32_t idx, uint64_t now_ms)
{
    reactor_timer_t *t;
    uint64_t         expirations = 0U;
    ssize_t          n;

    if (idx >= REACTOR_MAX_TIMERS) {
        return;
    }
    t = r->timers[idx];
    if (t == NULL) {
        return;
    }

    /* 必须把计数读干净：不读的话 timerfd 一直是可读状态，
     * epoll 会变成忙循环把 CPU 打满（这是 timerfd 最经典的坑） */
    n = read(t->tfd, &expirations, sizeof(expirations));
    if (n != (ssize_t)sizeof(expirations)) {
        return;
    }

    t->on_timer(now_ms, t->ctx);
}


/*==============================================================================
 * 单次迭代
 *==============================================================================*/
int reactor_poll_once(reactor_t *r, int timeout_ms)
{
    struct epoll_event events[REACTOR_MAX_EVENTS];
    int                n;
    int                i;
    uint64_t           now;

    if (r == NULL || r->epfd < 0) {
        return REACTOR_ERR_PARAM;
    }

    do {
        n = epoll_wait(r->epfd, events, REACTOR_MAX_EVENTS, timeout_ms);
    } while (n < 0 && errno == EINTR);

    if (n < 0) {
        LOG_ERROR(REACTOR_MOD, REACTOR_ERR_EPOLL, "epoll_wait 失败: %s", strerror(errno));
        return REACTOR_ERR_EPOLL;
    }

    now = gw_now_ms();

    for (i = 0; i < n; i++) {
        uint64_t d   = events[i].data.u64;
        uint64_t tag = ep_tag(d);
        uint32_t idx = ep_idx(d);

        if (tag == TAG_TIMER) {
            dispatch_timer(r, idx, now);
        } else {
            dispatch_fd(r, idx, (uint32_t)events[i].events);
        }
    }
    r->loop_count++;
    return n;
}


int reactor_run(reactor_t *r)
{
    if (r == NULL || r->epfd < 0) {
        return REACTOR_ERR_PARAM;
    }
    r->running = 1;
    LOG_INFO(REACTOR_MOD, GW_OK, "事件循环启动，监听 %u 个 fd", (unsigned)r->fd_count);

    while (r->running != 0) {
        int rc = reactor_poll_once(r, 1000);
        if (rc < 0) {
            /* epoll 本身坏了没法恢复，直接退出让守护进程重启 */
            LOG_ERROR(REACTOR_MOD, rc, "事件循环异常退出");
            r->running = 0;
            return rc;
        }
    }

    LOG_INFO(REACTOR_MOD, GW_OK, "事件循环结束（迭代 %u 次）", r->loop_count);
    return REACTOR_OK;
}
