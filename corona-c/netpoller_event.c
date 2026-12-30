
#if defined(_WIN32)
/* winsock2.h 必须先于 windows.h（libevent/其它头可能拉 windows.h） */
# include <winsock2.h>
# include <ws2tcpip.h>      /* struct addrinfo / freeaddrinfo / getaddrinfo */
#endif

#include <event2/event.h>
#include <event2/thread.h>
#include <event2/dns.h>
#include <errno.h>
#include <time.h>
#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>
#include <string.h>
#if !defined(_WIN32)
# include <netdb.h>
# include <sys/socket.h>
# include <netinet/in.h>
#endif

#include "coronagc.h"
#include "coronapriv.h"
#include "crnref.h"
#include "cxlfhash.h"
#include "futex.h"
#include "yieldtypes.h"

// 由于 hook中没有hook epoll_wait, epoll_create,
// 所以在这是可以使用libev/libuv。
// 如果以后hook，则这的实现无效了。看似也不需要hook epoll

// typedef struct ev_loop ev_loop;

#define EV_IO EV_READ|EV_WRITE|EV_CLOSED
#define EV_TIMER EV_TIMEOUT
#define EV_DNS_RESOLV 0

typedef struct netpoller {
    struct event_base * loop;
    struct evdns_base* dnsbase;
    HashTable* watchers; // ev_watcher* => fiber*
    pmutex_t evmu;
} netpoller;

static netpoller* gnpl__ = 0;

static void netpoller_logcb(int severity, const char *msg) {
    // libevent 的 kevent/changelist 报错此前被完全吞掉，现场无法判断空转来源；
    // 只放行 WARN/ERR 并按 3 秒节流，避免异常时日志本身变成热点。
    if (severity < EVENT_LOG_WARN) return;
    static time_t s_last = 0;
    time_t now = time(NULL);
    if (now - s_last < 3) return;
    s_last = now;
    lwarn("libevent(%d) %s\n", severity, msg != nilptr ? msg : "");
}
void netpoller_use_threads() {
#if defined(_WIN32)
    int threv = evthread_use_windows_threads();
    assert(threv == 0);
#else
    int threv = evthread_use_pthreads();
    assert(threv == 0);
#endif
    // or evthread_use_windows_threads()
    event_set_mem_functions(crn_gc_malloc, crn_gc_realloc, crn_gc_free);
    event_set_log_callback(netpoller_logcb);
}

netpoller* netpoller_new() {
    assert(gnpl__ == 0);
#if defined(_WIN32)
    /* libevent 不初始化 Winsock；Windows backend 走 select()，连 timer-only
     * 循环也要先 WSAStartup，否则 WSANOTINITIALISED(10093)。 */
    static int wsa_inited = 0;
    if (!wsa_inited) {
        WSADATA wsa;
        int wr = WSAStartup(MAKEWORD(2, 2), &wsa);
        assert(wr == 0);
        wsa_inited = 1;
    }
#endif
    netpoller* np = (netpoller*)crn_gc_malloc(sizeof(netpoller));
    pmutex_init(&np->evmu, nilptr);
    np->loop = event_base_new();
    assert(np->loop != 0);
    np->dnsbase = evdns_base_new(np->loop, 1);
    evdns_base_load_hosts(np->dnsbase, NULL);

    // hashtable_new(&np->watchers);

    gnpl__ = np;
    log_info("using backend libevent");
    return np;
}

static void netpoller_heartbeat_cb(evutil_socket_t fd, short what, void* arg) {
    netpoller* np = (netpoller*)arg;
    (void)fd;
    (void)what;

    // 沿用原来的 586ms 唤醒节拍；每 9 拍打印一次 base 里的事件数，
    // 用于区分“kevent 立即返回”和“确实有持续 ready 的 fd”。
    static int64_t tick = 0;
    if ((tick++ % 9) == 0) {
        // 用 WARN 级别输出：默认日志级别会过滤 INFO，现场需要能直接看到。
        lwarn("np tick added=%d active=%d\n",
              event_base_get_num_events(np->loop, EVENT_BASE_COUNT_ADDED),
              event_base_get_num_events(np->loop, EVENT_BASE_COUNT_ACTIVE));
    }
}

