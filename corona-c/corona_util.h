#ifndef _NORO_UTIL_H_
#define _NORO_UTIL_H_

#include <assert.h>
#include <stdint.h>
#include <sys/time.h>
#include <unistd.h>
#include <pthread.h>

#if defined(_WIN32)
/* no signal mask on Windows */
# include <windows.h>
#else
# include <signal.h>
/* 把 GC suspend/restart 信号加入 sa_mask（不屏蔽 SIGSEGV/SIGBUS）。 */
void crn_fault_mask_add(sigset_t* set);
/* 只给 GC restart 信号加 SA_ONSTACK：SP 落在 guard page 附近时内核无法在
 * 原栈建 signal frame，会 force_sig(SIGSEGV, SI_KERNEL, addr=0)。
 * 不能给 suspend 加：BDWGC 会把停在 altstack 的线程只扫 altstack，漏掉真实
 * fiber/pthread 栈的根，导致提前回收（实测 GC_finalize 里随机 SIGSEGV）。 */
void crn_gc_signals_onstack(void);
/* 把当前线程的真实 sigaltstack 与普通栈报告给 BDWGC。线程若被 GC 停止
 * 信号停在 altstack 上，BDWGC 会只扫 altstack；若未注册，则会把
 * [altstack_sp, stack_end) 当作一条超长栈扫描（跨 libc/vvar 等映射导致
 * 崩溃）。注意 Linux 版 BDWGC 仍不会扫描普通栈，调用方需另行显式 push。 */
void crn_gc_register_altstack_self(void);
#endif

