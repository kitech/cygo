
#include "cxatomic.h"
#include "corona_util.h"
#include "coronagc.h"
#include "futex.h"

#include <time.h>
#include <stddef.h>
#include <gc/gc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#if !defined(_WIN32)
# include <sys/mman.h>
#else
# include <malloc.h>   // _aligned_malloc（libcmalloc 死分支也要能编译）
#endif
#if !defined(_WIN32)
# include <sys/ucontext.h>
#endif
#include <unistd.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include <signal.h>
#include <sched.h>
#if !defined(_WIN32)
# include <sigsegv.h>
#endif
#include <fcntl.h>

// #include <private/pthread_support.h>
#include <coro.h>
//#include <collectc/hashtable.h>
//#include <collectc/array.h>
#include <collect_cds.h>

#include "datstu.h"
#include "yieldtypes.h"

#include <corona.h>
#include <coronapriv.h>
#include "crnpub.h"

// gcsp_corrector.c 在本文件末尾（crn_init_intern 前）被 include，
// 其内定义的 crn_sp_cache_self() 需在此前向声明。各 machine 线程入口在
// 正常上下文调用它缓存栈边界，避免 GC 停世界的回调里再调用
// pthread_getattr_np（原因见 gcsp_corrector.c 的注释）。
static void crn_sp_cache_self();
static void crn_fault_detect_init(void);
static void crn_fault_detect_verify(void);
static void crn_fault_altstack_install(void);

// 初始可用 8K；最大可用 2M；总 VA = MAX + 2 页
#define CRN_INIT_STACK_SIZE (2048*1024)
#define CRN_MAX_STACK_SIZE  (4*1024*1024)
// 每次 grow 至少下移这么多：给 GC signal frame（~4KB）和
// BDWGC GC_clear_stack（~16KB）留出余量。实际值按页向上取整。
#define CRN_STACK_GROW_STEP (32*1024)
#if defined(_WIN32)
// guard 下方保持已提交的 runway，供异常分发 + VEH 使用
// （Linux 用 sigaltstack；Windows 没有 per-fiber altstack）。
#define CRN_WIN_RUNWAY (64*1024)
#endif
#if !defined(_WIN32)
// 64K, stack overflow altstk（SIGSTKSZ 在部分 libc 非编译期常量）
static __thread char crn_sigso_altstack[64*1024];
#endif

typedef struct yieldinfo {
    bool seted;
    bool ismulti;
    int ytype;
    int64_t fd;
    int nfds;
    int64_t fds[19];
    int ytypes[19];
    // fiber* curgr;
} yieldinfo;
typedef struct machine {
    int id; // mcid
    crnqueue* ngrs; // fiber*  新任务，未分配栈
    crnmap* grs;  // # grid => fiber*
    fiber* curgr;   // 当前在执行的, 这好像得用栈结构吗？(应该不需要，fibers之间是并列关系)
    // 需要执行的队列，runnable状态的。在新fiber，恢复fiber时加到该队列
    crnunique* runq; // grid
    pmutex_t pkmu; // pack lock
    pcond_t pkcd;
    int parking;
    int64_t wake_epoch; // 唤醒代数：signal 前自增，park 前快照比较用
    int switching;
    int sw_begin; // 诊断：crn_switch_begin 成功计数
    int sw_end;   // 诊断：crn_switch_end 计数
    int sw_site;  // 诊断：最近一次 begin 的调用点（1=sched,2=forward,3=suspend）
    int tid;      // 诊断：crn_gettid()，用于 /proc 采样线程状态
    int sw_rf;    // 诊断：本次 run_one 是否 first-run
    int wantgclock; // deprecated, should global value, not machine scope
    yieldinfo yinfo;
    struct GC_stack_base stksb;
    void* stk_lo;    // pthread 栈低地址（GC 停在 altstack 时显式扫描用）
    size_t stk_size; // pthread 栈大小
    void* gchandle;
    void* savefrm;
    pthread_t thr;
    void* sig_regi_ticket;
    coro_context coctx0;
    char reserved[999]; // seems upper coctx0 overflowed heere
} machine;

typedef struct corona {
    int gridno; // fiber id generate
    crnmap* inuseids; // in use fiber ids, grid => nilptr
    crnmap* mths; // thno => pthread_t*
    crnmap* mchs; // thno => machine*
    bool inited;
    pmutex_t initmu;
    pcond_t initcd;
    int stopworld; // deprecated
    coro_context coctx0;
    coro_context maincoctx;

#if !defined(_WIN32)
    sigsegv_dispatcher sigdpt;
#endif
    netpoller* np;
    rtsettings* rtsets;
    crn_inner_stats instats;
} corona;


///
extern void corowp_set_main_ctx(coro_context* ctx);
extern void corowp_create(coro_context *ctx, coro_func coro, void *arg, void *sptr,  size_t ssze);
extern void corowp_transfer(coro_context *prev, coro_context *next);
extern void corowp_destroy (coro_context *ctx);
extern void* corowp_mu_addr(void);
extern int corowp_stack_alloc (coro_stack *stack, unsigned int size);
extern void corowp_stack_free(coro_stack* stack);

static corona* gnr__ = 0;
static void(*crn_thread_createcb)(void* arg) = 0;
void crn_set_inited(corona* nr, bool v);

// 前置声明一些函数
machine* crn_machine_get(int id);
fiber* crn_machine_grget(machine* mc, int id);
void crn_machine_grfree(machine* mc, int id);
void crn_machine_signal(machine* mc);
void crn_machine_grtorunq(machine* mc, int id);

static int crn_nxtid(corona* nr) {
    while(true) {
        int id = cxatomic_addint(&nr->gridno, 1);
        if (id <= 0) {
            lwarn("gridno overflow %d\n", id);
            cxatomic_casint(&nr->gridno, id, 0);
            continue;
        }
        // register the id atomically; on collision try the next one.
        // this makes fiber ids never reused while in use, so stale
        // netpoller/chan pointers holding (grid,mcid) can never match
        // a new fiber (M7 fix, part 1)
        if (!crnmap_add_ifabsent(nr->inuseids, (uintptr_t)id, (void*)(uintptr_t)1)) {
            continue;
        }
        return id;
    }
    assert(1==2);
}

#if !defined(_WIN32)
static void crn_global_so_handler(int emergency, stackoverflow_context_t scp) {
    lerror("glob so: emergency %d, scp %p\n", emergency, scp);
    // 从 stack overflow handler 返回=恢复执行=原指令立即再溢出，只能终止
    _exit(70);
}
#endif

static int is__stack_chk_fail = 0;
// -fstack-protector __stack_chk_fail first catched
// -fno-stack-protector
// default output
// *** stack smashing detected ***: terminated
// do nothing, then SIGSEGV
void __attribute__((noreturn)) __stack_chk_fail() {
    is__stack_chk_fail = 1;
    fiber* gr = crn_fiber_getcur();
    lerror("stack so: __stack_chk_fail %p grid %d mcid %d\n", pthread_self(), gr?gr->id:-1, gr?gr->mcid:-1);
#if !defined(_WIN32)
    void* stklo = 0; size_t stksz = 0;
    thread_getstack(pthread_self(), &stklo, &stksz);
    ucontext_t ctx = {0};
    ctx.uc_stack.ss_size = stksz;
    ctx.uc_stack.ss_sp = stklo;
    sigaddset(&ctx.uc_sigmask, SIGABRT);
    // crn_global_so_handler(0, &ctx);    
#endif
    assert(0);
    abort();
}

#if !defined(_WIN32)
static int crn_global_fault_handler(void* fault_address, int serious) {
    lerror("glob fault: addr %p, serious %d, is__stack_chk_fail %d, thr %p\n", fault_address, serious, is__stack_chk_fail, pthread_self());
    corona* nr = gnr__;

    if (is__stack_chk_fail && fault_address==NULL) {
        void* stklo = 0; size_t stksz = 0;
        thread_getstack(pthread_self(), &stklo, &stksz);
        fault_address = stklo+stksz/3;
        // linfo("thstk %p %lu\n", stklo, stksz);
    }

    int rv = sigsegv_dispatch(&nr->sigdpt, fault_address);
    linfo("glob sig dispatch: rv=%d\n", rv);

    // where to go ???
    if (is__stack_chk_fail) is__stack_chk_fail=0;
    // rv = sigsegv_leave_handler(0, 0, 0, 0);
    // int rv = sigsegv_leave_handler(void (*continuation)(void *, void *, void *), void *cont_arg1, void *cont_arg2, void *cont_arg3);
    // sigsegv_handler_t 契约：非零=已处理(恢复执行)，0=拒接(libsigsegv 走默认
    // 终止)。旧链尾调 sigsegv_leave_handler(0,0,0,0)：libsigsegv>=2.6 的该函
    // 数第一参数是 continuation 函数指针，传 NULL 等于跳到地址 0。
    return rv;
}
#endif

// Go Stack Design Proposal
// * The current implementation supports stack shrinking (when less than 1/4 of the stack is used). I guess we can shrink stack with MADV_DONTNEED. * Stack

// guard fault 时把 guard 下移并提交 [fault_page, guard+P)；
// 成功返回 1（fault 指令可重试），失败返回 0（真溢出）。
static int crn_stack_try_grow(fiber* gr, void* fault_addr) {
    uintptr_t base = (uintptr_t)gr->stkptr;
    size_t P = gr->guardsize;
    uintptr_t top = base + gr->stksz;
    uintptr_t lo = base + P; // handle 顶部
    uintptr_t g = base + gr->guard_off;
    uintptr_t a = (uintptr_t)fault_addr;

    if (a < lo || a >= top) return 0;   // handle/越界
#if defined(_WIN32)
    if (a < g) return 0;                // 已越过 runway，真溢出
#endif
    if (a >= g + P) return 0;           // 不在 reserve/guard
    // 一次多提交一段：新 guard 与当前 SP 之间留足空间，保证内核给 GC
    // suspend/restart 建 signal frame（~4KB）以及 BDWGC GC_clear_stack
    // 向下清 ~16KB 时不会再次踩进 guard。只提交 1 页会在 guard 附近
    // 建 frame 失败，内核 force_sig(SIGSEGV, SI_KERNEL, addr=0)。
    uintptr_t pg = (a / P) * P;
    // 32K 在 4K/16K 页上天然对齐；其他页大小按页向上取整兜底。
    size_t step = ((CRN_STACK_GROW_STEP + P - 1) / P) * P;
#if defined(_WIN32)
    uintptr_t min_g = lo + CRN_WIN_RUNWAY;
    if (g <= min_g) return 0;          // runway 都放不下，真溢出
    uintptr_t newg = (pg > min_g + step) ? pg - step : min_g;
    if (newg < min_g) newg = min_g;
    if (newg >= g) return 0;            // reserve 用完，真溢出
    {
        uintptr_t rlo = newg - CRN_WIN_RUNWAY;
        if (crn_valloc_commit((void*)rlo, (size_t)(g + P - rlo)) != 0) return 0;
        if (crn_valloc_guard((void*)newg, P) != 0) return 0;
    }
#else
    uintptr_t newg = (pg > lo + step) ? pg - step : lo;
    if (newg < lo) newg = lo;
    if (newg >= g) return 0;            // reserve 用完，真溢出
    if (crn_valloc_commit((void*)(newg + P), (size_t)(g - newg)) != 0) return 0;
#endif
    gr->guard_off = newg - base;
    int used = (int)(top - (newg + P));
    cxatomic_setint((int*)&gr->used_stksz, used);
    if (used > gr->stack_max_used_size) gr->stack_max_used_size = used;
    cxatomic_addint(&gr->stack_grow_count, 1);

    char buf[192];
    int n = snprintf(buf, sizeof(buf),
        "crn stack grow: grid=%d mcid=%d fault=%p guard=%p->%p used=%d size=%zu page=%zu reserve=%zu max=%d grow=%d shrink=%d\n",
        gr->id, gr->mcid, (void*)a, (void*)g, (void*)newg,
        used, gr->stksz, P, (size_t)(newg - lo),
        gr->stack_max_used_size, gr->stack_grow_count, gr->stack_shrink_count);
    if (n > 0) {
        size_t len = (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf)-1);
        crn_write_stderr(buf, len);
    }
    return 1;
}

// yield 时如果 committed 远大于实际用量，把 guard 上移并释放物理页。
static int crn_stack_try_shrink(fiber* gr, int used) {
    size_t P = gr->guardsize;
    uintptr_t base = (uintptr_t)gr->stkptr;
    uintptr_t top = base + gr->stksz;
    uintptr_t g = base + gr->guard_off;
    size_t committed = (size_t)(top - (g + P));

    int peak = gr->stack_max_used_size;
    // 至少保留初始可用区，不再用 4 倍阈值
    if (committed < (size_t)CRN_INIT_STACK_SIZE) return 0;
    if ((size_t)used >= committed / 4) return 0;

    size_t target = committed / 2;
    if (target < CRN_INIT_STACK_SIZE) target = CRN_INIT_STACK_SIZE;
    // 不缩到历史峰值的一半以下：反复深递归的 fiber（s17）否则会被
    // 每次 GC 继续对半缩，缩到很小后马上又 grow，抖动且易踩 guard。
    if (peak > 0 && target < (size_t)peak / 2) target = (size_t)peak / 2;
    // 与 grow 保持同样的安全余量：新 guard 上方至少留 32K，
    // 覆盖 yield 后保存上下文、GC_clear_stack 和 signal frame。
    size_t need = (size_t)used + CRN_STACK_GROW_STEP;
    if (target < need) target = need;
    target = ((target + P - 1) / P) * P;
    if (target >= committed) return 0;
    // 小步不缩，避免抖动
    if (committed - target < P) return 0;

    uintptr_t newg = top - target - P;
    if (newg <= g) return 0;

#if defined(_WIN32)
    {
        uintptr_t lo = base + P;
        uintptr_t rlo = (newg > lo + CRN_WIN_RUNWAY) ? newg - CRN_WIN_RUNWAY : lo;
        // 旧 guard 是 PAGE_GUARD，直接 MEM_DECOMMIT 可能失败；先清 guard
        if (crn_valloc_unguard((void*)g, P) != 0) return 0;
        if (rlo > g && crn_valloc_decommit((void*)g, (size_t)(rlo - g)) != 0) return 0;
        if (rlo < newg && crn_valloc_commit((void*)rlo, (size_t)(newg - rlo)) != 0) return 0;
        if (crn_valloc_guard((void*)newg, P) != 0) return 0;
    }
#else
    if (crn_valloc_decommit((void*)g, (size_t)(newg + P - g)) != 0) return 0;
#endif

    gr->guard_off = newg - base;
    // 记录新的可用区大小（而非当前用量）：yield 返回后协程保存上下文会用到
    // 更深的栈帧，GC 若按 used 只扫一段会漏根；扫满保留区是安全的。
    cxatomic_setint((int*)&gr->used_stksz, (int)target);
    cxatomic_addint(&gr->stack_shrink_count, 1);

    // 本函数现在从 GC stop-world 调用，不能走 linfo（可能拿锁/分配）；
    // 与 crn_stack_try_grow 一样用 snprintf + write(2)。
    char buf[192];
    int n = snprintf(buf, sizeof(buf),
        "crn stack shrink: grid=%d mcid=%d guard=%p->%p committed=%zu->%zu used=%d max=%d size=%zu page=%zu shrink=%d\n",
        gr->id, gr->mcid, (void*)g, (void*)newg,
        committed, target, used, gr->stack_max_used_size,
        gr->stksz, P, gr->stack_shrink_count);
    if (n > 0) {
        size_t len = (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf)-1);
        crn_write_stderr(buf, len);
    }
    return 1;
}

// user_arg should be Fiber*
static int crn_fiber_fault_handler(void* fault_address, void* user_arg) {
    lerror("fiber fault: addr %p, arg %p\n", fault_address, user_arg);
    corona* nr = gnr__;
    fiber* gr = user_arg;

    crn_is_ptr_onstack(fault_address, gr->stkptr, gr->stksz, 1);
    int inprot = crn_is_ptr_onstack(fault_address,
                                    (char*)gr->stkptr + gr->guard_off,
                                    gr->guardsize, 1);
    int rv = 0;

#if !defined(_WIN32)
    if (0 && inprot) {
        void* savestk = malloc(gr->stksz);
        memcpy(savestk, gr->stkptr, gr->stksz);

        size_t stksz = gr->stksz*2;
        void* stkptr = gr->stkptr-gr->stksz;
        // signal 上下文里不能调 sysconf/getpagesize；guardsize 创建时已算好
        size_t pg = gr->guardsize;
        assert((size_t)stkptr % pg == 0);
        void* ptr = mmap(stkptr, stksz, PROT_WRITE|PROT_EXEC, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED, -1, 0);
        if(ptr==MAP_FAILED) lerror("mmap failed %d %s\n", errno, strerror(errno));
        assert(ptr!=MAP_FAILED);
        lwarn("gr %d stack growthed %p=?%p to %lu\n", gr->id, ptr, stkptr, stksz);

        rv = mprotect(gr->stkptr, pg, PROT_WRITE);
        assert(rv==0);
        ((char*)(gr->stkptr))[1000] = 99;
        // rv = munmap(gr->stkptr, gr->stksz);
        assert(rv==0);

        memset(ptr, 123, stksz);
        memcpy(ptr+gr->stksz, savestk, gr->stksz);
        free(savestk);
        rv = mprotect(ptr, pg, PROT_READ);
        assert(rv==0);

        gr->stkptr = stkptr;
        gr->stksz = stksz;
        return 1;
    }
#endif

    if (crn_stack_try_grow(gr, fault_address)) return 1;
    return 0;// todo return non zero for handler job done
}