void netpoller_loop() {
    netpoller* np = gnpl__;
    assert(np != 0);

    struct timeval tv = {0};
    tv.tv_sec =  0;
    tv.tv_usec = 586000;

    // 持久心跳，取代每轮 loopexit 挂一次性 timer：kqueue 上不再反复
    // EV_ADD/EV_DELETE 同一个 timer。
    struct event* hb = event_new(np->loop, -1, EV_PERSIST,
                                 netpoller_heartbeat_cb, np);
    assert(hb != 0);
    int rv = event_add(hb, &tv);
    assert(rv == 0);

    for (;;) {
        cxlfhash_quiescent(); // 即将进入事件循环长等待
        rv = event_base_loop(np->loop, EVLOOP_NO_EXIT_ON_EMPTY);
        // 原代码丢弃 event_base_dispatch 返回值并立刻重试；kqueue 报错时
        // kevent 会立即返回，形成系统调用级忙循环，栈正好停在那一行。
        lerror("netpoller_loop exit rv=%d errno=%d\n", rv, errno);

        // 不能用 poll/usleep/nanosleep 退避：iohook.c 里三者都被 hook，
        // 会触发 fiber 让出逻辑。用 libevent 自己的一次性 1ms timer。
        struct timeval back = {0, 1000};
        struct event* retry = evtimer_new(np->loop, netpoller_heartbeat_cb, np);
        if (retry == nilptr) return;
        evtimer_add(retry, &back);
        int brv = event_base_loop(np->loop, 0);
        event_free(retry);
        if (brv != 0) return;
    }
    assert(1==2);
}

typedef struct evdata {
    npreg_hdr np;   // 首成员：无锁登记状态机（见 datstu.c）
    int evtyp;
    void* data; // fiber*
    int grid;
    int mcid;
    int ytype;
    int64_t fd; // fd or ns or hostname
    void** out; //
    int *errcode;
    struct timeval tv;
    struct event* evt;
    crn_refcnt refs; // event 引用 + nphead 引用，唯一销毁点是 dec 到 0
} evdata;

static void atstgc_finalizer_fn(evdata* obj, void* cbdata) {
    linfo("finilize obj %p, %p\n", obj, cbdata);
}
// TODO seems coronagc has some problem?
// 难道说可能是libevent也开了自己的线程？无
// switch to manual calloc can fix the problem: because GC_malloc return the same addr
// 发现 evdata 的finalize早于真正需要释放它的时间？而在 netpoller_readfd()中加一个log顺序就变了？
// 难道是fiber yield之后，认为没用了被GC？应该怎么测试呢？
evdata* evdata_new(int evtyp, void* data) {
    assert(evtyp >= 0);

    netpoller* np = gnpl__;
    // evdata* d = crn_raw_malloc(sizeof(evdata));
    evdata* d = crn_gc_malloc(sizeof(evdata));
    d->evtyp = evtyp;
    d->data = data;
    crn_ref_init(&d->refs); // nphead 引用
    // GC_register_finalizer(d, atstgc_finalizer_fn, nilptr, nilptr, nilptr);
    return d;
}
void evdata_free(evdata* d) {
    CRN_REF_CHECK(cxatomic_getu32(&d->refs.value) == 0);
    CRN_REF_CHECK(d->evt == nilptr);
    // crn_raw_free(d);
    // 该 evdata 可能仍被并发回调/drain 触碰（npstate 读改写）。恢复显式
    // 回收；回归若出现 loop 线程写已复用内存，说明 npreg 归属仍有缺口，
    // 修归属而不是再注释掉。
    crn_gc_free(d);
}

// 每个释放点一个独立 noinline 函数：崩溃/断点时调用栈带出释放来源；
// 尾部空 asm 阻止尾调用优化消去来源帧。
#define EV_DATA_FREE_FN(name) \
    static __attribute__((noinline)) void name(evdata* d) { \
        evdata_free(d); \
        __asm__ __volatile__("" : : "r"(d) : "memory"); \
    }