#ifdef __APPLE__
extern int pthread_setname_np(const char*);
extern int pthread_getname_np(pthread_t, char *, size_t);
#define thread_setname0(name) pthread_setname_np(name)
#define thread_setname(th, name) pthread_setname_np(name)
extern size_t pthread_get_stacksize_np(pthread_t);
extern void* pthread_get_stackaddr_np(pthread_t);
static int thread_getstack(pthread_t pth, void** stk, size_t* size) {
    size_t size2 = pthread_get_stacksize_np(pth);
    void* stk2 = pthread_get_stackaddr_np(pth); // stacktop https://git.tu-berlin.de/leon.a.albrecht/serenity-mirror/-/blob/057abb9023a30ea226a7b979a9f53f4f9dbe3c93/AK/StackInfo.cpp#L59
    *size = size2; *stk = stk2-size2;
    return stk2==NULL ? -1 : 0;
}
#elif defined(__ANDROID__)
#include <sys/prctl.h>
#include <fcntl.h>
#include <sys/syscall.h>
#if __ANDROID_API__ >= 26
#define thread_setname0(name) pthread_setname_np(pthread_self(), name)
#define thread_setname(th, name) pthread_setname_np(th, name)
#else
#define thread_setname0(name) prctl(PR_SET_NAME, (name), 0, 0, 0)
#define thread_setname(th, name) prctl(PR_SET_NAME, (name), 0, 0, 0)
#endif
static int crn_android_read_stack_vma(uintptr_t sp, uintptr_t* out_lo, uintptr_t* out_hi) {
    int fd = (int)syscall(SYS_openat, AT_FDCWD, "/proc/self/maps", O_RDONLY, 0);
    if (fd < 0) return -1;
    char buf[4096];
    char line[512];
    int llen = 0;
    int found = -1;
    for (;;) {
        long n = syscall(SYS_read, fd, buf, sizeof(buf));
        if (n <= 0) break;
        for (long i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n' || llen >= (int)sizeof(line) - 1) {
                line[llen] = 0;
                uintptr_t lo = 0;
                uintptr_t hi = 0;
                int j = 0;
                int ok = 0;
                while (line[j] != 0 && line[j] != '-') {
                    char ch = line[j];
                    int v = -1;
                    if (ch >= '0' && ch <= '9') v = ch - '0';
                    else if (ch >= 'a' && ch <= 'f') v = ch - 'a' + 10;
                    else if (ch >= 'A' && ch <= 'F') v = ch - 'A' + 10;
                    if (v < 0) break;
                    lo = (lo << 4) | (uintptr_t)v;
                    j++;
                }
                if (line[j] == '-') {
                    j++;
                    ok = 1;
                    while (line[j] != 0 && line[j] != ' ') {
                        char ch = line[j];
                        int v = -1;
                        if (ch >= '0' && ch <= '9') v = ch - '0';
                        else if (ch >= 'a' && ch <= 'f') v = ch - 'a' + 10;
                        else if (ch >= 'A' && ch <= 'F') v = ch - 'A' + 10;
                        if (v < 0) {
                            ok = 0;
                            break;
                        }
                        hi = (hi << 4) | (uintptr_t)v;
                        j++;
                    }
                }
                if (ok && lo <= sp && sp < hi) {
                    *out_lo = lo;
                    *out_hi = hi;
                    found = 0;
                    break;
                }
                llen = 0;
            } else {
                line[llen++] = c;
            }
        }
        if (found == 0) break;
    }
    syscall(SYS_close, fd);
    return found;
}
static int thread_getstack(pthread_t pth, void** stk, size_t* size) {
    int ret = 0; pthread_attr_t attr;
    ret = pthread_getattr_np(pth, &attr); assert(ret == 0);
    ret = pthread_attr_getstack(&attr, stk, size); assert(ret == 0);
    size_t guard = 0;
    if (ret == 0 && pthread_attr_getguardsize(&attr, &guard) == 0
        && guard > 0 && *size > guard) {
        *stk = (char*)*stk + guard;
        *size -= guard;
    }
    if (ret == 0) {
        uintptr_t here = (uintptr_t)&ret;
        uintptr_t vma_lo = 0;
        uintptr_t vma_hi = 0;
        if (crn_android_read_stack_vma(here, &vma_lo, &vma_hi) == 0) {
            uintptr_t lo = (uintptr_t)*stk;
            uintptr_t hi = lo + *size;
            if (vma_lo > lo) lo = vma_lo;
            if (vma_hi < hi) hi = vma_hi;
            if (hi > lo) {
                *stk = (void*)lo;
                *size = (size_t)(hi - lo);
            }
        }
    }
    pthread_attr_destroy(&attr);
    return ret;
}
#elif defined(__FreeBSD__)
#include <pthread_np.h>
#define thread_setname0(name) pthread_setname_np(pthread_self(), name)
#define thread_setname(th, name) pthread_setname_np(th, name)
static int thread_getstack(pthread_t pth, void** stk, size_t* size) {
    int ret = 0; pthread_attr_t attr;
    ret = pthread_attr_init(&attr); assert(ret == 0);
    ret = pthread_attr_get_np(pth, &attr); assert(ret == 0);
    ret = pthread_attr_getstack(&attr, stk, size); assert(ret == 0);
    pthread_attr_destroy(&attr);
    return ret;
}
#elif defined(__NetBSD__)
#define thread_setname0(name) pthread_setname_np(pthread_self(), name, NULL)
#define thread_setname(th, name) pthread_setname_np(th, name, NULL)
static int thread_getstack(pthread_t pth, void** stk, size_t* size) {
    int ret = 0; pthread_attr_t attr;
    ret = pthread_attr_init(&attr); assert(ret == 0);
    ret = pthread_getattr_np(pth, &attr); assert(ret == 0);
    ret = pthread_attr_getstack(&attr, stk, size); assert(ret == 0);
    pthread_attr_destroy(&attr);
    return ret;
}
#elif defined(__OpenBSD__)
#include <pthread_np.h>
#define thread_setname0(name) pthread_set_name_np(pthread_self(), name)
#define thread_setname(th, name) pthread_set_name_np(th, name)
static int thread_getstack(pthread_t pth, void** stk, size_t* size) {
    stack_t ss = {0};
    int ret = pthread_stackseg_np(pth, &ss);
    assert(ret == 0);
    /* pthread_stackseg_np(3): ss_sp points to the stack top (high address),
     * while callers here expect the stack base (low address). */
    *size = (size_t)ss.ss_size;
    *stk  = (char*)ss.ss_sp - ss.ss_size;
    return ret;
}
#elif defined(_WIN32)
#define thread_setname0(name) ((void)0)
#define thread_setname(th, name) ((void)0)
static int thread_getstack(pthread_t pth, void** stk, size_t* size) {
    (void)pth;
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    *stk = (void*)lo;
    *size = (size_t)(hi - lo);
    return 0;
}
#else
#define thread_setname0(name) pthread_setname_np(pthread_self(), name)
#define thread_setname(th, name) pthread_setname_np(th, name)
static int thread_getstack(pthread_t pth, void** stk, size_t* size) {
    int ret = 0; pthread_attr_t attr;
    ret = pthread_getattr_np(pth, &attr); assert(ret == 0);
    ret = pthread_attr_getstack(&attr, stk, size); assert (ret==0);
    return ret;
}
#endif