static void crn_fiber_fault_setup(fiber* gr) {
    corona* nr = gnr__;
    // when setup, gr->mcid still not exist
    // machine* mc = crn_machine_get(gr->mcid);
    // assert(mc!=0);

    if (!nr->rtsets->use_libsigsegv) return ;
#if !defined(_WIN32)
    void* ticket = sigsegv_register(&nr->sigdpt, gr->stkptr, gr->stksz, crn_fiber_fault_handler, gr);
    gr->sig_regi_ticket = ticket;
    assert(ticket!=0);
#endif
}

// fiber internal API
static void fiber_finalizer(void* gr) {
    fiber* f = (fiber*)gr;
    linfo("fiber dtor %p %d\n", gr, f->id);
    assert(1==2);
}
fiber* crn_fiber_new(int id, coro_func fn, void* arg) {
    fiber* gr = (fiber*)crn_gc_malloc(sizeof(fiber));
    crn_set_finalizer(gr, fiber_finalizer);
    gr->id = id;
    gr->fnproc = fn;
    gr->arg = arg;
    gr->stack_grow_count = 0;
    gr->stack_shrink_count = 0;
    gr->stack_max_used_size = 0;
    gr->stack_cur_used_size = 0;
    // linfo("arg %p, fid %d \n", arg, id);
    extern HashTable* crnhashtable_new_uintptr();
    gr->specifics = crnhashtable_new_uintptr();
    return gr;
}
static void crn_fiber_setstate(fiber* gr, grstate state) {
    assert(sizeof(grstate) == sizeof(int));
    cxatomic_setint((int*)(&gr->state), (int)state);
}
static bool crn_fiber_setstate2(fiber* gr, grstate state, grstate oldst) {
    assert(sizeof(grstate) == sizeof(int));
    return cxatomic_casint((int*)(&gr->state), (int)oldst, (int)state);
}
static grstate crn_fiber_getstate(fiber* gr) {
    assert(sizeof(grstate) == sizeof(int));
    return cxatomic_getint((int*)(&gr->state));
}
// alloc stack and context
void crn_fiber_new2(fiber*gr, size_t stksz) {
    crn_fault_detect_verify();
    int usemmap = 1; // when usemmap, virtual alloc, stksz is will be modified
    int libcmalloc = 0;
    size_t guardsize = crn_pagesize();
    size_t meta = guardsize*2; // handle page + guard page
    size_t usable = stksz;     // 入参是初始可用区
    void *stkptr = nilptr;
    int rv = 0;

    // 初始可用区至少一页并按页向上取整：否则 guard_off 不是页的整数倍，
    // mprotect 传入非对齐地址会失败（Android 16K 页上 8K 初始栈即如此）。
    if (usable < guardsize) usable = guardsize;
    usable = ((usable + guardsize - 1) / guardsize) * guardsize;

    gr->guardsize = guardsize;
    gr->libcmalloc = libcmalloc;
    gr->usemmap = usemmap;
    // T = MAX + M；guard 初始位置由初始可用区反推
    assert(usable > 0 && usable <= CRN_MAX_STACK_SIZE);
    stksz = CRN_MAX_STACK_SIZE + meta;
    size_t guard_off = stksz - guardsize - usable;
    gr->guard_off = guard_off;

    if (libcmalloc) {
#if defined(_WIN32)
        stkptr = _aligned_malloc(stksz, guardsize);
        assert(stkptr != 0);
#else
        // stkptr = malloc(stksz);
        rv = posix_memalign(&stkptr, guardsize, stksz);
        assert(rv==0); assert(stkptr!=0);
        // rv = madvise(stkptr, guardsize, MADV_DONTNEED); assert(rv==0);
#endif
    } else if (usemmap) {
        // size_t virtsize = 4*1024*1024;
	// |MAP_STACK|MAP_GROWSDOWN seem's affect gc
        stkptr = crn_valloc_reserve(stksz);
        assert(stkptr!=nilptr);
        // rv = madvise(stkptr, guardsize, MADV_DONTNEED); assert(rv==0);
    }else{
        // corowp_stack_alloc(&gr->stack, stksz);
        stkptr = crn_gc_malloc_uncollectable(stksz);
        // int rv = GC_posix_memalign(&stkptr, guardsize, stksz);
        // assert(rv==0);
        // gr->stack.sptr = calloc(1, stksz);
    }
    gr->stkptr = stkptr;
    gr->stksz = stksz;
    gr->stack.sptr = (void*)stkptr; // no need jump guard page
    gr->stack.ssze = stksz;

    /* [handle][reserve][guard][usable]：reserve/guard 由虚拟内存保留区提供 */
    rv = crn_valloc_commit((char*)stkptr, guardsize);
    assert(rv == 0);
    rv = crn_valloc_commit((char*)stkptr + guard_off + guardsize,
                           stksz - (guard_off + guardsize));
    assert(rv == 0);
#if defined(_WIN32)
    {
        uintptr_t base = (uintptr_t)stkptr;
        uintptr_t lo = base + guardsize;
        uintptr_t g = base + guard_off;
        uintptr_t rlo = (g > lo + CRN_WIN_RUNWAY) ? g - CRN_WIN_RUNWAY : lo;
        if (g > rlo) {
            rv = crn_valloc_commit((void*)rlo, (size_t)(g - rlo));
            assert(rv == 0);
        }
        rv = crn_valloc_guard((void*)g, guardsize);
        assert(rv == 0);
    }
#endif

    /* 配置异常检测：初始可用区已顶到 MAX，guard 下方没有可增长空间，
     * grow/shrink 都失效（深递归只会直接溢出）。提示一次，避免静默。 */
    if (guard_off <= guardsize) {
        static int crn_warned_no_room = 0;
        if (!crn_warned_no_room) {
            crn_warned_no_room = 1;
            char wb[192];
            int wn = snprintf(wb, sizeof(wb),
                "crn stack warn: initial usable=%zu leaves no grow room (max=%d); "
                "deeper recursion will overflow and shrink is disabled\n",
                usable, CRN_MAX_STACK_SIZE);
            if (wn > 0) {
                crn_write_stderr(wb, (size_t)(wn < (int)sizeof(wb) ? wn : (int)sizeof(wb)-1));
            }
        }
    }

    // MID = U/2（初始可用区中点）
    if (usable >= 8192) {
        gr->stkmid = (void*)((uintptr_t)stkptr + guard_off + guardsize
                             + usable/2 - 2048);
        memset(gr->stkmid, 123, 4096);
    } else {
        gr->stkmid = nilptr;
    }
    // ucontext 栈从 sptr+stksz 向下生长；libgc stack_end 是栈顶高地址(+1)
    gr->mystksb.mem_base = (void*)((uintptr_t)gr->stack.sptr + stksz);
    // GC_add_roots(stkptr, stkptr+stksz);

    crn_fiber_fault_setup(gr);
    // *(char*)(stkptr+123) = 99; // trigger PROT_READ SIGSEGV
    crn_fiber_setstate(gr, runnable);
    // GC_add_roots(gr->stack.sptr, gr->stack.sptr+(gr->stack.ssze));
    // 这一句会让fnproc直接执行，但是可能需要的是创建与执行分开。原来是针对-DCORO_PTHREAD
    // corowp_create(&gr->coctx, gr->fnproc, gr->arg, gr->stack.sptr, dftstksz);

    linfo("arg %p, fid %d \n", gr->arg, gr->id);
}
static int memchanged(void* ptr, int c, size_t n) {
    char* p = (char*)ptr;
    for (int i = 0; i < n; i++) {
        if (p[i] != c) { return i; }
    }
    return -1;
}
static void crn_fiber_checkstk(fiber* gr) {
    int grid = gr->id;
    if (gr->stkmid != nilptr) {
        int changedmid = memchanged(gr->stkmid, 123, 4096);
        if (changedmid >= 0) {
            linfo("changedmid gr=%d pos=%d %d\n", grid, changedmid, ((char*)gr->stkmid)[changedmid]);
        }
    }
}
void crn_fiber_destroy(fiber* gr) {
    crn_fiber_checkstk(gr);
    crn_set_finalizer(gr, nilptr);
    int state = crn_fiber_getstate(gr);
    assert(state != executing );
    int grid = gr->id;
    // 真GC_FREE前先清掉本fiber全部未决netpoller事件：poll/select 的兄弟
    // 注册残留否则会在3.456s超时后唤醒一个已释放的fiber（UAF读来源）
    netpoller_cancelfiber(gr);
    int mcid = gr->mcid;
    size_t ssze = gr->stack.ssze; // save temp value
    // GC_remove_roots(gr->stkptr, gr->stkptr+ssze);

    crn_fiber_setstate(gr,nostack);
    Array* specs = nilptr;
    int rv = hashtable_get_values(gr->specifics, &specs);
    if (rv != CC_OK && rv != 2) linfo("rv=%d sz=%d\n", rv, hashtable_size(gr->specifics));
    assert(rv == CC_OK || rv == 2);
    if (specs != nilptr) {
        for (int i = 0; i < array_size(specs); i ++) {
            void* v = nilptr;
            int rv = array_get_at(specs, i, &v);
            assert(rv == CC_OK);
            // specifics 值可能像 s16 一样是调用方自定义的非 GC 哨兵；只回收
            // 真正的 GC 对象基址，避免对非 GC 指针 free()+assert。有效 GC 值
            // 仍走显式 crn_gc_free。
            if (v != nilptr && GC_is_heap_ptr(v) && GC_base(v) == v) crn_gc_free(v);
        }
        array_destroy(specs);
    }
    hashtable_destroy(gr->specifics);
    ssze += sizeof(fiber);
    // linfo("gr %d on %d, freed %d, %d\n", grid, mcid, ssze, sizeof(fiber));
    corowp_destroy(&gr->coctx);
    if (gr->stack.sptr != 0) {
        // todo
        corona* nr = gnr__;
	if (nr->rtsets->use_libsigsegv) {
#if !defined(_WIN32)
	    assert(gr->sig_regi_ticket!=0);
	    sigsegv_unregister(&nr->sigdpt, gr->sig_regi_ticket);
#endif
	}

        if (gr->libcmalloc) {
#if defined(_WIN32)
            _aligned_free(gr->stkptr);
#else
            free(gr->stkptr);
#endif
        }
        else if (gr->usemmap) { crn_valloc_release(gr->stkptr, gr->stksz); }
        else { crn_gc_free_uncollectable(gr->stkptr); }
        // free(gr->stack.sptr);
    }
    void* optr = gr;
    crn_gc_free(gr); // malloc/calloc分配的不能用GC_FREE()释放
    cxatomic_addint(&gnr__->instats.fiber_dtorcnt, 1);
    ldebug("fiber freed %d-%d %p\n", grid, mcid, optr);
}

// frame related for some frame based integeration
static void* crn_get_frame_default() { return nilptr; }
static void crn_set_frame_default(void*f) {}
static void*(*crn_get_frame)() = crn_get_frame_default;
static void(*crn_set_frame)(void*f) = crn_set_frame_default;
void crn_set_frame_funcs(void*(*getter)(), void(*setter)(void*)) {
    crn_get_frame = getter;
    crn_set_frame = setter;
}

// 恢复到线程原始的栈
void* crn_gc_setbottom0(void*arg) {
    fiber* gr = (fiber*)arg;
    GC_set_stackbottom(gr->gchandle, gr->stksb);
    // GC_stackbottom = sb2.bottom;
    return 0;
}
// coroutine动态栈
void* crn_gc_setbottom1(void*arg) {
    fiber* gr = (fiber*)arg;

    GC_set_stackbottom(gr->gchandle, &gr->mystksb);
    // GC_stackbottom = sb1.bottom;
    return 0;
}

static char* crn_array_tostr_int(Array* arr2) {
    char buf[99] = {0};
    int blen = 0;
    int arr2sz = array_size(arr2);
    for (int n=0; n < arr2sz; n++) {
        void* key = 0;
        int rv = array_get_at(arr2, n, &key);
        // linfo("n=%d, key=%p\n", n, key);
        // snprintf returns the WOULD-BE length; accumulate with clamp only
        if (blen >= (int)sizeof(buf) - 2) { break; }
        int n2 = snprintf(buf+blen, sizeof(buf)-blen-1, "%lu ", (uintptr_t)key);
        blen += (n2 > 0 && n2 < (int)sizeof(buf) - blen) ? n2 : (int)sizeof(buf) - blen - 1;
    }
    char* mem = crn_gc_malloc(99);
    if (blen < 0) { blen = 0; }
    if (blen > 98) { blen = 98; }
    memcpy(mem, buf, blen);
    mem[blen] = '\0';
    return mem;
}

static void dumphtkeys(HashTable* ht) {
    Array* arr = nilptr;
    hashtable_get_keys(ht, &arr);
    linfo("%p keysz %d keys=%p\n", ht, array_size(arr), arr);
    if (arr != nilptr && array_size(arr) > 0)
        for (int i = 0; i < array_size(arr); i++) {
            void* key = nilptr;
            array_get_at(arr, i, &key);
            linfo("i=%d key=%d\n", i, key);
        }
    if (arr != nilptr) array_destroy(arr);
}
static bool checkhtkeys(crnmap* ht) {
    Array* arr = nilptr;
    int rv = crnmap_get_keys(ht, &arr);
    int htsz = crnmap_size(ht);
    if (htsz > 0) {
        assert(arr != nilptr);
        int arsz = array_size(arr);
        if (arsz != htsz) {
            lwarn("arsz=%d, htsz=%d\n", arsz, htsz);
            assert(arsz == htsz);
        }
    }
    if (arr != nilptr) array_destroy(arr);
    return false;
}

// gnr__->mchs
// check mc->id valid
// NOTE: this variant allocates (array_new / crnmap_get_keys -> crn_gc_calloc).
// Do NOT call it from crn_fiber_suspend or any other path where the current
// thread may already hold the GC allocation lock (e.g. inside GC_stop_world or
// a GC callback): the allocation would re-acquire GC_allocate_ml and deadlock.
// Use crn_check_mchs_noalloc() on the fiber yield path.
static bool crn_check_mchs(crnmap* ht) {
    Array* arr1 = nilptr;
    Array* arr2 = nilptr;
    array_new(&arr2);
    int rv = crnmap_get_keys(ht, &arr1);
    int htsz = crnmap_size(ht);
    int haserr = 0;
    for (int i = 0; i < htsz; i++) {
        void* mcid = 0;
        rv = array_get_at(arr1, (usize)i, &mcid);
        assert(rv==CC_OK);
        machine* mc=0;
        rv = crnmap_get(ht, (usize)mcid, (void**)&mc);
        if(mc->id != (int)(usize)mcid) { haserr += 1; }
        array_add(arr2, (void*)(usize)mc->id);
    }
    if (haserr) lerror("errcnt %d, keys [%s], inner keys [%s]\n", haserr, crn_array_tostr_int(arr1), crn_array_tostr_int(arr2));;
    if (arr1 != nilptr) array_destroy(arr1);
    if (arr2 != nilptr) array_destroy(arr2);
    return false;
}

typedef struct {
    int count;
    int errs;
} crn_mchcheck;

static int crn_check_mchs_cb(uintptr_t key, void *val, void *arg) {
    crn_mchcheck *st = (crn_mchcheck *)arg;
    machine *mc = (machine *)val;
    st->count++;
    if (mc == nilptr || mc->id != (int)key) {
        st->errs++;
    }
    return 0; /* continue */
}

// 等价 Crystal RWLock 的 read_lock：writer(stopworld) 优先。
// 置 switching 前确认无 writer，置位后复查关闭采样竞态。
static void crn_switch_begin(machine* mc) {
    for (;;) {
        while (cxatomic_getint(&crn_gc_states.stopworld) != 0) {
            crn_sleepms_nohook(2); // ~2ms
        }
        cxatomic_addint(&mc->switching, 1);
        if (cxatomic_getint(&crn_gc_states.stopworld) == 0) break;
        cxatomic_addint(&mc->switching, -1);
    }
    mc->sw_begin++;
}

static void crn_switch_end(machine* mc) {
    mc->sw_end++;
    cxatomic_addint(&mc->switching, -1);
}

// Allocation-free equivalent of crn_check_mchs() for the fiber yield path.
// Safe while the current thread may hold the GC lock: it only walks the hash
// table and compares integer ids.  If the map is busy, skip this pass.
static bool crn_check_mchs_noalloc(crnmap *ht) {
    crn_mchcheck st = {0, 0};
    if (!crnmap_foreach(ht, crn_check_mchs_cb, &st)) {
        return false;
    }
    if (st.errs != 0) {
        lerror("mchs invalid: %d/%d entries\n", st.errs, st.count);
    }
    return st.errs != 0;
}