EV_DATA_FREE_FN(evdata_free_drain)
EV_DATA_FREE_FN(evdata_free_drain_tail)
EV_DATA_FREE_FN(evdata_free_evwatcher_cb)
EV_DATA_FREE_FN(evdata_free_readfd_add_err)
EV_DATA_FREE_FN(evdata_free_writefd_add_err)
EV_DATA_FREE_FN(evdata_free_timer_add_err)
EV_DATA_FREE_FN(evdata_free_dns_claim0)
EV_DATA_FREE_FN(evdata_free_dns_grgone)
EV_DATA_FREE_FN(evdata_free_dns_done)
EV_DATA_FREE_FN(evdata_free_finalize_cb)
#undef EV_DATA_FREE_FN

// drain 用：先 event_free（同步从 base 摘除，之后该事件不会再触发），
// 再释放 evdata。DONE 条目的 evt 已被回调清空，只回收 evdata。
// event_free_finalize 的回调：在 loop 线程、该 event 不再运行后执行。
// arg 是 event_new 时挂的 evdata*；归还 event 引用，最后一个引用负责释放 evdata。
static void np_ev_finalize_cb(struct event *evt, void *arg) {
    evdata* d = (evdata*)arg;
    (void)evt;
    d->evt = nilptr;
    if (crn_ref_dec(&d->refs)) { evdata_free_finalize_cb(d); }
}
static void np_ev_free_evdata(void* vd) {
    evdata* d = (evdata*)vd;
    int st = cxatomic_getint(&d->np.npstate);
    // DNS 的 event 引用由回调归还（cancel 之后回调仍会运行），这里只处理 I/O/timer。
    if (st == NPREG_DRAINING && d->evtyp != EV_DNS_RESOLV) {
        if (d->evt != nilptr) {
            struct event *evt = d->evt;
            // 先归还 nphead 引用（2→1），再排 finalize：
            // 否则 loop 线程的 finalize cb 可能先 dec（2→1），这里再 dec 命中 last 触发 abort。
            bool last = crn_ref_dec(&d->refs);
            CRN_REF_CHECK(!last);
            if (event_free_finalize(0, evt, np_ev_finalize_cb) == 0) {
                return;
            }
            event_free(evt);
            d->evt = nilptr;
            if (crn_ref_dec(&d->refs)) { evdata_free_drain_tail(d); }
            return;
        }
        if (crn_ref_dec(&d->refs)) { evdata_free_drain(d); return; }
    }
    if (crn_ref_dec(&d->refs)) { evdata_free_drain_tail(d); }
}
// 取消该 fiber 的全部未决事件：crn_fiber_destroy（兜底）与 __poll/
// __select 唤醒后的兄弟清理（iohook.c）调用。无锁：见 datstu.c 线程纪律。
void netpoller_cancelfiber(fiber* gr) {
    crn_npreg_drain(gr, np_ev_free_evdata);
}
// 常驻 fiber 的周期回收：回调已把 evt 释放并置 d->evt=nilptr、标记 DONE，
// 这里只摘 DONE 条目释放 evdata。REGD/CLAIMED 原样留链，绝不 event_free
// 尚未触发的事件（那会取消 pending 的 sleep/fd 唤醒）。
void netpoller_reapdone(fiber* gr) {
    crn_npreg_drain_done(gr, np_ev_free_evdata);
}

extern void crn_procer_resume_one(void* cbdata, int ytype, int grid, int mcid);