// return wroted/modified
int crn_stack_fill_check(void* ptr, size_t len);
int crn_stack_fill_chunk(void* ptr, size_t len);
int crn_is_ptr_onstack(void* ptr, void* stkbtm, size_t stksz, int out);
// 以 64 位字填充 nwords 个单元（内核 memset64 语义）；dst 需 8 字节对齐。
void* crn_memset64(void* dst, uint64_t val, size_t nwords);

#define crn_assert(c) do { if (!(c)) { \
    fprintf(stderr, "ASSERT %s:%d: %s\n", __FILE__, __LINE__, #c); \
    abort(); } } while (0)

/////////////////

/* 跨平台线程 id（仅用于日志/诊断）：Windows=GetCurrentThreadId，
 * Linux=syscall(SYS_gettid)，macOS/BSD 各有分支。
 * 统一返回 int：mingw 在 _WIN64 下 pid_t=__int64，沿用 pid_t 会与
 * 调用方的 `int` 声明冲突（x86_64-windows-gnu 编不过）。 */
int crn_gettid(void);

int (array_randcmp) (const void*a, const void*b);

typedef struct rtsettings {
    int loglevel;
    int maxprocs;
    int gcpercent;
    int gctrace;
    int dbggc;
    int dbgsched;
    int dbgchan;
    int dbghook;
    int dbgpoller;
    int dbgthread;
    int usemmap_stack;
    int usebdwgc_stack;
    int uselibc_stack;
    int use_libsigsegv;
} rtsettings;
extern rtsettings* rtsets;
void crn_loglvl_forenv();

void crn_simlog(int level, const char *filename, int line, const char* funcname, const char *fmt, ...);
// internal use
void crn_simlog2(int level, const char *filename, int line, const char* funcname, const char *fmt, ...);

// thread-local PRNG: avoids the process-global rand()/srand() state
unsigned crn_rand();


#define LOGLVL_FATAL 0
#define LOGLVL_ERROR 1
#define LOGLVL_WARN 2
#define LOGLVL_INFO 3
#define LOGLVL_DEBUG 4
#define LOGLVL_VERBOSE 5
#define LOGLVL_TRACE 6

#ifdef NRDEBUG
#define SHOWLOG 1
#else
#define SHOWLOG 0
#endif

void log_set_mutex();
int crn_log_set_level(int);

#define linfo(fmt, ...) if (SHOWLOG) log_log(LOG_INFO, __FILE__, __LINE__, fmt, __VA_ARGS__)
#define linfo2(fmt, ...) if (SHOWLOG) log_log(LOG_INFO, __FILE__, __LINE__, fmt, __VA_ARGS__)
#define lwarn(fmt, ...) if (SHOWLOG) log_log(LOG_WARN, __FILE__, __LINE__, fmt, __VA_ARGS__)
#define lerror(fmt, ...) if (SHOWLOG) log_log(LOG_ERROR, __FILE__, __LINE__, fmt, __VA_ARGS__)
#define ldebug(fmt, ...) if (SHOWLOG) log_log(LOG_DEBUG, __FILE__, __LINE__, fmt, __VA_ARGS__)
#define lverb(fmt, ...) if (SHOWLOG) log_log(LOG_TRACE, __FILE__, __LINE__, fmt, __VA_ARGS__)
#define ltrace(fmt, ...) if (SHOWLOG) log_log(LOG_TRACE, __FILE__, __LINE__, fmt, __VA_ARGS__)
// #define linfo(fmt, ...)                                                 \
    // if (SHOWLOG) { crn_simlog(LOGLVL_INFO, __FILE__, __LINE__, __func__, fmt, __VA_ARGS__); }
// #define linfo2(fmt, ...)                                                \
    if (SHOWLOG) { crn_simlog2(LOGLVL_INFO, __FILE__, __LINE__, __func__, fmt, __VA_ARGS__); }