void crn_fiber_forward(void* arg) {
    fiber* gr = (fiber*)arg;
    machine* mc = crn_machine_get(gr->mcid);
    assert(mc != nilptr);
    crn_switch_end(mc);
    // crn_call_with_alloc_lock(crn_gc_setbottom1, gr);
    assert(gr->id>0);
    assert(gr->fnproc!=0);

    gr->fnproc(gr->arg);
    crn_fiber_setstate(gr,finished);
    // linfo("coro end??? %d\n", 1);
    // TODO coro 结束，回收coro栈

    // 不能在此恢复 pthread 栈底：SP 仍在 fiber 栈上，
    // stack_end=pthread_top 会形成 [fiber_sp, pthread_top) 巨大正向区间。
    // 由 crn_sched_run_one 切回 pthread 栈后恢复。

    // 这个跳回ctx应该是不对的，有可能要跳到其他的gr而不是默认gr？
    // fiber 生命期内可能迁移到其它 machine；mc 是首次运行时捕获的，退出时
    // 必须按当前 machine 记账，否则 switching 会永久失衡，GC stopworld 每次
    // 等待超时后才强行标记，进而在真实切换窗口里扫到错误栈。
    machine* mcx = crn_machine_get(gr->mcid);
    assert(mcx != nilptr);
    mcx->sw_site = 2;
    crn_switch_begin(mcx);
    corowp_transfer(&gr->coctx, gr->coctx0); // 这句要写在函数fnproc退出之前？
}

// TODO 有时候它不一定是从ctx0跳转，或者是跳转到ctx0。这几个函数都是 crn_fiber_run/resume,suspend
// 一定是从ctx0跳过来的，因为所有的fibers是由调度器发起 run/resume/suspend，而不是其中某一个fiber发起
void crn_fiber_run_first(fiber* gr) {
    // first run
    assert(cxatomic_getint(&gr->isresume) == false);
    cxatomic_setint(&gr->isresume, true);
    // 对-DCORO_PTHREAD来说，这句是真正开始执行
    // linfo("arg %p, fid %d \n", gr->arg, gr->id);
    corowp_create(&gr->coctx, crn_fiber_forward, gr, gr->stack.sptr, gr->stack.ssze);
    // libco_context2* ctx = (libco_context2*)&gr->coctx;
    // linfo("arg %p, fid %d \n", gr->arg, gr->id);
    // linfo("arg %p, fn %p \n", ctx->usrarg, ctx->usrthr);

    crn_fiber_setstate(gr,executing);
    machine* mc = crn_machine_get(gr->mcid);
    assert(mc!=nilptr);
    fiber* curgr = mc->curgr;
    mc->curgr = gr;
    coro_context* curcoctx = curgr == 0? gr->coctx0 : &curgr->coctx; // 暂时无用

    // uc_link 已在 corowp_create 里统一设置（指向本线程 main coro），不再
    // 在每个切换点重复赋值；entry 返回路径由 corowp_ucontext_corofwd 兜底 abort。
    // 对-DCORO_UCONTEXT/-DCORO_ASM等来说，这句是真正开始执行
    corowp_transfer(gr->coctx0, &gr->coctx);
    // corowp_transfer(&gr->coctx, gr->coctx0); // 这句要写在函数fnproc退出之前？
}

// 由于需要考虑线程的问题，不能直接在netpoller线程调用
void crn_fiber_resume(fiber* gr) {
    assert(gr->isresume == true);
    grstate oldst = crn_fiber_getstate(gr);
    assert(oldst != executing);
    assert(oldst != finished);
    crn_fiber_setstate(gr,executing);

    if (gr->myfrm != nilptr) crn_set_frame(gr->myfrm); // 恢复fiber的frame
    // 对-DCORO_UCONTEXT/-DCORO_ASM等来说，这句是真正开始执行
    corowp_transfer(gr->coctx0, &gr->coctx);
}

void crn_fiber_run(fiber* gr) {
    // linfo("rungr %d %d\n", gr->id, gr->isresume);
    if (cxatomic_getint(&gr->isresume) == true) {
        crn_fiber_resume(gr);
    } else {
        crn_fiber_run_first(gr);
    }
}

// 只改状态，不切换
void crn_fiber_resume_same_thread(fiber* gr) {
    int state = crn_fiber_getstate(gr);
    if (state == executing) {
        return;
    }
    if (state == finished) {
        linfo("why executing or finished %s, id %d\n", grstate2str(state), gr->id);
    }
    assert(gr->isresume == true);
    // assert(state != executing);
    assert(state != finished);

    crn_fiber_setstate(gr, runnable);
    machine* mc = crn_machine_get(gr->mcid);
    crn_machine_grtorunq(mc, gr->id);
}
void crn_fiber_resume_xthread(fiber* gr, int ytype) {
    if (gr->id <= 0) {
        linfo("some error occurs??? %d\n", gr->id);
        return;
        // maybe fiber already finished and deleted
        // TODO assert(gr != nilptr && gr->id > 0); // needed ???
    }
    if (gr->mcid > 100) { // TODO improve this hotfix
        assert(gr->mcid < 100);
        linfo("mcid error %d\n", gr->mcid);
        return;
    }

    while(1) {
    grstate state = crn_fiber_getstate(gr);
    if (state == runnable) {
        lverb("resume but runnable %d %s\n", gr->id, yield_type_name(ytype));
        machine* mc = crn_machine_get(gr->mcid);
        crn_machine_grtorunq(mc, gr->id);
        crn_machine_signal(mc);
        return;
    }
    if (state == executing) {
        ldebug("resume but executing grid=%d, mcid=%d ytype=%s\n", gr->id, gr->mcid, yield_type_name(ytype));
        // The fiber is still running and has not parked yet. Record a pending
        // wake so its next suspend returns immediately instead of parking;
        // simply dropping it here loses the wakeup and the peer parks forever.
        cxatomic_setint(&gr->wake_pending, 1);
        if (crn_fiber_getstate(gr) != executing) {
            // it parked in the meantime: cancel pending and wake normally
            cxatomic_setint(&gr->wake_pending, 0);
            continue;
        }
        return;
    }
    if (state == finished) {
        linfo("resume but finished grid=%d, mcid=%d ytype=%s\n", gr->id, gr->mcid, yield_type_name(ytype));
        return;
    }

    // crn_fiber_setstate(gr, runnable);
    bool setok = crn_fiber_setstate2(gr, runnable, state);
    if (!setok) {
        linfo("cannot set state %d\n", gr->id);
        continue;
    }

    machine* mc = crn_machine_get(gr->mcid);
    crn_machine_grtorunq(mc, gr->id);
    crn_machine_signal(mc);
    break;
    }
}
void crn_fiber_suspend(fiber* gr) {
    gr->myfrm = crn_get_frame();
    crn_set_frame(gr->savefrm);
    gettimeofday(&gr->pktime, nilptr);
    crn_fiber_setstate(gr,waiting);
    if (cxatomic_getint(&gr->wake_pending) != 0) {
        // a cross-thread resume arrived while we were still executing;
        // consume it and keep running instead of parking (lost-wakeup fix).
        // NOTE: this suspend never reaches the machine loop, so the yieldinfo
        // recorded by crn_procer_yield(_multi) must be cleared here, otherwise
        // the next yield_multi asserts on yinfo.seted != false.
        cxatomic_setint(&gr->wake_pending, 0);
        crn_fiber_setstate(gr, executing);
        machine* mcp = crn_machine_get(gr->mcid);
        if (mcp != nilptr) { memset(&mcp->yinfo, 0, sizeof(mcp->yinfo)); }
        lverb("pending wake consumed fid %d mcid %d\n", gr->id, gr->mcid);
        return;
    }
    lverb("coctx before swapto mainco fid %d mcid %d\n", gr->id, gr->mcid);

    // Yield path: must be allocation-free.  This thread may already hold the
    // GC lock (collector), so a GC allocation here would self-deadlock.
    crn_check_mchs_noalloc(gnr__->mchs); // before
    // 不能在此恢复 pthread 栈底：SP 仍在 fiber 栈上，
    // stack_end=pthread_top 会形成 [fiber_sp, pthread_top) 巨大正向区间。
    // 由 crn_sched_run_one 切回 pthread 栈后恢复。
    machine* mc = crn_machine_get(gr->mcid);
    assert(mc != nilptr);
    mc->sw_site = 3;
    crn_switch_begin(mc);
    corowp_transfer(&gr->coctx, gr->coctx0);
    machine* mcr = crn_machine_get(gr->mcid);
    // resume 侧的 begin 是在当前 machine 上做的，必须减当前 machine。
    crn_switch_end(mcr != nilptr ? mcr : mc);
    if (mcr != nilptr && mcr->id != mc->id) {
        lwarn("switch mcid mismatch suspend=%d resume=%d fid=%d\n",
              mc->id, mcr->id, gr->id);
    }
}

#if !defined(_WIN32)
static int crn_machine_fault_handler(void* fault_address, void* user_arg) {
    char thname[32] = {0}; size_t strsz = sizeof(thname)-1;
#if defined(__ANDROID__) && __ANDROID_API__ < 26
    prctl(PR_GET_NAME, thname);
#else
    pthread_getname_np(pthread_self(), thname, strsz);
#endif
    lerror("mch fault: addr %p, arg %p, thname %s\n", fault_address, user_arg, thname);
    return 0;
}
#endif
static void crn_machine_fault_setup(machine* mc) {
    corona* nr = gnr__;

    // SA_ONSTACK SIGSEGV 需要每线程独立备用栈
    if (!nr->rtsets->use_libsigsegv) { crn_fault_altstack_install(); }

    void* stackaddr = 0; size_t stacksize = 0;
    int rv = thread_getstack(pthread_self(), &stackaddr, &stacksize); assert(rv==0);
    ldebug("mc %d stk, gchi1 %p, top1 %lu, top2 %p, size=%lu\n", mc->id, mc->stksb.mem_base, mc->stksb.mem_base-stackaddr, stackaddr, stacksize);
    mc->stk_lo = stackaddr;
    mc->stk_size = stacksize;

#if !defined(_WIN32)
    // 告知 GC 本线程的 altstack（读取实际已安装的那个）。线程若停在
    // altstack 上，GC 只扫 altstack，避免把 [altstack_sp, fiber_top) 当栈扫。
    crn_gc_register_altstack_self();
#endif

    if (!nr->rtsets->use_libsigsegv) return ;
#if !defined(_WIN32)
    void* ticket = sigsegv_register(&gnr__->sigdpt, stackaddr, stacksize, crn_machine_fault_handler, mc);
    assert(ticket!=0);
    mc->sig_regi_ticket = ticket;

    // must or some non-main thread cannot catch
    stackoverflow_install_handler(crn_global_so_handler, crn_sigso_altstack, sizeof(crn_sigso_altstack));
#endif
}

// machine internal API
static void machine_finalizer(void* vdmc) {
    machine* mc = (machine*)vdmc;
    lerror("machine dtor %p %d\n", mc, mc->id);
    assert(1==2); // long live object
}
static void queue_finalizer(void* q) {
    lerror("mc queue dtor %p\n", q);
    assert(1==2);
}
static void unique_finalizer(void* q) {
    lerror("mc unique dtor %p\n", q);
    assert(1==2);
}
static crnqueue* refq = 0;
machine* crn_machine_new(int id) {
    machine* mc = (machine*)crn_gc_malloc(sizeof(machine));
    crn_set_finalizer(mc,machine_finalizer);
    mc->id = id;
    pmutex_init(&mc->pkmu, nilptr);
    pcond_init(&mc->pkcd, nilptr);
    mc->grs = crnmap_new_uintptr();
    mc->ngrs = crnqueue_new();
    crn_set_finalizer(mc->ngrs, queue_finalizer);
    mc->runq = crnunique_new();
    crn_set_finalizer(mc->runq, unique_finalizer);
    // corowp_create(&mc->coctx0, 0, 0, 0, 0);
    //

    if (refq==0) {
        refq = crnqueue_new();
    }
    crnqueue_enqueue(refq, mc->ngrs);
    crnqueue_enqueue(refq, mc->runq);
    return mc;
}
void crn_machine_init_crctx(machine* mc) {
    // corowp_create(&mc->coctx0, 0, 0, 0, 0);
}


machine* __attribute__((no_instrument_function))
crn_machine_get(int id) {
    if (id <= 0) {
        linfo("Invalid mcid %d\n", id);
        return nilptr;
        assert(id > 0);
    }
    machine* mc = 0;
    // mchs 在 crn_init() 建线程前填充，之后只读。读路径不能再拿 mchs->mu：
    // GC 的 PRE_STOP_WORLD 可能在同线程持锁时等待其它 machine 退出切换
    // 窗口，而那些 machine 正阻塞在 crn_machine_get 的这把锁上 -> 死锁。
    int rv = crnmap_get_nolk(gnr__->mchs, (uintptr_t)id, (void**)&mc);
    assert(rv == CC_OK || rv == CC_ERR_KEY_NOT_FOUND);
    // linfo("get mc %d=%p\n", id, mc);
    if (mc == 0 && id != 1) {
        lerror("mc not found %d %d\n", id, crnmap_size(gnr__->mchs));
        // dumphtkeys(gnr__->mchs);
        checkhtkeys(gnr__->mchs);
        // assert(mc != 0);
    }
    if (mc != 0) {
        // FIXME
        if (mc->id != id) {
            lwarn("get mc %d=%p, found=%d, size=%d\n", id, mc, mc->id, crnmap_size(gnr__->mchs));

            machine* mc2 = 0;
            int rv = crnmap_get_nolk(gnr__->mchs, (uintptr_t)id, (void**)&mc2);
            lwarn("get mc %d=%p found=%d\n", id, mc2, mc2->id);
            assert(rv == CC_OK);
        }
        assert(mc->id == id);
    }
    return mc;
}
machine* __attribute__((no_instrument_function))
    crn_machine_get_nolk(int id) {
    if (gnr__ == nilptr || gnr__->mchs == nilptr) {
        return nilptr;
    }
    if (id <= 0) {
        linfo("Invalid mcid %d\n", id);
        return nilptr;
        assert(id > 0);
    }
    machine* mc = 0;
    int rv = crnmap_get_nolk(gnr__->mchs, (uintptr_t)id, (void**)&mc);
    assert(rv == CC_OK || rv == CC_ERR_KEY_NOT_FOUND);
    return mc;
}

void crn_machine_gradd(machine* mc, fiber* gr) {
    // 先设 mcid 再入表：crn_get_fibers() 持表锁快照时不会看到 mcid 仍为 0
    // 的“已加入 machine 但尚未归属”的窗口。
    gr->mcid = mc->id;
    int rv = crnmap_add(mc->grs, (uintptr_t)(gr->id), gr);
    assert(rv == CC_OK);
}
void crn_machine_grtorunq(machine* mc, int id) {
    int rv = crnunique_enqueue(mc->runq, (void*)(uintptr_t)id);
    assert(rv == CC_OK);
}
fiber* __attribute__((no_instrument_function))
crn_machine_grget(machine* mc, int id) {
    fiber* gr = 0;
    int rv = crnmap_get(mc->grs, (uintptr_t)id, (void**)&gr);
    if (rv != CC_OK && rv != CC_ERR_KEY_NOT_FOUND) linfo("rv=%d\n", rv);
    assert(rv == CC_OK || rv == CC_ERR_KEY_NOT_FOUND);
    return gr;
}
fiber* crn_machine_grdel(machine* mc, int id) {
    fiber* gr = 0;
    int rv = crnmap_remove(mc->grs, (uintptr_t)id, (void**)&gr);
    assert(rv == CC_OK);
    // assert(gr != 0);
    return gr;
}
void crn_machine_grfree(machine* mc, int id) {
    fiber* gr = crn_machine_grdel(mc, id);
    assert(gr != nilptr);
    assert(gr->id == id);
    // release the id only on finished fibers; waiting fibers keep it
    // occupied (they are still referenced by netpoller/chan queues)
    if (gnr__ != nilptr && gnr__->inuseids != nilptr) {
        void* oldv = nilptr;
        crnmap_remove(gnr__->inuseids, (uintptr_t)id, &oldv);
    }
    crn_fiber_destroy(gr);
}
// for mc->id == 1
fiber* crn_machine_grtake(machine* mc) {
    assert(mc->id == 1);
    fiber* gr = crnmap_takeone(mc->grs);
    return gr;
}
void crn_machine_signal(machine* mc) {
    if (mc == nilptr) {
        lwarn("Invalid mc %p\n", mc);
        return;
        assert(mc != nilptr);
    }
    // 必须在取 pkmu 之前自增：配合 waiter 在持 pkmu 时比较快照，
    // 覆盖“signal 落在 parking=true 与 cond_wait 之间”的丢唤醒窗口。
    cxatomic_addi64(&mc->wake_epoch, 1);
    pmutex_lock(&mc->pkmu);
    int rv = pcond_signal(&mc->pkcd);
    pmutex_unlock(&mc->pkmu);
    assert(rv==0);
}

volatile sig_atomic_t crn_signal_interrupt_flag = 0;

void crn_clear_signal_interrupt(void) {
    crn_signal_interrupt_flag = 0;
}