// common version callback, support ev_io, ev_timer
static
void netpoller_evwatcher_cb(evutil_socket_t fd, short events, void* arg) {
    evdata* d = (evdata*)arg;
    // 先认领（无锁状态机）：0=并发 drain 已接管，什么都不碰立即返回；
    // 2=fiber 正在销毁，收尾但不唤醒
    int nprv = crn_npreg_claim(d);
    if (nprv == 0) { return; }
    assert(d != 0);
    void* dd = d->data;
    int ytype = d->ytype;
    int grid = d->grid;
    int mcid = d->mcid;
    struct event* evt = d->evt;
    fiber *gr = dd;

    switch (d->evtyp) {
    case EV_TIMER:
        evtimer_del(d->evt);
        // linfo("evwoke ev=%d fd=%d(%d) ytype=%d=%s %p grid=%d, mcid=%d d=%p\n", events, fd, fd, ytype, yield_type_name(ytype), dd, gr->id, gr->mcid, d);
        break;
    case EV_IO:
        event_del(d->evt);
        break;
    default:
        linfo("wtf fd=%" PRId64 " %d %d\n", (int64_t)fd, d->evtyp, d->ytype);
        assert(1==2);
    }

    // linfo("before release d=%p\n", d);
    if (d->evtyp == EV_TIMER && fd != -1) {
        linfo("evwoke ev=%d fd=%" PRId64 "(%" PRId64 ") ytype=%d=%s %p grid=%d, mcid=%d d=%p\n",
              events, (int64_t)fd, (int64_t)fd, ytype, yield_type_name(ytype), dd, gr->id, gr->mcid, d);
        assert(fd == -1);
    }
    // if event_del then event_free, it crash
    // if direct event_free, it ok.
    // because non-persist event already run event_del by loop itself
    event_free(evt);
    d->evt = nilptr;   // drain 的 free_fn 据此跳过二次释放
    if (nprv == 1) {
        crn_procer_resume_one(dd, ytype, grid, mcid);
    }
    // evdata 不在此释放（无锁纪律：只有该 fiber 的 machine 线程释放它）。
    // 标记 DONE，留给下一次 drain；fiber 已销毁则弃置给 GC 回收。
    crn_npreg_done(d);
    if (crn_ref_dec(&d->refs)) { evdata_free_evwatcher_cb(d); }
}

extern void crn_pre_gclock_proc(const char* funcname);
extern void crn_post_gclock_proc(const char* funcname);

static
void netpoller_readfd(evutil_socket_t fd, int ytype, fiber* gr) {
    netpoller* np = gnpl__;
    evdata* d = evdata_new(EV_IO, gr);
    d->grid = gr->id;
    d->mcid = gr->mcid;
    d->ytype = ytype;
    d->fd = fd;
    d->tv.tv_sec = 3;
    d->tv.tv_usec = 456000;

    struct event* evt = event_new(np->loop, fd, EV_READ|EV_CLOSED|EV_FINALIZE, netpoller_evwatcher_cb, d);
    d->evt = evt;
    // 登记必须先于武装(event_add)：零/纳秒级事件可能在 add 返回前就被
    // netpoller 线程触发，回调 claim 不到登记会静默丢唤醒
    crn_ref_inc(&d->refs); // event 引用：必须在武装前建立
    crn_npreg_add(gr, d);
    crn_pre_gclock_proc(__func__);
    int rv = event_add(evt, &d->tv);
    crn_post_gclock_proc(__func__);
    if (rv != 0) {
        // [warn] Epoll ADD(8193) on fd 18 failed. Old events were 0; read change was 1 (add); write change was 0 (none); close change was 1 (add): Bad file descriptor
        crn_npreg_undo(gr, d); // 撤销登记（弹出链头）
        lwarn("add error %d %" PRId64 " %d\n", rv, (int64_t)fd, gr->id);
        event_free(evt);
        evdata_free_readfd_add_err(d);
        // assert(rv == 0);
        return;
    }

    if (d != nilptr) {
        linfo("event_add d=%p fd=%" PRId64 " ytype=%d rv=%d\n", d, (int64_t)fd, ytype, rv);
    }
}