#define lfatal(fmt, ...)                                                \
    if (SHOWLOG) { crn_simlog(LOGLVL_FATAL, __FILE__, __LINE__, __func__, fmt, __VA_ARGS__); }
// #define lerror(fmt, ...)                                                \
    if (SHOWLOG) { crn_simlog(LOGLVL_ERROR, __FILE__, __LINE__, __func__, fmt, __VA_ARGS__); }
// #define lwarn(fmt, ...)                                                 \
    if (SHOWLOG) { crn_simlog(LOGLVL_WARN, __FILE__, __LINE__, __func__, fmt, __VA_ARGS__); }
// #define ldebug(fmt, ...)                                                 \
//     if (SHOWLOG) { crn_simlog(LOGLVL_DEBUG, __FILE__, __LINE__, __func__, fmt, __VA_ARGS__); }
// #define lverb(fmt, ...)                                                 \
//     if (SHOWLOG) { crn_simlog(LOGLVL_VERBOSE, __FILE__, __LINE__, __func__, fmt, __VA_ARGS__); }
// #define ltrace(fmt, ...)                                                 \
//     if (SHOWLOG) { crn_simlog(LOGLVL_TRACE, __FILE__, __LINE__, __func__, fmt, __VA_ARGS__); }

// depcreated
void crn_loglock();
void crn_logunlock();
#define linfo333(fmt, ...)                                                \
    if (SHOWLOG) {                                                      \
        const char* filename = __FILE__; char* fbname = strrchr(filename, '/'); \
        if (fbname != NULL) fbname ++;                                  \
        struct timeval ltv = {0}; gettimeofday(&ltv, 0);                \
        loglock();                                                      \
        fprintf(stderr, "%ld.%ld %s:%d %s: ", ltv.tv_sec, ltv.tv_usec, fbname, __LINE__, __func__); \
        fprintf(stderr, fmt, __VA_ARGS__);                              \
        fflush(stderr); logunlock();                                    \
    }

#define assertf(condexpr, fmtstr, ...) \
    if (!(condexpr)) { lerror(fmtstr __VA_OPT__(,) __VA_ARGS__); }; assert(condexpr)

/* 运行时页大小（Linux/Android 4K 或 16K、macOS/BSD、Windows 等）。
 * crn_pagesize_init 在建线程前调用一次；之后 crn_pagesize() 只读缓存。
 * 未初始化时返回探测值，不写共享变量，避免首次并发调用竞争。 */
void crn_pagesize_init(void);
size_t crn_pagesize(void);

/* 栈 VA 平台层（两分支语义一致，供 corona.c 的 grow/shrink/分配使用）：
 *   reserve  : 整段保留为不可访问（Win MEM_RESERVE+PAGE_NOACCESS / POSIX mmap PROT_NONE）
 *   commit   : 提交一段为可读写（Win MEM_COMMIT+PAGE_READWRITE / POSIX mprotect RW）
 *   decommit : 退回不可访问（Win MEM_DECOMMIT / POSIX madvise + mprotect NONE）
 *   release  : 整段归还（Win MEM_RELEASE / POSIX munmap）
 * 返回 0 表示成功、非 0 表示失败（reserve 返回 NULL 表示失败）。 */
void* crn_valloc_reserve(size_t size);
int   crn_valloc_commit(void* addr, size_t len);
int   crn_valloc_decommit(void* addr, size_t len);
void  crn_valloc_release(void* addr, size_t size);
#if defined(_WIN32)
/* PAGE_GUARD 形式的 guard/unguard：guard 页保持“已提交”，访问时由系统
 * 清除 guard 并使其可访问，从而让异常分发/VEH 始终有合法栈
 * （对应 Linux 的 sigaltstack 语义）。 */
int   crn_valloc_guard(void* addr, size_t len);
int   crn_valloc_unguard(void* addr, size_t len);
#endif

/* 无分配、可在信号/VEH/GC 停世界路径使用的 stderr 写入。 */
void crn_write_stderr(const void* buf, size_t len);
/* 让出当前线程时间片（Win SwitchToThread / POSIX sched_yield）。 */
void crn_fiber_yield(void);

#endif