static __thread int gcurmcid__ = 0; // thread local
static __thread int gcurgrid__ = 0; // thread local
static __thread machine* gcurmcobj = 0; // thread local

// ---- fiber guard page overflow detection ----
static __thread int crn_in_fault_handler = 0;
static __thread int crn_fault_skip = 0;
static int crn_fault_detect_installed = 0;

#if defined(_WIN32)
static void* crn_veh_handle = 0;
// VEH 捕获访问未提交 guard/reserve 的异常；成功 grow 后返回
// EXCEPTION_CONTINUE_EXECUTION 让原指令重试，真溢出则退出 70。
static LONG WINAPI crn_veh_handler(EXCEPTION_POINTERS* ep) {
    if (ep == 0 || ep->ExceptionRecord == 0) return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        ep->ExceptionRecord->ExceptionCode != STATUS_GUARD_PAGE_VIOLATION) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (crn_in_fault_handler) { ExitProcess(71); }
    crn_in_fault_handler = 1;

    fiber* gr = (gcurmcobj != nilptr) ? gcurmcobj->curgr : nilptr;
    void* addr = (void*)(uintptr_t)ep->ExceptionRecord->ExceptionInformation[1];

    if (gr != nilptr && addr >= (void*)gr->stkptr &&
        addr < (void*)((char*)gr->stkptr + gr->stksz)) {
        if (crn_stack_try_grow(gr, addr)) {
            crn_in_fault_handler = 0;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        long used = (long)((char*)gr->stkptr + gr->stksz - (char*)addr);
        char buf[192];
        int n = snprintf(buf, sizeof(buf),
            "crn stack overflow: grid=%d mcid=%d addr=%p used=%ld size=%zu\n",
            gr->id, gr->mcid, addr, used, gr->stksz);
        if (n > 0) {
            size_t len = (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf)-1);
            crn_write_stderr(buf, len);
        }
        ExitProcess(70);
    }

    crn_in_fault_handler = 0;
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
static struct sigaction crn_old_segv_sa;
#ifdef SIGBUS
static struct sigaction crn_old_bus_sa;
#endif

static void crn_fault_chain(int sig, siginfo_t* si, void* uctx,
                            struct sigaction* old) {
    if ((old->sa_flags & SA_SIGINFO) && old->sa_sigaction != 0) {
        old->sa_sigaction(sig, si, uctx);
        return;
    }
    if (!(old->sa_flags & SA_SIGINFO) &&
        old->sa_handler != SIG_DFL && old->sa_handler != SIG_IGN) {
        old->sa_handler(sig);
        return;
    }
    struct sigaction dfl;
    memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, 0);
    raise(sig);
    _exit(72);
}

/* BDWGC 停世界用 suspend/restart 信号；grow 期间它们被 sa_mask 屏蔽而
 * 处于 pending。这里检测是否 pending，用于“先让 GC 完成、再 grow”。 */
static int crn_gc_sig_pending(void) {
    sigset_t pend;
    if (sigpending(&pend) != 0) return 0;
    int s = GC_get_suspend_signal();
    int r = GC_get_thr_restart_signal();
    if (s > 0 && sigismember(&pend, s) == 1) return 1;
    if (r > 0 && sigismember(&pend, r) == 1) return 1;
    return 0;
}

static void crn_fault_detect_handler(int sig, siginfo_t* si, void* uctx) {
    if (crn_in_fault_handler) { _exit(71); }
    crn_in_fault_handler = 1;

    fiber* gr = (gcurmcobj != nilptr) ? gcurmcobj->curgr : nilptr;
    void* addr = si ? si->si_addr : nilptr;

#ifdef SIGBUS
    struct sigaction* old = (sig == SIGBUS) ? &crn_old_bus_sa : &crn_old_segv_sa;
#else
    struct sigaction* old = &crn_old_segv_sa;
#endif

    if (gr != nilptr && addr != nilptr &&
        addr >= (void*)gr->stkptr &&
        addr < (void*)((char*)gr->stkptr + gr->stksz)) {
        /* BDWGC 停世界进行中（suspend/restart 信号 pending）：先不 grow，
         * 直接返回。handler 返回后信号掩码恢复，pending 的停世界信号被
         * 投递，GC 先完成；fault 重试时再 grow。这样既不长期屏蔽 GC 信号
         * （避免 GC 超时），也不在停世界期间 grow。 */
        if (crn_gc_sig_pending() && crn_fault_skip < 8) {
            crn_fault_skip++;
            crn_in_fault_handler = 0;
            return;
        }
        crn_fault_skip = 0;
        if (crn_stack_try_grow(gr, addr)) {
            crn_in_fault_handler = 0;
            return;
        }
        long used = (long)((char*)gr->stkptr + gr->stksz - (char*)addr);
        char buf[192];
        int n = snprintf(buf, sizeof(buf),
            "crn stack overflow: grid=%d mcid=%d addr=%p used=%ld size=%zu\n",
            gr->id, gr->mcid, addr, used, gr->stksz);
        if (n > 0) {
            size_t len = (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf)-1);
            (void)!write(STDERR_FILENO, buf, len);
        }
        // 真溢出：先交给应用自己的 handler（取证/日志），返回则兜底退出。
        // 不能直接返回：原指令会再次 fault。
        crn_fault_chain(sig, si, uctx, old);
        _exit(70);
    }

    crn_fault_chain(sig, si, uctx, old);
}
#endif

static void crn_fault_detect_init(void) {
    if (crn_fault_detect_installed) return;
    crn_fault_detect_installed = 1;
#if defined(_WIN32)
    crn_veh_handle = AddVectoredExceptionHandler(1, crn_veh_handler);
    assert(crn_veh_handle != 0);
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crn_fault_detect_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    // 只屏蔽 GC suspend/restart；不要屏蔽 SIGSEGV/SIGBUS
    crn_fault_mask_add(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &crn_old_segv_sa);
#ifdef SIGBUS
    sigaction(SIGBUS, &sa, &crn_old_bus_sa);
#endif
#endif
}

/* 外部（app/TCC 等）可能在 corona 之后覆盖 SIGSEGV 处理器；被覆盖后
 * grow 不会再被调用。这里检测并 lwarn 一次，提示 grow 已失效。 */