// why hang forever when send?
// yield fd=13, ytype=10, mcid=5, grid=5
static
void netpoller_writefd(evutil_socket_t fd, int ytype, fiber* gr) {
    netpoller* np = gnpl__;
    evdata* d = evdata_new(EV_IO, gr);
    d->grid = gr->id;
    d->mcid = gr->mcid;
    d->ytype = ytype;
    d->fd = fd;
    d->tv.tv_sec = 3;
    d->tv.tv_usec = 456000;

    struct event* evt = event_new(np->loop, fd, EV_WRITE|EV_CLOSED|EV_FINALIZE, netpoller_evwatcher_cb, d);
    d->evt = evt;
    // 登记必须先于武装：见 netpoller_readfd 同注
    crn_ref_inc(&d->refs); // event 引用：必须在武装前建立
    crn_npreg_add(gr, d);
    crn_pre_gclock_proc(__func__);
    int rv = event_add(evt, &d->tv);
    crn_post_gclock_proc(__func__);
    if (rv != 0) {
        crn_npreg_undo(gr, d); // 撤销登记（弹出链头）
        lwarn("add error %d %" PRId64 " %d\n", rv, (int64_t)fd, gr->id);
        event_free(evt);
        evdata_free_writefd_add_err(d);
        // assert(rv == 0);
        return;
    }

    // linfo("evwrite add d=%p %ld\n", d, fd);
}

static
void netpoller_timer(int64_t ns, int ytype, fiber* gr) {
    netpoller* np = gnpl__;

    evdata* d = evdata_new(EV_TIMER, gr);
    d->grid = gr->id;
    d->mcid = gr->mcid;
    d->ytype = ytype;
    d->fd = ns;
    d->tv.tv_sec = ns/1000000000;
    d->tv.tv_usec = ns/1000 % 1000000;

    struct event* tmer = event_new(np->loop, -1, EV_FINALIZE, netpoller_evwatcher_cb, d);
    // struct event* tmer = event_new(np->loop, -1, 0, netpoller_evwatcher_cb, d);
    d->evt = tmer;
    // 登记必须先于武装：零纳秒定时器（sleep(0)/crn_sched 等）可能在
    // evtimer_add 返回前就被 netpoller 线程触发，claim 不到=丢唤醒
    crn_ref_inc(&d->refs); // event 引用：必须在武装前建立
    crn_npreg_add(gr, d);
    crn_pre_gclock_proc(__func__);
    int rv = evtimer_add(tmer, &d->tv);
    crn_post_gclock_proc(__func__);
    if (rv != 0) {
        crn_npreg_undo(gr, d); // 撤销登记（弹出链头）
        lwarn("add error %d %" PRId64 " %d\n", rv, ns, gr->id);
        event_free(tmer);
        evdata_free_timer_add_err(d);
        // assert(rv == 0);
        return;
    }

    // linfo("timer add d=%p %ld ytype=%d=%s sec=%d, usec=%d\n", d, ns, ytype, yield_type_name(ytype), d->tv.tv_sec, d->tv.tv_usec);
}