static void crn_fault_detect_verify(void) {
#if defined(_WIN32)
    return;
#else
    static int warned = 0;
    if (!crn_fault_detect_installed) return;
    struct sigaction cur;
    if (sigaction(SIGSEGV, NULL, &cur) != 0) return;
    void* want = (void*)crn_fault_detect_handler;
    void* got = (cur.sa_flags & SA_SIGINFO) ? (void*)cur.sa_sigaction
                                            : (void*)cur.sa_handler;
    if (got == want) return;
    if (!warned) {
        warned = 1;
        lwarn("SIGSEGV handler overridden: current=%p expected=%p; "
              "save previous and re-install corona handler\n", got, want);
    }
    /* 保存覆盖者（如 TCC sig_error）作为 chain 目标，再重装 corona 的处理器；
     * 真崩溃时 crn_fault_chain 会调用它，保留其回溯。 */
    crn_old_segv_sa = cur;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crn_fault_detect_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    crn_fault_mask_add(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
#endif
}

static void crn_fault_altstack_install(void) {
#if defined(_WIN32)
    // Windows 用 VEH，无 sigaltstack
    return;
#else
    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    // 与 libsigsegv 的 stackoverflow handler 互斥使用（按 use_libsigsegv 分支）
    ss.ss_sp = crn_sigso_altstack;
    ss.ss_size = sizeof(crn_sigso_altstack);
    ss.ss_flags = 0;
    sigaltstack(&ss, 0);
#endif
}

int __attribute__((no_instrument_function))
crn_goid() { return gcurgrid__; }
fiber* __attribute__((no_instrument_function))
crn_fiber_getcur() {
    int grid = gcurgrid__;
    int mcid = gcurmcid__;
    if (mcid == 0) { // when not run on fiber, netpoller/sched
        // lwarn("Not fiber, main/poller thread %d/%d?\n", mcid, grid);
        // assert(mcid!=0);
        return 0;
    }
    machine* mcx = crn_machine_get(mcid);
    assert(mcx != nilptr);
    fiber* gr = 0;
    gr = crn_machine_grget(mcx, grid);
    if (gr == nilptr) {
        linfo("wtf why gr nil, curmc %d, curgr %d\n", mcid, grid);
    }
    // assert(gr != nilptr);
    return gr;
}
// pthread_attr_stackaddr_np
int __attribute__((no_instrument_function))
crn_fiber_stackaddr_cur(void** addr, size_t *size) {
    fiber* gr = crn_fiber_getcur();
    assert(gr!=0);
    if (gr==0) { return -1; }
    *size = gr->stksz;
    *addr = gr->stkptr;
    return 0;
}

void* crn_fiber_getspec(void* spec) {
    fiber* gr = crn_fiber_getcur();
    if (gr == 0) {
        linfo("Not fiber, main/poller thread %d?\n", crn_gettid());
        return 0;
    }
    void* v = nilptr;
    int rv = hashtable_get(gr->specifics, spec, &v);
    assert(rv == CC_OK || rv == CC_ERR_KEY_NOT_FOUND);
    return v;
}
void crn_fiber_setspec(void* spec, void* val) {
    fiber* gr = crn_fiber_getcur();
    if (gr == 0) {
        linfo("Not fiber, main/poller thread %d?\n", crn_gettid());
        return;
    }
    void* oldv = nilptr;
    int rv = hashtable_remove(gr->specifics, spec, &oldv);
    assert(rv == CC_OK || rv == CC_ERR_KEY_NOT_FOUND);
    rv = hashtable_add(gr->specifics, spec, val);
    assert(rv == CC_OK);
    if (oldv != nilptr) {
        lwarn("Override key %p=%p\n", spec, oldv);
        // 同 destroy：spec 值可能是调用方自定义非 GC 指针，仅回收 GC 基址。
        if (GC_is_heap_ptr(oldv) && GC_base(oldv) == oldv) crn_gc_free(oldv);
    }
}
void crn_lock_osthread() {
    fiber* gr = crn_fiber_getcur();
    if (gr == 0) { return; }
    gr->lock_osthr = 1;
}

// int crn_num_fibers() { return cxatomic_getint(gnr__); }
// procer internal API
int crn_post_sized(coro_func fn, void*arg, size_t stksz) {
    linfo("fn=%p, arg=%p %d\n", fn, arg, gnr__->gridno+1);
    machine* mc = crn_machine_get(1);
    // linfo("mc=%p, %d %p, %d\n", mc, mc->id, mc->ngrs, queue_size(mc->ngrs));
    if (mc != 0 && mc->id != 1) {
        // FIXME
        linfo("nothing mc=%p, %d %p, %d\n", mc, mc->id, mc->ngrs, crnqueue_size(mc->ngrs));
        return -1;
    }

    int id = crn_nxtid(gnr__);
    fiber* gr = crn_fiber_new(id, fn, arg);
    crn_fiber_new2(gr, stksz);
    assert(mc->ngrs != nilptr);
    int rv = crnqueue_enqueue(mc->ngrs, gr);
    assert(rv == CC_OK);
    int qsz = crnqueue_size(mc->ngrs);
    // dumphtkeys(gnr__->mchs);
    // 不能在 fiber 上下文做会分配的校验：checkhtkeys -> crnmap_get_keys
    // 会持 mchs->mu 再分配 Array，可能触发 GC 并与切换窗口互相等待。
    crn_check_mchs_noalloc(gnr__->mchs);
    if (qsz > 128) {
        linfo("wow so many ngrs %d\n", qsz);
    }
    cxatomic_addi64(&mc->wake_epoch, 1); // 与 crn_machine_signal 同上
    pmutex_lock(&mc->pkmu);
    pcond_signal(&mc->pkcd);
    pmutex_unlock(&mc->pkmu);
    return id;
}
int crn_post(coro_func fn, void*arg) {
    return crn_post_sized(fn, arg, CRN_INIT_STACK_SIZE);
}

static
void crn_procer_setname(int id) {
    char buf[16] = {0};
    snprintf(buf, sizeof(buf)-1, "crn_procer_%d", id);
    thread_setname0(buf);
}
static
void* crn_procer_netpoller(void*arg) {
    machine* mc = (machine*)arg;
    mc->tid = (int)crn_gettid();
    gcurmcobj = mc;
    struct GC_stack_base stksb = {};
    GC_get_stack_base(&stksb);
#if defined(_WIN32)
    /* winpthreads 线程不会被 BDWGC 自动注册；GC_get_my_stackbottom 要求已注册 */
    GC_register_my_thread(&stksb);
#endif
    mc->gchandle = GC_get_my_stackbottom(&mc->stksb);
    crn_sp_cache_self();
    ltrace("%d, %d\n", mc->id, crn_gettid());
    crn_procer_setname(mc->id);

    netpoller_loop();

    assert(1==2);
    // cannot reachable
    for (;;) {
        sleep(600);
    }
    return nilptr;
}

static void* crn_procer1(void*arg) {
    machine* mc = (machine*)arg;
    mc->tid = (int)crn_gettid();
    gcurmcobj = mc;
    struct GC_stack_base stksb = {};
    GC_get_stack_base(&stksb);
#if defined(_WIN32)
    /* 同上 */
    GC_register_my_thread(&stksb);
#endif
    mc->gchandle = GC_get_my_stackbottom(&mc->stksb);
    crn_sp_cache_self();
    // linfo("%d %d\n", mc->id, crn_gettid());
    crn_procer_setname(mc->id);
    crn_set_inited(gnr__, true);
    int rv = pmutex_lock(&gnr__->initmu);
    assert(rv==0);
    pcond_signal(&gnr__->initcd);
    pmutex_unlock(&gnr__->initmu);


    for (;;) {
        int64_t wake_epoch = cxatomic_geti64(&mc->wake_epoch);
        int newgn = crnqueue_size(mc->ngrs);
        int oldgn = crnmap_size(mc->grs);
        if (newgn == 0 && oldgn == 0) {
            pmutex_lock(&mc->pkmu);
            mc->parking = true;
            // 丢唤醒防护：只比较快照，不在 pkmu 下调用取队列锁的函数
            // （crn_post_sized 先入 ngrs 再自增 epoch 再 signal）。
            if (cxatomic_geti64(&mc->wake_epoch) == wake_epoch) {
	    struct timespec ts = {0};
	    clock_gettime(CLOCK_REALTIME, &ts); // absolute time
	    ts.tv_sec += 3600*24*365; // timeout period
	    pcond_timedwait(&mc->pkcd, &mc->pkmu, &ts);
            }
            mc->parking = false;
            pmutex_unlock(&mc->pkmu);
	    continue;
        }

        /* linfo("newgr %d, oldgr %d\n", newgn, oldgn); */
        for (int cnt = 0; newgn > 0; cnt++) {
            fiber* newgr = nilptr;
            int rv = crnqueue_poll(mc->ngrs, (void**)&newgr);
            assert(rv == CC_OK || rv == CC_ERR_OUT_OF_RANGE);
            if (newgr == nilptr) {
                assert(cnt >= newgn);
                break;
            }
            // dumphtkeys(gnr__->mchs);
            crn_machine_gradd(mc, newgr);
            // dumphtkeys(gnr__->mchs);
            checkhtkeys(gnr__->mchs);
	}
        oldgn = crnmap_size(mc->grs);
        if (oldgn == 0) continue;

        // TODO 应该放到schedule中
        // find free machine and runnable fiber
        Array* mcids = nilptr;
        int rv = crnmap_get_keys(gnr__->mchs, &mcids);
        assert(rv == CC_OK); assert(mcids != nilptr);
	array_remove(mcids, (void*)1, nilptr);
	array_remove(mcids, (void*)2, nilptr);
        int arr2sz = array_size(mcids);
        bool no_target = false;
        for (;;) {
	    if (crnmap_size(mc->grs) == 0) { break; }
            fiber* gr = crn_machine_grtake(mc);
            if (gr == nilptr) {
                linfo("why nil %d %d mcid=%d\n", crnmap_size(mc->grs), arr2sz, mc->id);
                break;
            }

            machine* mct = 0;
            for (int j = 0; j < arr2sz; j++) {
		int rdidx = abs((int)crn_rand()) % arr2sz;
                void* key = nilptr;
                int rv = array_get_at(mcids, rdidx, &key);
                assert(rv == CC_OK);
		assert((uintptr_t)key > 2);
                assert((uintptr_t)key < 999);

                // linfo("checking machine %d/%d %d\n", j, array_size(arr2), key);
                mct = crn_machine_get((int)(uintptr_t)key);
                assert (mct != nilptr);
                if (mct->parking) {
                    // linfo("got packing mcid %d <- gr %d\n", mct->id, gr->id);
                    break;
                } else {
		    mct = nilptr;
		}
            }
	    // ensure one, disabled default
	    if (0 && mct == nilptr) {
		int rdidx = abs((int)crn_rand()) % arr2sz;
		void* key = nilptr;
		int rv = array_get_at(mcids, rdidx, &key);
		mct = crn_machine_get((int)(uintptr_t)key);
		assert(mct != nilptr);
	    }
	    /*
	     * TODO(scheduler) 这里只在 mct->parking 时才派发：
	     *   - 若 3/4/5 号机同时繁忙（s22/s12/s10 各占一个），会一直
	     *     "no enough mc" 并把 gr 放回 1 号机 mc->grs；
	     *   - 但 crn_post_sized() 在入队前已经为 fiber mmap 了 2MB 栈，
	     *     所以待派发 fiber 会无界累积，RSS 上涨（栈根现由
	     *     crn_gc_push_other_roots1 按需 eager push，不再随注册量上涨）。
	     * 建议（本次不改逻辑语义）：
	     *   a) 没有 parking 机器时，按 runq 最短选一个非 parking 机器，
	     *      crn_machine_gradd + crn_machine_grtorunq + crn_machine_signal；
	     *      parking 只作为“可立即唤醒”的提示，不作为派发前提；
	     *   b) 或让 1 号机自己运行这些 fiber；
	     *   c) 栈分配推迟到 fiber 第一次真正 run 时。
	     */
            if (mct == nilptr) {
                static time_t s_last_nomc_s = 0;
                time_t now_s = time(NULL);
                if (s_last_nomc_s == 0 || now_s - s_last_nomc_s >= 3) {
                    s_last_nomc_s = now_s;
                    lwarn("no enough mc? grid=%d pending=%d keys=[%s]\n",
                          gr->id, crnmap_size(mc->grs), crn_array_tostr_int(mcids));
                }
                // try select random one?
                // 暂时先放回全局队列中吧
                crn_machine_gradd(mc, gr);
                no_target = true;
                break;
            }

	    newgn = crnqueue_size(mc->ngrs);
	    oldgn = crnmap_size(mc->grs);
            if (mct != nilptr) {
                crn_machine_gradd(mct, gr);
                crn_machine_grtorunq(mct, gr->id);
                crn_machine_signal(mct);
                linfo("< moved %d to %d, newgr %d, oldgr %d\n", gr->id, mct->id, newgn, oldgn);
            }

        }
        array_destroy(mcids);
        if (no_target) {
            pmutex_lock(&mc->pkmu);
            mc->parking = true;
            struct timespec ts = {0};
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 10000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            pcond_timedwait(&mc->pkcd, &mc->pkmu, &ts);
            mc->parking = false;
            pmutex_unlock(&mc->pkmu);
        }
    }
    assert(0);
}

// schedue functions
static
fiber* crn_sched_get_glob_one(machine*mc) {
    // linfo("try get glob %d\n", mc->id);
    machine* mc1 = crn_machine_get(1);
    assert(mc1 != 0);
    if (mc1 == 0) return 0;

    fiber* gr = crn_machine_grtake(mc1);
    if (gr != 0) {
        ldebug("got %d glob task on %d\n", gr->id, mc->id);
    }
    return gr;
}
// prepare new task
static bool crn_fiber_runnable_filter(void* tmp) {
    return crn_fiber_getstate((fiber*)tmp) == runnable;
}
static
fiber* crn_sched_get_ready_one(machine*mc) {
    while(1) { // make effort to get one
    void* grid_ = 0;
    int grid = 0;
    int rv = crnunique_poll(mc->runq, (void**)&grid_);
    grid = (int)(uintptr_t)grid_;
    // linfo("rv=%d, mcid=%d gric=%d\n", rv, mc->id, grid);
    if (rv == CC_ERR_OUT_OF_RANGE) return nilptr;
    if (rv == CC_OK && grid != 0) {
        fiber* gr = crn_machine_grget(mc, grid);
        if (gr == nilptr) {
            linfo("why grid not exist? %d\n", grid);
            continue; // return nilptr;
        }
        if (gr->id == grid && gr->mcid == mc->id) {
            grstate state = crn_fiber_getstate(gr);
            if (state != runnable) {
                linfo("why not runnable grid=%d %d %s\n", grid, state, grstate2str(state));
                continue; // return nilptr;
            }
            // assert(state == runnable);
            return gr;
        }else{
            lwarn("state not fit mc/gr %d/%d=?%d/%d\n", mc->id, grid, gr->mcid, gr->id);
            continue;
        }
    }
    }
    assert(1==2);
    // lwarn("some error %d %d\n", mc->id, crnqueue_size(mc->runq));
    return nilptr;
    // fiber* rungr = (fiber*)crnmap_findone(mc->grs, crn_fiber_runnable_filter);
    // return rungr;
}
static // TODO
fiber* crn_sched_steal_ready_one(machine*mc) {
    assert(1==2);
}
static
int crn_sched_run_one(machine* mc, fiber* rungr) {
    rungr->coctx0 = &mc->coctx0;
    rungr->stksb = &mc->stksb;
    rungr->gchandle = mc->gchandle;
    rungr->mcid = mc->id;
    rungr->savefrm = mc->savefrm;
    mc->sw_rf = !cxatomic_getint(&rungr->isresume);
    mc->sw_site = 1;
    crn_switch_begin(mc);
    mc->curgr = rungr;
    gcurgrid__ = rungr->id;
    crn_fiber_run(rungr);
    // 栈底不再在切换路径恢复；GC_push_other_roots 在扫描前按 mc->curgr
    // 设置当前 fiber 栈顶（无 fiber 时恢复 pthread 栈底），stop-world
    // 保证扫描窗口内没有 fiber 切换。
    // 所以下面必须先把 curgr 清掉，再调用可能触发 GC 分配的函数。
    gcurgrid__ = 0;
    mc->curgr = nilptr;
    crn_switch_end(mc);
    // 每次 fiber 切换都做 mchs 校验必须用无分配版本：会分配版每切换一次就
    // array_new/crnmap_get_keys -> crn_gc_calloc + crn_gc_free，制造巨量 GC
    // 分配/回收压力（也是本次堆损坏的高频触发点）。见函数上方注释。
    crn_check_mchs_noalloc(gnr__->mchs);

    int pkreason = rungr->pkreason;
    int curst = crn_fiber_getstate(rungr);
    if (curst == waiting || curst == runnable) {
        if (pkreason == YIELD_TYPE_CHAN_SEND || pkreason == YIELD_TYPE_CHAN_RECV){
        }
        // 在这才解锁，用于确保rungr状态完全切换完成
        if (rungr->hclock != nilptr) {
            pmutex_t* l = rungr->hclock;
            rungr->hclock = nilptr;
            pmutex_unlock(l);
            // linfo("unlocked chan lock %p on %d\n", l, rungr->id);
        }
        // 常驻 fiber 的 evdata 只挂在 gr->nphead 上；netpoller 回调只标记
        // DONE，原先仅在 fiber 销毁时 drain，常驻 fiber 永不回收，RSS 持续
        // 增长（feedr -m 9 一小时 +55MB）。每次 yield 回到 machine 线程后
        // 只回收 DONE 条目；REGD/CLAIMED 原样留链，绝不取消尚未触发的
        // timer/fd 事件。栈底已在上面恢复，此处释放是安全的。
        netpoller_reapdone(rungr);
    }
    if (rungr->hclock != nilptr) {
        lerror("holding hclock error %d\n", rungr->id);
    }
    assert(rungr->hclock == nilptr);

    if (curst == waiting) {
    } else if (curst == finished) {
        /*
         * 正常完成时 yinfo 必须为空（yield 后要么被 commit 清掉，要么在
         * wake_pending 分支由 crn_fiber_suspend 清掉）。若不为空，说明
         * 提交协议已破；先清掉，避免调用方拿已 destroy 的 rungr 注册事件。
         */
        if (mc->yinfo.seted) {
            lerror("yinfo leak on finished gr %d ytype=%d\n",
                   rungr->id, mc->yinfo.ytype);
            memset(&mc->yinfo, 0, sizeof(mc->yinfo));
        }
        // linfo("finished gr %d\n", rungr->id);
        crn_machine_grfree(mc, rungr->id);
    }else if (curst == runnable){
        // already resumed just after suspend?
    }else{
        // is break from fiber when not waiting or finished an error? not
        linfo("break from gr %d, state=%d pkreason=%d(%s)\n",
              rungr->id, curst, rungr->pkreason, yield_type_name(rungr->pkreason));
    }
    return curst;
}

// make sure fiber suspended then push to netpoller
static
void crn_procer_yield_commit(machine* mc, fiber* gr) {
    yieldinfo* yinfo = &mc->yinfo;
    if (yinfo->seted == false) {
        return;
    }

    if (yinfo->ismulti == true) {
        for (int i = 0; i < yinfo->nfds; i++) {
            if (yinfo->ytypes[i]>=YIELD_TYPE_MAX) {
                for (int j = 0; j < yinfo->nfds; j++) {
                    lwarn("j=%d nfds=%d ytype=%d fd=%d\n", j, yinfo->nfds, yinfo->ytypes[i], yinfo->fds[i]);
                }
                assert(0);
            }
            netpoller_yieldfd(yinfo->fds[i], yinfo->ytypes[i], gr);
        }
    }else{
        netpoller_yieldfd(yinfo->fd, yinfo->ytype, gr);
    }
    memset(yinfo, 0, sizeof(yieldinfo));
}
static void* crn_procerx(void*arg) {
    machine* mc = (machine*)arg;
    mc->tid = (int)crn_gettid();
    gcurmcobj = mc;
    GC_get_stack_base(&mc->stksb);
#if defined(_WIN32)
    /* 同上，用 mc->stksb */
    GC_register_my_thread(&mc->stksb);
#endif
    mc->gchandle = GC_get_my_stackbottom(&mc->stksb);
    crn_sp_cache_self();
    if (crn_thread_createcb != 0) {
        crn_thread_createcb((void*)(uintptr_t)mc->id);
    }
    crn_machine_fault_setup(mc);

    // linfo("%d %d\n", mc->id, crn_gettid());
    crn_procer_setname(mc->id);
    gcurmcid__ = mc->id;
    machine *mcold = mc;
    corowp_set_main_ctx(&mc->coctx0);

    mc->savefrm = crn_get_frame();
    for (int tfcnter=9;;tfcnter++) {
        mc = crn_machine_get(gcurmcid__);
        assert (mc->id == gcurmcid__);
        // check global queue
        bool stopworld = cxatomic_getint(&gnr__->stopworld);
	stopworld = false;
        // park 丢唤醒防护：在检查 runq 之前取唤醒代数（不持 pkmu、不取
        // runq 锁），park 时持 pkmu 只比较该快照。
        int64_t wake_epoch = cxatomic_geti64(&mc->wake_epoch);
        if (!stopworld) {
            fiber* rungr = nilptr;
            rungr = crn_sched_get_ready_one(mc);
            if (rungr != nilptr) {
                int st = crn_sched_run_one(mc, rungr);
                if (st != finished) {
                    crn_procer_yield_commit(mc, rungr);
                }
                continue;
            }
	    // seems not run proper, disabled
            if (0 && rand() % 3 == 1) {
                rungr = crn_sched_get_glob_one(mc);
                if (rungr != 0) {
                    crn_machine_gradd(mc, rungr);
                    crn_machine_grtorunq(mc, rungr->id);
                    continue;
                }
            }
            if (crnunique_size(mc->runq) > 0) { continue; }
        }
        {
            int runqsz = crnunique_size(mc->runq);
            if (stopworld && runqsz == 0) {
                linfo("no task, parking... %d by %d\n", mc->id, stopworld);
            }else if (stopworld && runqsz > 0) {
                linfo("Have task, but stopworld... %d by %d\n", mc->id, stopworld);
            }
            // linfo("no task, parking... %d by %d\n", mc->id, stopworld);

            int rv = cxatomic_casint(&mc->parking, false, true);
            assert(rv == true);
            rv = pmutex_lock(&mc->pkmu);
            assert(rv==0);
            // 若 epoch 已变说明 signal 在快照之后到达，跳过等待直接重查；
            // 否则 cond_wait 会收到随后的 signal。此处只读 epoch，不调
            // crnunique_size()，避免 pkmu -> runq锁 与 netpoller 的
            // runq锁 -> GC锁、GC锁 -> pkmu 形成锁序环（曾致 main2 死锁）。
            if (cxatomic_geti64(&mc->wake_epoch) == wake_epoch) {
                rv = pcond_wait(&mc->pkcd, &mc->pkmu);
                assert(rv==0);
            }
            rv = cxatomic_casint(&mc->parking, true, false);
            assert(rv == true);
            pmutex_unlock(&mc->pkmu);
        }
        // sleep(3);
    }
}

bool __attribute__((no_instrument_function))
crn_in_procer() { return gcurmcid__ != 0 && gcurmcid__ != 2 && gcurmcid__ != 1; }

/* 当前线程是否正在执行某个 fiber：yield 回 machine loop 后 gcurgrid__ 归零。 */
bool __attribute__((no_instrument_function))
crn_in_fiber() { return gcurmcid__ != 0 && gcurgrid__ != 0; }

/* 是否正在 fiber guard/VEH 处理路径里（此时禁止任何旁路线程/yield）。 */
bool __attribute__((no_instrument_function))
crn_in_fault() { return crn_in_fault_handler != 0; }

// 在yield函数中，调用suspend之前调用
static int crn_fiber_mark_curstk_used(fiber* gr) {
    int used_stkmark = 0;
    int used_stksz = gr->stack.ssze - ((uint64_t)((void*)&used_stkmark) - (uint64_t)(gr->stack.sptr));
    used_stksz -= sizeof(int)*2;
    // lverb("curstk inuse grid=%d mcid=%d stksz=%d\n", gr->id, gr->mcid, used_stksz);
    if (used_stksz > gr->stack_max_used_size) {
        gr->stack_max_used_size = used_stksz;
    }
    // 记录本次 yield 的实际用量：GC stop-world 时据此判断能否 shrink，
    // 不能用 used_stksz（它是保守扫描 high-water，grow 后等于 committed）。
    cxatomic_setint((int*)&gr->stack_cur_used_size, used_stksz);
    if (used_stksz > gr->used_stksz) {
        int oldused = gr->used_stksz;
        gr->used_stksz = used_stksz;
        int usable = (int)gr->stack.ssze - (int)(gr->guardsize*2);
        int limit = usable * 3 / 4;
        if (oldused < limit && used_stksz >= limit) {
            lwarn("stack high grid=%d mcid=%d used=%d usable=%d size=%zu\n",
                  gr->id, gr->mcid, used_stksz, usable, gr->stack.ssze);
        }
    }
    // shrink 统一放到 GC stop-world（crn_gc_push_other_roots1）：
    // yield 路径上 shrink 会与 GC 栈扫描并发，mprotect 到 guard 会崩。
    return used_stksz;
}
int crn_procer_yield(int64_t fd, int ytype) {
    // check是否是procer线程
    if (gcurmcid__ == 0) {
        // linfo("maybe not procer thread %ld %d %s\n", fd, ytype, yield_type_name(ytype));
        // 应该不是 procer线程
        if (ytype == YIELD_TYPE_RECVFROM) {
            // assert(1==2);
        }
        return -1;
    }
    // linux only deadlock
    if (ytype == YIELD_TYPE_SLEEP || ytype == YIELD_TYPE_USLEEP || ytype == YIELD_TYPE_NANOSLEEP) {
        // for GC_collect_a_little -> usleep()
        extern int crn_gc_deadlock_detect1();
        if (cxatomic_getint(&crn_gc_states.stopworld)==1) {
            lwarn("stopworld little danger %d\n", fd);
            // bionic usleep() internally calls nanosleep(), which is also
            // intercepted by iohook and would yield again.  Call the real
            // nanosleep_f directly so the collector simply sleeps.
            int64_t v = fd > 0 ? fd : 0;
            int64_t ms = 0;
            switch (ytype) {
            case YIELD_TYPE_SLEEP: ms = v * 1000; break;
            case YIELD_TYPE_USLEEP: ms = v / 1000; break;
            case YIELD_TYPE_NANOSLEEP: ms = v / 1000000; break;
            default: ms = v / 1000; break;
            }
            crn_sleepms_nohook((int)ms);
            lwarn("stopworld little danger avoided %d\n", fd);
            return 0; // our sleep instead real caller
        }
    }

    // linfo("yield fd=%ld, ytype=%s(%d), mcid=%d, grid=%d\n", fd, yield_type_name(ytype), ytype, gcurmcid__, gcurgrid__);
    machine* mc = crn_machine_get(gcurmcid__);
    assert(mc != nilptr);
    fiber* gr = crn_fiber_getcur();
    assert(gr != nilptr);
    gr->pkreason = ytype;
    if (ytype == YIELD_TYPE_CHAN_RECV || ytype == YIELD_TYPE_CHAN_SEND ||
        ytype == YIELD_TYPE_CHAN_SELECT || ytype == YIELD_TYPE_CHAN_SELECT_NOCASE) {
    } else {
        mc->yinfo.seted = true;
        mc->yinfo.ismulti = false;
        mc->yinfo.ytype = ytype;
        mc->yinfo.fd = fd;
        // netpoller_yieldfd(fd, ytype, gr);
    }
    crn_fiber_mark_curstk_used(gr);
    crn_fiber_suspend(gr);
    return 0;
}
int crn_procer_yield_multi(int ytype, int nfds, const int64_t fds[], const int ytypes[]) {
    // check是否是procer线程
    if (gcurmcid__ == 0) {
        linfo("maybe not procer thread %d %d\n", nfds, ytype);
            // 应该不是 procer线程
            return -1;
    }
    // linfo("yield %d ytype=%s(%d), mcid=%d, grid=%d\n", nfds, yield_type_name(ytype), ytype, gcurmcid__, gcurgrid__);
    machine* mc = crn_machine_get(gcurmcid__);
    assert(mc != nilptr);
    fiber* gr = crn_fiber_getcur();
    assert(gr != nilptr);
    gr->pkreason = ytype;

    assert(nfds < (sizeof(mc->yinfo.ytypes)/sizeof(int)));
    int maxnfds = (int)(sizeof(mc->yinfo.ytypes)/sizeof(int)) - 1;
    if (nfds > maxnfds) { nfds = maxnfds; }
    assert(mc->yinfo.seted == false);
    mc->yinfo.seted = true;
    mc->yinfo.ismulti = true;
    mc->yinfo.ytype = ytype;
    mc->yinfo.nfds = nfds;

    for (int i = 0; i < nfds; i ++) {
        long fd = fds[i];
        int typ = ytypes[i];
        if (typ == YIELD_TYPE_CHAN_RECV || typ == YIELD_TYPE_CHAN_SEND ||
            typ == YIELD_TYPE_CHAN_SELECT || typ == YIELD_TYPE_CHAN_SELECT_NOCASE) {
            assert(1==2);
        } else {
            mc->yinfo.fds[i] = fds[i];
            mc->yinfo.ytypes[i] = ytypes[i];
            // netpoller_yieldfd(fd, ytype, gr);
        }
        linfo("myield nfds=%d ytype=%d fd=%d\n", nfds, typ, fds[i]);
        assert(typ < YIELD_TYPE_MAX);
    }
    crn_fiber_mark_curstk_used(gr);
    crn_fiber_suspend(gr);
    return 0;
}
// 在所有 machine 的 grs 表里按 grid 找 fiber 的现属 machine。
// 唤醒路径的迁移修配保持旧形态（读 gr->mcid），加一道范围校验：
// 上游 netpoller 的 claim/DYING 协议已把死 fiber 的唤醒挡在 resume 之
// 前，这里只剩迁移场景；极窄窗口（销毁竞态在途回调）读到已释放内存
// 的垃圾值时，范围校验直接丢弃——不再喂给 crn_machine_get 产生
// "mc not found" 刷屏。无锁：不再跨 machine 遍历 grs 表。
bool crn_procer_resume_prechk(void* gr_, int ytype, int grid, int mcid) {
    fiber* gr = (fiber*)gr_;
    fiber* curgr = crn_fiber_getcur();
    machine* mc = crn_machine_get(mcid);
    assert(mc != nilptr);
    fiber* gr2 = crn_machine_grget(mc, grid);
    if (gr2 != gr && gr != nilptr && gr->mcid != mcid) {
        // queued event carried a stale mcid because the fiber migrated;
        // the fiber's own mcid is authoritative
        int gmcid = gr->mcid;
        if (gmcid < 1 || gmcid > 99) {
            // 垃圾值（gr 可能是被竞态销毁的残留指针）：安全丢弃
            ldebug("Invalid gmcid=%d grid=%d mcid=%d stale wake\n", gmcid, grid, mcid);
            return false;
        }
        mcid = gmcid;
        mc = crn_machine_get(mcid);
        if (mc != nilptr) { gr2 = crn_machine_grget(mc, grid); }
    }
    if (gr2 != gr) {
        ldebug("Invalid gr %p=%p curid=%d %d\n", gr, gr2, grid);
        return false;
    }
    if (grid != gr->id || mcid != gr->mcid) {
        // sometimes resume from netpoller is too late, gr already gone
        ldebug("Invalid gr %p curid=%d %d\n", gr, gr->id, grid);
        return false;
    }
    return true;
}
void crn_procer_resume_one(void* gr_, int ytype, int grid, int mcid) {
    fiber* gr = (fiber*)gr_;
    fiber* curgr = crn_fiber_getcur();
    machine* mc = crn_machine_get(mcid);
    assert(mc != nilptr);
    fiber* gr2 = crn_machine_grget(mc, grid);
    if (gr2 != gr && gr != nilptr && gr->mcid != mcid) {
        // queued event carried a stale mcid because the fiber migrated;
        // the fiber's own mcid is authoritative. Without this the wakeup is
        // silently dropped below and the peer parks forever (lost wakeup).
        int gmcid = gr->mcid;
        if (gmcid < 1 || gmcid > 99) {
            // 垃圾值（gr 可能是被竞态销毁的残留指针）：安全丢弃
            ldebug("Invalid gmcid=%d grid=%d mcid=%d stale wake\n", gmcid, grid, mcid);
            return;
        }
        mcid = gmcid;
        mc = crn_machine_get(mcid);
        if (mc != nilptr) { gr2 = crn_machine_grget(mc, grid); }
    }
    if (gr2 != gr) {
        ldebug("Invalid gr %p=%p curid=%d %d\n", gr, gr2, grid);
        return;
    }
    if (grid != gr->id || mcid != gr->mcid) {
        // sometimes resume from netpoller is too late, gr already gone
        ldebug("Invalid gr %p curid=%d %d\n", gr, gr->id, grid);
        return;
    }

    ytype = (ytype == 0 ? gr->pkreason : ytype);
    // linfo("netpoller notify, ytype=%d(%s) %p, id=%d\n", ytype, yield_type_name(ytype), gr, gr->id);

    if (curgr != nilptr && gr->mcid == curgr->mcid) {
        crn_fiber_resume_same_thread(gr);
        // 相同machine线程的情况，要主动出让执行权。
        // 另外考虑是否只针对chan send/recv。
        crn_procer_yield(1001, YIELD_TYPE_TICK_WAKE);
    }else {
        crn_fiber_resume_xthread(gr, ytype);
    }
}
void crn_sched() {
    crn_procer_yield(1000, YIELD_TYPE_NANOSLEEP);
}

static
int __attribute__((no_instrument_function))
hashtable_cmp_int(const void *key1, const void *key2) {
    if (key1 == key2) return 0;
    else if((uintptr_t)(key1) > (uintptr_t)(key2)) return 1;
    else return -1;
}

corona* crn_get() { return gnr__;}
// save originals
typedef struct gcfunc_hooks {
	GC_push_other_roots_proc push_other_roots;
	void* start_proc;
	void* stop_proc;
	void* push_all_eager;
} gcfunc_hooks;
//extern gcfunc_hooks crn_gc_funcs;
static gcfunc_hooks crngc_funcs;

// 主线程（main2）装了 sigaltstack。GC 若停在 altstack 上，Linux 版 BDWGC
// 只扫 altstack（上游 pthread_stop_world.c 的 FIXME），因此需显式补扫主
// 线程普通栈。init 时记录栈底与栈顶，整段扫描：保守多保留优于漏根。
static void* g_main_stk_top = 0;
static void* g_main_stk_lo = 0;
// fix main thread alterstack and gc scan
#if !defined(_WIN32)
static pthread_t g_main_pthread;
static int g_main_pthread_valid = 0;
#endif

// FIXME 导致过早回收？？？
// this callback function run on stoped world
// dont alloc memory on heap in this function, or maybe hang for malloc related deadlock
static
void crn_gc_push_other_roots1(void) {
    corona* nr = crn_get();
    // stop-world 下所有线程已暂停；默认 GC_push_all_stacks 用 stack_end
    // 与当前 SP 组成 [lo,hi) 扫描区间。切换路径不再 setbottom，必须在扫描
    // 之前把每条线程当前 running fiber（无 fiber 时 pthread 栈）的栈顶写进 GC。
    if (nr != nilptr && nr->inited != false) {
        for (int i = 1; i <= 5; i++ ) {
            machine* mc = crn_machine_get_nolk(i); // nolk is safe for this func called from gclock section
            if (mc == 0 || mc->gchandle == 0) continue;
            if (mc->curgr != 0) {
                GC_set_stackbottom(mc->gchandle, &mc->curgr->mystksb);
            } else if (mc->stksb.mem_base != 0) {
                GC_set_stackbottom(mc->gchandle, &mc->stksb);
            }
        }
        // 主线程被 GC suspend 在 altstack 上时，Linux BDWGC 只扫 altstack，
        // 跳过主线程普通栈。收集线程可能是 corona machine/fiber，也可能是
        // 普通 V spawn pthread（此时 gcurmcid__ == 0）；只要收集线程不是
        // 主线程自身，都必须显式补扫主线程普通栈。
#if !defined(_WIN32)
        if (g_main_pthread_valid
            && !pthread_equal(pthread_self(), g_main_pthread)
            && g_main_stk_lo != 0 && g_main_stk_top != 0
            && (char*)g_main_stk_top > (char*)g_main_stk_lo) {
            GC_push_all_eager(g_main_stk_lo, g_main_stk_top);
        }
#endif
    }
    if (crngc_funcs.push_other_roots != 0) { crngc_funcs.push_other_roots(); }
    if (nr == nilptr) return;
    if (nr != nilptr && nr->inited == false) return;
    // if (gcurmcid__ != 0) return;

    // linfo2("tid=%d mcid=%d\n", crn_gettid(), gcurmcid__);
    int grcnt = 0;
    int executing_cnt = 0;
    extern HashTable* crnmap_getraw(crnmap* table);
    for (int i = 1; i <= 5; i++ ) {
        machine* mc = crn_machine_get_nolk(i); // nolk is safe for this func called from gclock section
        // linfo2("%d %p\n", i, mc);
        if (mc == 0) continue;
        // GC 信号走 altstack 后，被停的线程 BDWGC 只扫 altstack；
        // 这里显式补扫机器 pthread 栈上的 scheduler/libc 帧。
        // self 线程由默认扫描覆盖（lo 是真实 SP），跳过省成本。
        if (mc->id != gcurmcid__ && mc->stk_lo != 0 && mc->stk_size != 0) {
            char* top = (char*)mc->stksb.mem_base;
            char* lo  = (char*)mc->stk_lo;
            if (top == 0) top = lo + mc->stk_size;
            if (top > lo) {
                size_t win = 512 * 1024; // scheduler/libc 帧远小于 512K
                char* start = ((size_t)(top - lo) > win) ? top - win : lo;
                GC_push_all_eager(start, top);
            }
        }
        if (mc->grs == 0) continue;
        HashTable* htobj = crnmap_getraw(mc->grs);
        HashTableIter htiter;
        hashtable_iter_init(&htiter, htobj);
        TableEntry *entry = nilptr;
        while (hashtable_iter_next(&htiter, &entry) != CC_ITER_END) {
            fiber* gr = entry->value;
            // GC 信号走 altstack 后，BDWGC 对停在 altstack 的线程只扫
            // altstack；这里显式 push 每个 fiber 的真实栈（含 curgr）。
            // stop-world 已生效，shrink 在本函数 push 之后做，安全。
            // GC thread reads a fiber-side written field: use atomic read
            // to avoid the (benign) data race UB; read once and reuse
            int grstate = cxatomic_getint((int*)&gr->state);
            executing_cnt += grstate == executing ? 1 : 0;

            int used = cxatomic_getint((int*)&gr->used_stksz);
            // shrink 会把 committed 调小；used_stksz 可能仍是 shrink 前的
            // 较大值。扫描起点不能低于当前 guard，否则 GC_push_all_eager
            // 会读到 PROT_NONE 的 guard/reserve。
            size_t committed = (gr->stksz > gr->guard_off + gr->guardsize)
                             ? gr->stksz - gr->guard_off - gr->guardsize : 0;
            if (gr == mc->curgr) {
                if (mc->id == gcurmcid__) continue; // self 由默认扫描覆盖
                used = (int)committed;              // 运行中 fiber 扫满保留区
            }
            if (used <= 0) used = (int)committed;
            if (used > (int)committed) used = (int)committed;
            if (used <= 0) continue;
            if (used > (int)gr->stack.ssze) used = (int)gr->stack.ssze;

            void* stkbtm = gr->mystksb.mem_base;
            void* stktop = (void*)((uintptr_t)stkbtm - used);
            ssize_t stksz = (ssize_t)stkbtm - (ssize_t)stktop;

            // linfo2("i/j=%d/%d id=%d state=%d(%s) pkrs=%d(%s) gr=%p\n",
            //       i, j, gr->id, (int)gr->state, grstate2str(gr->state),
            //       gr->pkreason, yield_type_name(gr->pkreason), gr);
            // linfo2("stkinfo top=%p btm=%p szo=%ld szr=%ld\n", stktop, stkbtm, gr->stack.ssze, stksz);
            // GC_remove_roots(gr->stack.sptr, gr->stack.sptr + 1);
            // GC_add_roots(gr->stack.sptr, ((void*)((uintptr_t)gr->stack.sptr) + 130000));
            GC_push_all_eager(stktop, stkbtm);
#ifdef CORO_LIBCO89
            // libco 把寄存器上下文保存在栈底 handle 页，[top-used, top) 覆盖不到；
            // 必须把它也作为根，否则寄存器里唯一的指针会被提前回收。
            GC_push_all_eager(gr->stkptr, (char*)gr->stkptr + gr->guardsize);
#endif
            // GC_push_all_eager(stktop, stkbtm); // enable after setbottom works
            // stop-world 下该 fiber 已停、栈稳定，可以安全 shrink。
            // 但运行中的 curgr（被 suspend 停在递归中途）stack_cur_used_size
            // 仍是上次 yield 的过期值，按它缩会把活跃栈帧 madvise 清零
            // （canary 被破坏）；只有已 park 的 fiber 用量才准确。
            if (gr != mc->curgr) {
                int cur = cxatomic_getint((int*)&gr->stack_cur_used_size);
                if (cur > 0) crn_stack_try_shrink(gr, cur);
            }
        }
    }
    // linfo2("tid=%d mchs=%d grs=%d runcnt=%d\n", crn_gettid(), 3, grcnt, executing_cnt);
}
static void crn_gc_push_other_roots2() {
    corona* nr = crn_get();
    if (nr == nilptr || (nr != nilptr && nr->inited == false)) return;
    // if (gcurmcid__ != 0) return;

    linfo2("tid=%d mcid=%d\n", crn_gettid(), gcurmcid__);
}

// check is all parking
static bool crn_machine_all_parking(int nochkid) {
    bool allpark = true;
    for (int i = 3; i <= 5; i++ ) {
        if (i == nochkid) { continue; }
        machine* mc = crn_machine_get_nolk(i);
        // linfo2("mcid=%d mc=%p pk=%d\n", i, mc, mc->parking);
        if (cxatomic_getint(&mc->parking) == true) {
            continue;
        }
        int lkcnt = cxatomic_getint(&mc->wantgclock);
        if (lkcnt > 0) {
            linfo2("wantgclock, as safepoint %d %d\n", i, lkcnt);
        }else{
            allpark = false;
            break;
        }
    }
    return allpark;
}

static void crn_machine_check_allpark() {
    corona* nr = crn_get();
    if (nr == nilptr || (nr != nilptr && nr->inited == false)) return;
    int nochkid = gcurmcid__;
    if (nochkid != 0) {
        // linfo2("wow machine thread gc %d\n", nochkid);
    }

    // unlock here maybe cause another collect enter
    // GC_alloc_unlock();
    for (int i = 3; i <= 5; i++ ) {
        if (i == nochkid) { continue; }
        machine* mc = crn_machine_get_nolk(i);
        if (mc == 0) {
            linfo2("mchssz = %d\n", crnmap_size(nr->mchs));
            assert(mc != nilptr);
            break;
        }
    }

    // why need care allpark, it should works both
    int first_log_wait_too_long = 0;
    time_t btime = time(0);
    for(int i = 0;; i++) {
        bool allpark = crn_machine_all_parking(nochkid);
        if (allpark) {
            // linfo2("allpark good %d\n", allpark);
        }else{
            if (i == 0) {
                linfo2("not allpark bad %d\n", allpark);
            }
        }
        time_t nowt = time(0);
        if (!allpark) {
            /* if (i > 9) { */
            /*     linfo2("go on gc anyway %d\n", i); */
            /*     break; */
            /* } */
            if (nowt-btime >= 3) {
                // maybe in calling GC_malloc, which has mutex lock
                if (first_log_wait_too_long == 0) {
                    first_log_wait_too_long = 1;
                    linfo2("wait too long for all parking %d %d %d\n", nochkid, nowt-btime, i);
                }
                // assert(1==2);
                // break;
            }
            if (nowt-btime >= 5) {
                // it's danger, but still break to continue
                linfo2("wait too long for all parking %d %d %d - danger\n", nochkid, nowt-btime, i);
                break;
            }
            extern int (*usleep_f)(useconds_t usec);
            usleep_f(1000*10); // 10ms
            // usleep_f(1000*1000); // 10ms
            continue;
        }

        if (allpark) {
            if (i > 0) {
                linfo2("finally waited parking %d %d\n", i, nowt-btime);
            }
            break;
        }
        // break;
    }

    for (int i = 3; i <= 5; i++ ) {
    }
    // GC_alloc_lock();
}
static void crn_gc_start_proc() {
    // linfo2("gc start %d\n", crn_gettid());
    corona* nr = crn_get();
    if (nr == nilptr || (nr != nilptr && nr->inited == false)) return;
    int rv = cxatomic_casint(&nr->stopworld,0,1);
    if (rv == false) {
    }
    assert(rv == true);
    int nochkid = gcurmcid__;
    if (nochkid != 0) {
        // linfo2("wow machine thread gc %d\n", nochkid);
    }

    // crn_machine_check_allpark();
}
static void crn_gc_stop_proc() {
    // linfo2("gc finished %d\n", crn_gettid());
    corona* nr = crn_get();
    if (nr == nilptr || (nr != nilptr && nr->inited == false)) return;
    int nochkid = gcurmcid__;

    // GC_alloc_unlock();
    for (int i = 3; i <= 5; i++ ) {
        if (i == nochkid) { continue; }
        machine* mc = crn_machine_get_nolk(i);
        if (mc == nilptr) {
            linfo2("mchssz = %d\n", crnmap_size(gnr__->mchs));
            assert(mc != nilptr);
            break;
        }
    }
    // GC_alloc_lock();

    int rv = cxatomic_casint(&nr->stopworld,1,0);
    assert(rv == true);

    // try active procer
    for (int i = 1; i <= 5; i++ ) {
        if (i == 2) { continue; }
        machine* mc = crn_machine_get_nolk(i);
        if (mc == nilptr) {
            linfo2("mchssz = %d\n", crnmap_size(gnr__->mchs));
            assert(mc != nilptr);
        }else{
            if (mc->parking) {
                crn_machine_signal(mc);
            }
        }
    }
}

// 诊断用：GC 锁内不能调 snprintf/linfo，手写 itoa + write。
static int crn_diag_itoa(char* b, int v) {
    char t[12]; int m = 0; int neg = 0;
    if (v < 0) { neg = 1; v = -v; }
    if (v == 0) { t[m++] = '0'; }
    while (v > 0 && m < 11) { t[m++] = (char)('0' + v % 10); v /= 10; }
    int n = 0;
    if (neg) b[n++] = '-';
    while (m > 0) b[n++] = t[--m];
    return n;
}

// 诊断：GC 锁内读取 /proc（open/read/close 均为 syscall，无 malloc）。
static int crn_diag_readfile(const char* path, char* buf, int cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int n = (int)read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) n = 0;
    buf[n] = 0;
    return n;
}
static void crn_diag_path(char* dst, const char* a, int num, const char* b) {
    int n = 0;
    while (*a) dst[n++] = *a++;
    n += crn_diag_itoa(dst + n, num);
    while (*b) dst[n++] = *b++;
    dst[n] = 0;
}
static int crn_diag_hex(char* b, uintptr_t v) {
    const char* hx = "0123456789abcdef";
    char t[2 * sizeof(uintptr_t)]; int m = 0;
    if (v == 0) { b[0]='0'; return 1; }
    while (v > 0 && m < (int)sizeof(t)) { t[m++] = hx[v & 0xf]; v >>= 4; }
    int n = 0;
    b[n++]='0'; b[n++]='x';
    while (m > 0) b[n++] = t[--m];
    return n;
}

// handler func split out, compared to v1
static
void crn_gc_on_collection_event2(GC_EventType evty) {
    if (cxatomic_getint(&crn_gc_states.stopworld)==1 ) {
        // cannot use linfo or deadlock often
    // printf("onclctev2: %d=%s, oldev=%d=%s, mcid=%d\n", evty, crn_gc_event_name(evty), crn_gc_states.eventno, crn_gc_event_name(crn_gc_states.eventno), gcurmcid__);
    }else{
    ldebug("%d=%s mcid=%d\n", evty, crn_gc_event_name(evty), gcurmcid__);
    }

    int rv = 0;
    bool bv = false;
    crn_gc_states.eventno = evty;
    switch (evty) {
    case GC_EVENT_START: /* COLLECTION */
    bv = cxatomic_casint(&crn_gc_states.incollect, 0, 1); assert(bv);
    crn_gc_start_proc();
    break;
    case GC_EVENT_MARK_START:
    break;
    case GC_EVENT_MARK_END:
    break;
    case GC_EVENT_RECLAIM_START:
    break;
    case GC_EVENT_RECLAIM_END:
    break;
    case GC_EVENT_END: /* COLLECTION */
    bv = cxatomic_casint(&crn_gc_states.incollect, 1, 0); assert(bv);
    crn_gc_stop_proc();
    break;
    case GC_EVENT_PRE_STOP_WORLD: /* STOPWORLD_BEGIN */
    bv = cxatomic_casint(&crn_gc_states.stopworld, 0, 1); assert(bv);
    struct timespec swt0, swt1;
    clock_gettime(CLOCK_MONOTONIC, &swt0);
    int b0[6] = {0}, d0[6] = {0};
    for (int mcid = 1; mcid <= 5; mcid++) {
        machine* m0 = crn_machine_get_nolk(mcid);
        if (m0 != nilptr) { b0[mcid] = m0->sw_begin; d0[mcid] = m0->sw_end; }
    }
    bool still = true;
    for (int i = 0; i < 500; i++) {
        bool switching = false;
        for (int mcid = 1; mcid <= 5; mcid++) {
            machine* mc = crn_machine_get_nolk(mcid);
            if (mc != nilptr && cxatomic_getint(&mc->switching) != 0) {
                switching = true;
                break;
            }
        }
        if (!switching) { still = false; break; }
        crn_sleepms_nohook(2); // ~2ms
    }
    // 诊断：等待超时仍未收敛。GC 锁内不能用 linfo，直接 write 机器号+计数。
    if (still) {
        int bm = 0, bv = 0, bp = 0, bg = 0, bs = -1, bk = -1;
        for (int mcid = 1; mcid <= 5; mcid++) {
            machine* mc2 = crn_machine_get_nolk(mcid);
            if (mc2 != nilptr) {
                int v = cxatomic_getint(&mc2->switching);
                if (v != 0) {
                    bm = mcid; bv = v; bp = (int)mc2->parking;
                    fiber* fg = mc2->curgr;
                    if (fg != nilptr) {
                        bg = fg->id;
                        bs = crn_fiber_getstate(fg);
                        bk = fg->pkreason;
                    }
                    break;
                }
            }
        }
        char b[256]; int n = 0;
        b[n++]='S'; b[n++]='W'; b[n++]='T'; b[n++]='O';
        b[n++]=' '; b[n++]='m'; b[n++]='=';
        n += crn_diag_itoa(b + n, bm);
        b[n++]=' '; b[n++]='v'; b[n++]='=';
        n += crn_diag_itoa(b + n, bv);
        b[n++]=' '; b[n++]='p'; b[n++]='=';
        n += crn_diag_itoa(b + n, bp);
        b[n++]=' '; b[n++]='g'; b[n++]='=';
        n += crn_diag_itoa(b + n, bg);
        b[n++]=' '; b[n++]='c'; b[n++]='=';
        n += crn_diag_itoa(b + n, (int)gcurmcid__);
        b[n++]=' '; b[n++]='s'; b[n++]='=';
        n += crn_diag_itoa(b + n, bs);
        b[n++]=' '; b[n++]='k'; b[n++]='=';
        n += crn_diag_itoa(b + n, bk);
        clock_gettime(CLOCK_MONOTONIC, &swt1);
        long ems = (swt1.tv_sec - swt0.tv_sec) * 1000L
                 + (swt1.tv_nsec - swt0.tv_nsec) / 1000000L;
        b[n++]=' '; b[n++]='e'; b[n++]='=';
        n += crn_diag_itoa(b + n, (int)ems);
        b[n++]=' '; b[n++]='h'; b[n++]='m'; b[n++]='=';
        n += crn_diag_hex(b + n, (uintptr_t)crnmap_mu_addr(gnr__->mchs));
        b[n++]=' '; b[n++]='h'; b[n++]='c'; b[n++]='=';
        n += crn_diag_hex(b + n, (uintptr_t)corowp_mu_addr());
        b[n++]=' '; b[n++]='c'; b[n++]='t'; b[n++]='=';
        n += crn_diag_itoa(b + n, (int)crn_gettid());
        b[n++]='\n';
        crn_write_stderr(b, (size_t)n);
        // 诊断：全部 machine 的 switching/begin/end 快照，定位是否有真泄漏
        // 或 wide-hold（执行期 v==1）。GC 锁内保持 write+itoa，无分配。
        for (int mcid = 1; mcid <= 5; mcid++) {
            machine* m3 = crn_machine_get_nolk(mcid);
            if (m3 == nilptr) continue;
            int mv = cxatomic_getint(&m3->switching);
            int mb = m3->sw_begin;
            int md = m3->sw_end;
            int mg = (m3->curgr != nilptr) ? m3->curgr->id : 0;
            int ms = (m3->curgr != nilptr) ? crn_fiber_getstate(m3->curgr) : -1;
            int mp = (int)m3->parking;
            int mq = m3->sw_site;
            int mrf = m3->sw_rf;
            int mtid = m3->tid;
            int* mw = (int*)crnmap_mu_addr(gnr__->mchs);
            int mlk = mw[0];
            int mown = mw[2];
            int mb0 = m3->sw_begin - b0[mcid];
            int md0 = m3->sw_end - d0[mcid];
            char stc = '?';
            char wbuf[48]; wbuf[0] = 0;
            char ybuf[64]; ybuf[0] = 0;
            char oyb[64]; oyb[0] = 0;
            char ostc = '?';
            if (mv != 0 && m3->tid > 0) {
                char p[64], sb[256];
                crn_diag_path(p, "/proc/self/task/", m3->tid, "/stat");
                if (crn_diag_readfile(p, sb, sizeof sb) > 0) {
                    char* rp = strrchr(sb, ')');
                    if (rp != nilptr && rp[1] == ' ') stc = rp[2];
                }
                crn_diag_path(p, "/proc/self/task/", m3->tid, "/wchan");
                if (crn_diag_readfile(p, wbuf, sizeof wbuf) > 0) {
                    for (int z = 0; wbuf[z] != 0; z++) {
                        if (wbuf[z] == '\n') { wbuf[z] = 0; break; }
                    }
                    if (wbuf[0] == 0) { wbuf[0]='-'; wbuf[1]=0; }
                } else { wbuf[0]='-'; wbuf[1]=0; }
                crn_diag_path(p, "/proc/self/task/", m3->tid, "/syscall");
                if (crn_diag_readfile(p, ybuf, sizeof ybuf) > 0) {
                    for (int z = 0; ybuf[z] != 0; z++) {
                        if (ybuf[z] == '\n') { ybuf[z] = 0; break; }
                    }
                }
                if (mown > 0 && mown != m3->tid) {
                    char sb2[256];
                    crn_diag_path(p, "/proc/self/task/", mown, "/stat");
                    if (crn_diag_readfile(p, sb2, sizeof sb2) > 0) {
                        char* rp = strrchr(sb2, ')');
                        if (rp != nilptr && rp[1] == ' ') ostc = rp[2];
                    }
                    crn_diag_path(p, "/proc/self/task/", mown, "/syscall");
                    if (crn_diag_readfile(p, oyb, sizeof oyb) > 0) {
                        for (int z = 0; oyb[z] != 0; z++) {
                            if (oyb[z] == '\n') { oyb[z] = 0; break; }
                        }
                    }
                }
            }
            char c[600]; int q = 0;
            c[q++]='M'; c[q++]=' '; c[q++]='i'; c[q++]='d'; c[q++]='=';
            q += crn_diag_itoa(c + q, mcid);
            c[q++]=' '; c[q++]='v'; c[q++]='=';
            q += crn_diag_itoa(c + q, mv);
            c[q++]=' '; c[q++]='b'; c[q++]='=';
            q += crn_diag_itoa(c + q, mb);
            c[q++]=' '; c[q++]='d'; c[q++]='=';
            q += crn_diag_itoa(c + q, md);
            c[q++]=' '; c[q++]='B'; c[q++]='=';
            q += crn_diag_itoa(c + q, mb0);
            c[q++]=' '; c[q++]='E'; c[q++]='=';
            q += crn_diag_itoa(c + q, md0);
            c[q++]=' '; c[q++]='q'; c[q++]='=';
            q += crn_diag_itoa(c + q, mq);
            c[q++]=' '; c[q++]='f'; c[q++]='=';
            q += crn_diag_itoa(c + q, mrf);
            c[q++]=' '; c[q++]='t'; c[q++]='=';
            q += crn_diag_itoa(c + q, mtid);
            c[q++]=' '; c[q++]='l'; c[q++]='k'; c[q++]='=';
            q += crn_diag_itoa(c + q, mlk);
            c[q++]=' '; c[q++]='o'; c[q++]='w'; c[q++]='n'; c[q++]='=';
            q += crn_diag_itoa(c + q, mown);
            c[q++]=' '; c[q++]='g'; c[q++]='=';
            q += crn_diag_itoa(c + q, mg);
            c[q++]=' '; c[q++]='s'; c[q++]='=';
            q += crn_diag_itoa(c + q, ms);
            c[q++]=' '; c[q++]='p'; c[q++]='=';
            q += crn_diag_itoa(c + q, mp);
            c[q++]=' '; c[q++]='s'; c[q++]='t'; c[q++]='=';
            c[q++]=stc;
            c[q++]=' '; c[q++]='w'; c[q++]='=';
            for (int z = 0; wbuf[z] != 0 && q < 150; z++) c[q++]=wbuf[z];
            c[q++]=' '; c[q++]='y'; c[q++]='=';
            for (int z = 0; ybuf[z] != 0 && q < 380; z++) c[q++]=ybuf[z];
            c[q++]=' '; c[q++]='O'; c[q++]='s'; c[q++]='t'; c[q++]='=';
            c[q++]=ostc;
            c[q++]=' '; c[q++]='O'; c[q++]='y'; c[q++]='=';
            for (int z = 0; oyb[z] != 0 && q < 540; z++) c[q++]=oyb[z];
            c[q++]='\n';
            crn_write_stderr(c, (size_t)q);
        }
    }
    break;
    case GC_EVENT_POST_STOP_WORLD: /* STOPWORLD_END */
    bv = cxatomic_casint(&crn_gc_states.stopworld2, 0, 1); assert(bv);
    break;
    case GC_EVENT_PRE_START_WORLD: /* STARTWORLD_BEGIN */
    bv = cxatomic_casint(&crn_gc_states.stopworld2, 1, 0); assert(bv);
    break;
    case GC_EVENT_POST_START_WORLD: /* STARTWORLD_END */
    bv = cxatomic_casint(&crn_gc_states.stopworld, 1, 0); assert(bv);
    break;
    case GC_EVENT_THREAD_SUSPENDED:
    break;
    case GC_EVENT_THREAD_UNSUSPENDED:
    break;
    default: assert(0); // should no others
    }
}