static struct addrinfo* netpoller_dump_addrinfo(struct evutil_addrinfo* addr) {
    struct addrinfo *resout = nilptr;
    struct evutil_addrinfo *ai;
    for (ai = addr; ai; ai = ai->ai_next) {
        char buf[128] = {0};
        const char *s = NULL;
        if (ai->ai_family == AF_INET && ai->ai_addr != NULL) {
            struct sockaddr_in *sin = (struct sockaddr_in *)ai->ai_addr;
            s = evutil_inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf));
        } else if (ai->ai_family == AF_INET6 && ai->ai_addr != NULL) {
            struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)ai->ai_addr;
            s = evutil_inet_ntop(AF_INET6, &sin6->sin6_addr, buf, sizeof(buf));
        }
        if (s == NULL) {
            break;
        }
        // linfo("-> %s\n", s);

        struct addrinfo* tai = crn_raw_malloc(sizeof(struct addrinfo));
        if (tai == nilptr) {
            break;
        }
        tai->ai_flags = ai->ai_flags;
        tai->ai_family = ai->ai_family;
        tai->ai_socktype = ai->ai_socktype;
        tai->ai_protocol = ai->ai_protocol;
        tai->ai_addrlen = ai->ai_addrlen;
        tai->ai_addr = nilptr;
        /*
         * 必须按 ai_addrlen 分配/拷贝：IPv6 是 28 字节（sockaddr_in6），
         * sizeof(struct sockaddr) 只有 16。旧代码只拷 16 字节，导致
         * sin6_addr 偏移 8 之后的高 8 字节被清零（地址被破坏），
         * 同时调用方读 sockaddr_in6 时越界。
         */
        if (ai->ai_addr != NULL && ai->ai_addrlen > 0) {
            tai->ai_addr = crn_raw_malloc((size_t)ai->ai_addrlen);
            if (tai->ai_addr == nilptr) {
                crn_raw_free(tai);
                break;
            }
            memcpy(tai->ai_addr, ai->ai_addr, (size_t)ai->ai_addrlen);
        }
        tai->ai_canonname = ai->ai_canonname == nilptr ? nilptr : strdup(ai->ai_canonname);
        tai->ai_next = resout;
        resout = tai;
    }
    return resout;
}
extern bool crn_procer_resume_prechk(void* gr_, int ytype, int grid, int mcid);
static
void evdns_resolv_cbproc(int errcode, struct evutil_addrinfo *addr, void *ptr)
{
    evdata* d = (evdata*)ptr;
    // 同 netpoller_evwatcher_cb：先认领（0=drain 已接管即返回，2=销毁中不唤醒）
    int nprv = crn_npreg_claim(d);
    if (nprv == 0) {
        // DNS 的 event 引用由本回调归还（cancel 之后回调仍会运行）
        if (crn_ref_dec(&d->refs)) { evdata_free_dns_claim0(d); }
        return;
    }
    fiber* gr = (fiber*)d->data;
    void* dd = d->data;
    int ytype = d->ytype;
    int grid = d->grid;
    int mcid = d->mcid;
    int* ioerrcode = d->errcode;

    const char *name = (const char*)d->fd;
    struct addrinfo *resout = nilptr;
    struct addrinfo **resout2 = (struct addrinfo**)d->out;
    if (errcode != 0) {
        assert(addr == nilptr);
        linfo("%s -> %s\n", evutil_gai_strerror(errcode), name);
    } else {
        if (addr->ai_canonname) {
            // linfo(" [%s]\n", addr->ai_canonname);
        }
        resout = netpoller_dump_addrinfo(addr);
        evutil_freeaddrinfo(addr);
    }
    // evdata 不在此释放（无锁纪律）：标记 DONE 留给 drain

    //crn_post_gclock_proc(__func__);
    if (nprv == 2 || crn_procer_resume_prechk(dd,ytype,grid,mcid) == false) {
        lwarn("oops, seems gr gone %d\n", grid);
        if (resout != nilptr) { freeaddrinfo(resout); }
        crn_npreg_done(d);
        if (crn_ref_dec(&d->refs)) { evdata_free_dns_grgone(d); }
        return;
    }
    // void* chkderef = *resout2; // FIXME deref crash
    *resout2 = resout;
    *ioerrcode = errcode;
    // linfo("resolved resume %d\n", grid);
    crn_npreg_done(d);
    crn_procer_resume_one(dd, ytype, grid, mcid);
    if (crn_ref_dec(&d->refs)) { evdata_free_dns_done(d); }
}

// addr call free
void* netpoller_dnsresolv(const char* hostname, int ytype, fiber* gr, struct addrinfo** addr, int *errcode) {
    netpoller* np = gnpl__;
    //crn_pre_gclock_proc(__func__);

    void* chkderef = *addr;
    evdata* d = evdata_new(EV_DNS_RESOLV, gr);
    d->grid = gr->id;
    d->mcid = gr->mcid;
    d->ytype = ytype;
    d->fd = (intptr_t)hostname; assert(sizeof(intptr_t)==sizeof(char*));
    d->out = (void**)addr;
    d->errcode = errcode;

    struct evutil_addrinfo hints;
    struct evdns_getaddrinfo_request *req;
    // struct user_data *user_data;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_flags = EVUTIL_AI_CANONNAME;
    /* Unless we specify a socktype, we'll get at least two entries for
     * each address: one for TCP and one for UDP. That's not what we
     * want. */
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    // 登记要先于 evdns_getaddrinfo：后者可能同步内联回调（req==NULL 时），
    // 内联回调会立即 claim+释放，登记在后会把已释放指针留在表里
    crn_npreg_add(gr, d);
    crn_ref_inc(&d->refs); // request 引用：evdns 可能同步回调

    crn_pre_gclock_proc(__func__);
    req = evdns_getaddrinfo(np->dnsbase, hostname, NULL /* no service name given */,
                            &hints, evdns_resolv_cbproc, d);
    crn_post_gclock_proc(__func__);

    if (req == NULL) {
        // call cb then return, so result exist now
        linfo("    [request for %s returned immediately] %d\n", hostname, *errcode);
    }

    // linfo("dnsrv add d=%p %ld\n", d, hostname);
    return req; // caller dont need free req
}