// GC_collection_in_progress() check but not exported

static
void crn_gc_on_collection_event(GC_EventType evty) {
    assert(0);
    // linfo2("%d=%s mcid=%d\n", evty, crn_gc_event_name(evty), gcurmcid__);
    corona* nr = crn_get();
    if (nr == nilptr || (nr != nilptr && nr->inited == false)) return;

    // GC_alloc_unlock();
    if (evty == GC_EVENT_PRE_STOP_WORLD) {
        linfo2("%d %d\n", evty, crn_gettid());
        for (int i = 3; i <= 5; i++ ) {
            machine* mc = crn_machine_get(i);
            if (mc == 0) {
                linfo2("mchssz = %d\n", crnmap_size(nr->mchs));
                break;
            }
        }

        bool allpark = true;

        /* for (;;) { */
        /*     for (int i = 3; i <= 5; i++ ) { */
        /*         machine* mc = crn_machine_get(i); */
        /*         linfo2("%d %p %d\n", i, mc, mc->parking); */
        /*         if (mc->parking == false) { */
        /*             allpark = false; */
        /*             break; */
        /*         } */
        /*     } */
        /*     if (!allpark) { */
        /*         usleep(100*1000); */
        /*     }else{ */
        /*         break; */
        /*     } */
        /* } */
    } else if (evty == GC_EVENT_POST_STOP_WORLD) {
        // here call is equal to GC_set_push_other_roots() callback call
        // seems not equal: when call push other roots1 here, seems gc collectc fine
        // but if use GC_set_push_other_roots, seems gc collected shouldn't collect memory
        // crn_gc_push_other_roots1();

        for (int i = 3; i <= 5; i++ ) {
            machine* mc = crn_machine_get(i);
            if (mc == 0) {
                linfo2("mchssz = %d\n", crnmap_size(gnr__->mchs));
                break;
            }
            if (mc->parking == true) {
                continue;
            }
            linfo2("needed reset stkbtm? %d %p\n", i, mc->curgr);
            if (mc->curgr == nilptr) {
                continue;
            }
            linfo2("needed reset stkbtm? %d %p\n", i, mc->curgr);
        }
    } else if (evty == GC_EVENT_PRE_START_WORLD) {
        for (int i = 3; i <= 5; i++ ) {
            machine* mc = crn_machine_get(i);
            if (mc == 0) {
                linfo2("mchssz = %d\n", crnmap_size(gnr__->mchs));
                break;
            }
        }
    } else if (evty == GC_EVENT_POST_START_WORLD) {
    } else if (evty == GC_EVENT_END) {
        linfo2("gc finished %d\n", 0);
    }
    // GC_alloc_lock();
}
static
void crn_gc_on_thread_event(GC_EventType evty, void* thid) {
    linfo2("%d=%s %p\n", evty, crn_gc_event_name(evty), thid);
    corona* nr = crn_get();
    if (nr == nilptr || (nr != nilptr && nr->inited == false)) return;
}