// when ytype is SLEEP/USLEEP/NANOSLEEP, fd is the nanoseconds
void netpoller_yieldfd(int64_t fd, int ytype, fiber* gr) {
    if (ytype >= YIELD_TYPE_MAX) {
        lwarn("wtt %d %" PRId64 " %d\n", ytype, (int64_t)fd, gr->id);
    }
    assert(ytype > YIELD_TYPE_NONE);
    assert(ytype < YIELD_TYPE_MAX);

    struct timeval tv = {0, 123};
    switch (ytype) {
    case YIELD_TYPE_SLEEP: case YIELD_TYPE_MSLEEP:
    case YIELD_TYPE_USLEEP: case YIELD_TYPE_NANOSLEEP:
    case YIELD_TYPE_TICK_WAKE:
        // event_base_loopbreak(gnpl__->loop);
        // event_base_loopexit(gnpl__->loop, &tv);
        break;
    }
    // linfo("fd=%ld, ytype=%d\n", fd, ytype);

    int64_t ns = 0;
    switch (ytype) {
    case YIELD_TYPE_SLEEP:
        ns = fd*1000000000;
        netpoller_timer(ns, ytype, gr);
        break;
    case YIELD_TYPE_MSLEEP:
        ns = fd*1000000;
        netpoller_timer(ns, ytype, gr);
        break;
    case YIELD_TYPE_USLEEP:
        ns = fd*1000;
        netpoller_timer(ns, ytype, gr);
        break;
    case YIELD_TYPE_NANOSLEEP:
        ns = fd;
        netpoller_timer(ns, ytype, gr);
        break;
    case YIELD_TYPE_TICK_WAKE:
        ns = fd;
        netpoller_timer(ns, ytype, gr);
        break;
    case YIELD_TYPE_CHAN_SEND:
        assert(1==2);// cannot process this type
        netpoller_timer(1000, ytype, gr);
        break;
    case YIELD_TYPE_CHAN_RECV:
        assert(1==2);// cannot process this type
        netpoller_timer(1000, ytype, gr);
        break;
    case YIELD_TYPE_CONNECT: case YIELD_TYPE_WRITE: case YIELD_TYPE_WRITEV:
    case YIELD_TYPE_SEND: case YIELD_TYPE_SENDTO: case YIELD_TYPE_SENDMSG:
        netpoller_writefd((evutil_socket_t)fd, ytype, gr);
        break;
    // case YIELD_TYPE_READ: case YIELD_TYPE_READV:
    // case YIELD_TYPE_RECV: case YIELD_TYPE_RECVFROM: case YIELD_TYPE_RECVMSG:
    case YIELD_TYPE_GETADDRINFO:
    //    netpoller_dnsresolv((char*)fd, ytype, gr);
        break;
    case YIELD_TYPE_LOCK:
        // mutex parking: no fd to register, crn_mutex_unlock resumes us
        // (fd is -1 here, default branch would assert)
        break;
    default:
        // linfo("add reader fd=%d ytype=%d=%s\n", fd, ytype, yield_type_name(ytype));
        assert(fd >= 0);
        netpoller_readfd((evutil_socket_t)fd, ytype, gr);
        break;
    }

}