void crn_pre_gclock_proc(const char* funcname) {
    // linfo("hohoo %d\n", gcurmcid__);
    if (gcurmcobj == nilptr) return;

    for(int i = 0; ; i++) {
        int v = cxatomic_getint(&gcurmcobj->wantgclock);
        assert(v >= 0);
        int rv = cxatomic_casint(&gcurmcobj->wantgclock, v, v+1);
        if (rv == false && i > 9) {
            assert(rv == true);
        }
        if (rv == true) break;
    }

}
void crn_post_gclock_proc(const char* funcname) {
    // linfo("hohoo %d\n", gcurmcid__);
    if (gcurmcobj == nilptr) return;

    for(int i = 0; ; i++) {
        int v = cxatomic_getint(&gcurmcobj->wantgclock);
        assert(v > 0);
        int rv = cxatomic_casint(&gcurmcobj->wantgclock, v, v-1);
        if (rv == false && i > 9) {
            assert(rv == true);
        }
        if (rv == true) break;
    }

}

void crn_dump_fibers() {
    linfo2("dumping %d\n", 0);
    extern HashTable* crnmap_getraw(crnmap* table);
    struct timeval nowt;
    gettimeofday(&nowt, nilptr);
    int grcnt = 0;
    for (int i = 1; i <= 5; i++ ) {
        if (i == 2) { continue; }
        machine* mc = crn_machine_get(i);
        if (mc == 0) {
            linfo2("mchssz = %d\n", crnmap_size(gnr__->mchs));
            break;
        }

        HashTable* ht = crnmap_getraw(mc->grs);

        TableEntry* entry;
        HashTableIter hashtable_iter_53d46d2a04458e7b;
        hashtable_iter_init(&hashtable_iter_53d46d2a04458e7b, ht);
        while (hashtable_iter_next(&hashtable_iter_53d46d2a04458e7b, &entry) != CC_ITER_END) {
            grcnt ++;
            fiber* gr = entry->value;
            linfo2("mc/gr=%d/%d state=%d(%s) pkreason=%d(%s) pktime=%d hclock=%d\n",
                   i, gr->id, gr->state, grstate2str(gr->state), gr->pkreason,
                   yield_type_name(gr->pkreason), nowt.tv_sec-gr->pktime.tv_sec,
                   gr->hclock == nilptr ? 0 : 1);
        }
        linfo2("mc=%d pk=%d runq=%d\n", i, mc->parking, crnunique_size(mc->runq));
    }
    linfo2("grcnt=%d\n", grcnt);
}

#ifdef SIGPIPE
static void crn_ignore_signal(int signo) {
    /* 这里只忽略信号并计数，不打日志：日志路径最终会 write(2)，
     * 若 stderr 是坏管道，write() 返回 EPIPE 会再次投递 SIGPIPE，
     * handler 再打日志就形成自激忙循环；此外日志里的 snprintf/stdio
     * 和锁都不是 async-signal-safe。 */
    if (gnr__ != nilptr) { gnr__->instats.sigpipe_errcnt++; }
    // linfo2("catched signal and ignored %d\n", signo);
    (void)signo;
}
#endif

#include "gcsp_corrector.c"

bool gcinited = false;
static
void crn_init_intern() {
#if !defined(_WIN32)
    g_main_pthread = pthread_self();
    g_main_pthread_valid = 1;
#endif
    // extern void crn_dump_libc_plt(); crn_dump_libc_plt();
    // extern int install_hook_function(); install_hook_function();
    // exit(-1);
    // 页大小必须在任何 fiber/machine 线程创建前确定
    crn_pagesize_init();
    srand(time(0));
    crn_loglvl_forenv();
    extern void (*crn_pre_gclock_fn)();
    extern void (*crn_post_gclock_fn)();
    crn_pre_gclock_fn = crn_pre_gclock_proc;
    crn_post_gclock_fn = crn_post_gclock_proc;

    #ifdef __APPLE__
    #elif __ANDROID__ || __BIONIC__
    #else
    // GC_set_sp_corrector(crn_sp_corrector);
    // assert(GC_get_sp_corrector()!=0);
    // C-min: stack bottom 指向 fiber 栈后，sp_corrector 会把 fiber SP 钳回
    // pthread 栈区间，制造非法 [lo,hi) 并让 GC_mark_from 崩溃；保持默认关闭。
    // 栈边界缓存仍预热，保留给其他依赖该缓存的路径。
    crn_sp_cache_self();
    #endif
    crn_gc_set_nprocs(1); // GC_NPROCS=1
    // GC_set_find_leak(1);
    GC_set_finalize_on_demand(0);
    GC_set_free_space_divisor(50); // default 3
    GC_set_dont_precollect(1);
    GC_set_dont_expand(1);
    GC_set_force_unmap_on_gcollect(1); // default 1
    /* GC_enable_incremental(); */
    // GC_set_rate(5);
    // GC_set_all_interior_pointers(1);
    // TODO
    // GC_set_push_other_roots(crn_gc_push_other_roots1); // run in which threads?
    extern void GC_set_start_callback(void(*fn)());
    // GC_set_start_callback(crn_gc_start_proc);
    // GC_set_stop_func(crn_gc_stop_proc);
    GC_set_on_collection_event(crn_gc_on_collection_event2);
    // GC_set_on_thread_event(crn_gc_on_thread_event);
    GC_allow_register_threads();
    // GC_use_threads_discovery(); // depcreated
    if (!GC_is_init_called()) { GC_INIT(); }
    assert(GC_is_init_called()>0);
    // Keep BDWGC's default callback (pthread stacks) when replacing it.
    crngc_funcs.push_other_roots = GC_get_push_other_roots();
    GC_set_push_other_roots(crn_gc_push_other_roots1);
    // linfo("main thread registered: %d\n", GC_thread_is_registered()); // yes
    // linfo("gcfreq=%d\n", GC_get_full_freq()); // 19
    // GC_set_full_freq(5);
    // struct GC_stack_base stksb;
    // GC_get_stack_base(&stksb);
    // GC_register_my_thread(&stksb);
    gcinited = true;

    // log init here
    // signal(SIGPIPE, SIG_IGN);
#ifdef SIGPIPE
    signal(SIGPIPE, crn_ignore_signal);
#endif
    // signal(SIGPWR, crn_ignore_signal);
    // fiber guard page 溢出检测；必须在 machine 线程创建前安装
    if (!rtsets->use_libsigsegv) { crn_fault_detect_init(); }
#if !defined(_WIN32)
    // 主线程（main2）已装 sigaltstack；先注册给 GC，再打开 SA_ONSTACK，
    // 避免中途被停在未注册的 altstack 上时把 [altstack_sp, 主栈顶) 当一条
    // 超长栈扫描（跨 libc/vvar 崩溃）。
    crn_gc_register_altstack_self();
    // 记录主线程普通栈范围（栈底到栈顶），供 altstack 场景补扫使用。
    {
        void* lo = 0; size_t sz = 0;
        if (thread_getstack(pthread_self(), &lo, &sz) == 0) {
            g_main_stk_top = (char*)lo + sz;
            g_main_stk_lo = lo;
        }
    }
    // guard page 附近建不了 signal frame，GC suspend/restart 都改走备用栈
    crn_gc_signals_onstack();
#endif
    netpoller_use_threads();
}

corona* crn_new() {

    if (gnr__) {
        linfo("wtf...%d\n",1);
        return gnr__;
    }
    crn_init_intern();
           log_set_mutex();
    // GC_disable();

    corona* nr = (corona*)crn_gc_malloc(sizeof(corona));
    pmutex_init(&nr->initmu, nilptr);
    pcond_init(&nr->initcd, nilptr);
    nr->mths = crnmap_new_uintptr();
    nr->mchs = crnmap_new_uintptr();
    nr->rtsets = rtsets;

    nr->gridno = 12;
    nr->inuseids = crnmap_new_uintptr();
    nr->np = netpoller_new();

#if !defined(_WIN32)
    if (nr->rtsets->use_libsigsegv) {
	sigsegv_init(&nr->sigdpt);
	int rv = sigsegv_install_handler(crn_global_fault_handler);
	assert(rv==0);
	rv = stackoverflow_install_handler(crn_global_so_handler, crn_sigso_altstack, SIGSTKSZ);
	assert(rv==0);
    }
#endif

    assert(gnr__ == nilptr);
    gnr__ = nr;
    return nr;
}


typedef struct crn_stats_snap {
    int nact;
    int totmem;
    int maxstk;
} crn_stats_snap;

static int crn_stats_snap_cb(uintptr_t key, void* val, void* arg) {
    (void)key;
    fiber* gr = (fiber*)val;
    crn_stats_snap* s = (crn_stats_snap*)arg;
    if (cxatomic_getint((int*)&gr->state) == executing) {
        s->nact += 1;
    }
    s->totmem += (int)gr->stack.ssze;
    if (gr->stack_max_used_size > s->maxstk) {
        s->maxstk = gr->stack_max_used_size;
    }
    return 0;
}

void crn_get_stats(crn_inner_stats* st) {
    corona* nr = gnr__;
    st->version = -3; // -4, -5
    st->hooked_fncnt = crn_hooked_fncnt();
    st->sigpipe_errcnt = nr->instats.sigpipe_errcnt;
    st->mch_totcnt = 3;
    st->fiber_dtorcnt = cxatomic_getint(&nr->instats.fiber_dtorcnt);
    machine* mc = nilptr;
    for (int i = 5; i > 0; i --) {
        if (i == 2) continue;
        int rv = crnmap_get(nr->mchs, (uintptr_t)i, (void**)&mc);
        assert(rv == CC_OK || rv == CC_ERR_KEY_NOT_FOUND || rv == CC_ERR_OUT_OF_RANGE);
        int fibnum1 = crnqueue_size(mc->ngrs);
        int fibnum2 = crnmap_size(mc->grs);
        st->fiber_totcnt += fibnum1 + fibnum2;
        if (mc->parking == 0) st->mch_actcnt += 1;
        // linfo("fn1=%d, fn2=%d mc=%d stsz=%d\n", fibnum1, fibnum2, i, sizeof(crn_inner_stats));

        /*
         * 旧实现用 crnmap_get_values() 先拷指针、解锁后再读 fiber 字段：
         * 期间 fiber 可能被销毁（读到已释放内存），且每次调用都会分配
         * 一个 Array 却从不释放。这里改用 crnmap_foreach()，在 mc->grs
         * 锁内直接拷标量字段，与 crn_get_fibers() 的快照方式一致；
         * 它还是非阻塞 trylock，忙时让出重试，避免和调度器互相卡住。
         */
        crn_stats_snap ss = {0};
        int ok = 0;
        for (int retry = 0; retry < 3; retry++) {
            if (crnmap_foreach(mc->grs, crn_stats_snap_cb, &ss)) {
                ok = 1;
                break;
            }
            crn_fiber_yield();
        }
        if (ok) {
            st->fiber_actcnt += ss.nact;
            st->fiber_totmem += ss.totmem;
            if (ss.maxstk > st->maxstksz) {
                st->maxstksz = ss.maxstk;
            }
        }
    }
}

typedef struct crn_fiber_snap {
    crn_fiber_info* out;
    int cap;
    int n;
} crn_fiber_snap;

static int crn_fiber_snap_cb(uintptr_t key, void* val, void* arg) {
    (void)key;
    fiber* gr = (fiber*)val;
    crn_fiber_snap* s = (crn_fiber_snap*)arg;
    int idx = s->n++;
    if (s->out != nilptr && idx < s->cap) {
        crn_fiber_info* o = &s->out[idx];
        o->id = gr->id;
        o->mcid = gr->mcid;
        o->state = cxatomic_getint((int*)&gr->state);
        o->pkreason = gr->pkreason;
        o->stksz = gr->stack.ssze;
        // crn_fiber_info.used_stksz 的语义是 high-water mark，用峰值
        o->used_stksz = gr->stack_max_used_size;
    }
    return 0;
}

int crn_get_fibers(crn_fiber_info* out, int cap) {
    if (cap < 0 || (cap > 0 && out == nilptr)) {
        return -1;
    }
    if (gnr__ == nilptr) {
        return 0;
    }

    crn_fiber_snap s = {out, cap, 0};
    for (int i = 1; i <= 5; i++) {
        if (i == 2) {
            continue; /* 2 号是 netpoller，不是 worker */
        }
        machine* mc = crn_machine_get(i);
        if (mc == nilptr) {
            continue;
        }
        /*
         * crnmap_foreach() 在持有 mc->grs 锁时拷贝字段；fiber 的移除/销毁
         * 也走同一把锁，所以快照期间不会读到已释放的 fiber。
         * 它是非阻塞 trylock，忙时让出一次再重试，避免和调度器互相卡住。
         */
        for (int retry = 0; retry < 3; retry++) {
            if (crnmap_foreach(mc->grs, crn_fiber_snap_cb, &s)) {
                break;
            }
            crn_fiber_yield();
        }
    }
    return s.n;
}

int crn_num_fibers(void) {
    return crn_get_fibers(nilptr, 0);
}

// 开启的总线程数除了以下，还有libgc的线程（3个？）
void crn_init(corona* nr) {
    // GC_disable();
    for (int i = 5; i > 0; i --) {
        machine* mc = crn_machine_new(i);
        pthread_t* t = &mc->thr;
        int rv = crnmap_add(nr->mths, (uintptr_t)i, t);
        assert(rv == CC_OK);
        rv = crnmap_add(nr->mchs, (uintptr_t)i, mc);
        assert(rv == CC_OK);
        if (i == 1) {
 //           pthread_create(t, 0, crn_procer1, (void*)mc);
        } else if (i == 2) {
   //         pthread_create(t, 0, crn_procer_netpoller, (void*)mc);
        } else {
     //       pthread_create(t, 0, crn_procerx, (void*)mc);
        }
       // pthread_detach(*t);
    }

    Array *keys = 0;
    int rv = crnmap_get_keys(nr->mchs, &keys);
    linfo("init.. mch cnt %p, %d\n", keys, array_size(keys));

    for (int i = 5; i > 0; i --) {
        machine* mc = 0 ;// crn_machine_new(i);
        rv = crnmap_get(nr->mchs, (uintptr_t)(i), (void**)&mc);
        if (rv != CC_OK) {
				linfo("wtfff %d\n", i);
		}
        assert(rv==CC_OK);
        linfo("mid %d, m %p\n", i, mc);
        pthread_t* t = &mc->thr;
//        int rv = crnmap_add(nr->mths, (uintptr_t)i, t);
  //      assert(rv == CC_OK);
    //    rv = crnmap_add(nr->mchs, (uintptr_t)i, mc);
      //  assert(rv == CC_OK);
        if (mc->id == 1) {
            pthread_create(t, 0, crn_procer1, (void*)mc);
        } else if (mc->id == 2) {
            pthread_create(t, 0, crn_procer_netpoller, (void*)mc);
        } else {
            pthread_create(t, 0, crn_procerx, (void*)mc);
        }
        pthread_detach(*t);
    }

    array_destroy(keys);
    crn_check_mchs(nr->mchs);
    // GC_enable();
}
void crn_destroy(corona* lnr) {
    lnr = 0;
    gnr__ = 0;
}
void crn_set_inited(corona* nr, bool v) {
    pmutex_lock(&nr->initmu);
    nr->inited = v;
    pmutex_unlock(&nr->initmu);
}
static bool crn_is_inited(corona* nr) {
    pmutex_lock(&nr->initmu);
    bool inited = nr->inited;
    pmutex_unlock(&nr->initmu);
    return inited;
}

void crn_wait_init_done(corona* nr) {
    ltrace("crninited? %d\n", nr->inited);
    if (crn_is_inited(nr)) { return; }
    pmutex_lock(&nr->initmu);
    if (!nr->inited) {
        pcond_wait(&nr->initcd, &nr->initmu);
    }
    pmutex_unlock(&nr->initmu);
}

corona* crn_init_and_wait_done() {
    corona* nr = crn_new();
    assert(nr != nilptr);
    if (!crn_is_inited(nr)) {
        crn_init(nr);
        if (!crn_is_inited(nr)) {
        ltrace("wait signal...%d %d\n", nr->inited, crn_gettid());
        crn_wait_init_done(nr);
        ltrace("wait signal done %d %d\n", nr->inited, crn_gettid());
        // dumphtkeys(nr->mchs);
        checkhtkeys(nr->mchs);
        }
    }
    return nr;
}

void* crn_set_thread_createcb(void(*fn)(void*arg), void* arg) {
    void(*oldfn)(void*arg) = crn_thread_createcb;
    crn_thread_createcb = fn;
    return (void*)oldfn;
}
