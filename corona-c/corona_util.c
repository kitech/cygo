#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <assert.h>
#include <stdint.h>
#include <time.h>

#include <unistd.h>
#if !defined(_WIN32)
#include <sys/param.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <sched.h>
#if defined(__FreeBSD__)
# include <sys/thr.h>
#elif defined(__NetBSD__)
# include <lwp.h>
#endif
#endif
// #include <threads.h>
#include <pthread.h>
#if defined(_WIN32)
# include <windows.h>
#endif
#include <yieldtypes.h>
#include <corona_util.h>

// #include "coronapriv.h"
#include "futex.h"
#if !defined(_WIN32)
#include "iohook.h"
#endif
#include "rxilog.h"
#include "cxatomic.h"
#include <gc/gc.h>

/////////// fault mask
#if !defined(_WIN32)
void crn_fault_mask_add(sigset_t* set) {
    int sus = GC_get_suspend_signal();
    int rst = GC_get_thr_restart_signal();
    if (sus > 0) sigaddset(set, sus);
    if (rst > 0 && rst != sus) sigaddset(set, rst);
}
void crn_gc_signals_onstack(void) {
    // Only the restart signal may run on the altstack.  If the *suspend*
    // signal also uses it, BDWGC scans just the altstack for that thread and
    // misses the real fiber/pthread stack roots -> premature collection,
    // UAF and random SIGSEGV/SIGBUS (observed as GC_finalize crashes).
    int sig = GC_get_thr_restart_signal();
    if (sig <= 0) return;
    struct sigaction sa;
    if (sigaction(sig, NULL, &sa) != 0) return;
    if (sa.sa_flags & SA_ONSTACK) return;
    sa.sa_flags |= SA_ONSTACK;
    (void)sigaction(sig, &sa, 0);
}

void crn_gc_register_altstack_self(void) {
    void* stk = 0; size_t stksz = 0;
    if (thread_getstack(pthread_self(), &stk, &stksz) != 0) return;
    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    void* alt = 0; size_t altsz = 0;
    if (sigaltstack(NULL, &ss) == 0 && (ss.ss_flags & SS_DISABLE) == 0) {
        alt = ss.ss_sp; altsz = ss.ss_size;
    }
    GC_register_altstack(stk, stksz, alt, altsz);
}
#endif

/////////// page size
static size_t crn_pgsz_ = 0; // init 前不写，init 后只读

static size_t crn_pagesize_detect(void) {
#if defined(_WIN32)
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    return (size_t)si.dwPageSize;
#else
    long v = -1;
# if defined(_SC_PAGESIZE)
    v = sysconf(_SC_PAGESIZE);
# elif defined(_SC_PAGE_SIZE)
    v = sysconf(_SC_PAGE_SIZE);
# endif
    if (v <= 0) {
        // 精简 libc 可能没有 _SC_PAGESIZE；getpagesize() 是 POSIX 兜底
        extern int getpagesize(void);
        v = getpagesize();
    }
    return v > 0 ? (size_t)v : (size_t)4096;
#endif
}

void crn_pagesize_init(void) {
    crn_pgsz_ = crn_pagesize_detect();
}

size_t crn_pagesize(void) {
    if (crn_pgsz_ != 0) { return crn_pgsz_; }
    // init 之前的兜底：只探测、不缓存，避免多线程首次调用竞争
    return crn_pagesize_detect();
}

/////////// stack VA / thread platform layer
#if defined(_WIN32)
void* crn_valloc_reserve(size_t size) {
    return VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
}
int crn_valloc_commit(void* addr, size_t len) {
    return VirtualAlloc(addr, len, MEM_COMMIT, PAGE_READWRITE) ? 0 : -1;
}
int crn_valloc_decommit(void* addr, size_t len) {
    return VirtualFree(addr, len, MEM_DECOMMIT) ? 0 : -1;
}
int crn_valloc_guard(void* addr, size_t len) {
    void* p = VirtualAlloc(addr, len, MEM_COMMIT, PAGE_READWRITE);
    if (p == NULL) return -1;
    DWORD old = 0;
    if (!VirtualProtect(addr, len, PAGE_READWRITE | PAGE_GUARD, &old)) return -1;
    return 0;
}
int crn_valloc_unguard(void* addr, size_t len) {
    DWORD old = 0;
    if (!VirtualProtect(addr, len, PAGE_READWRITE, &old)) return -1;
    return 0;
}
void crn_valloc_release(void* addr, size_t size) {
    (void)size;
    VirtualFree(addr, 0, MEM_RELEASE);
}
void crn_write_stderr(const void* buf, size_t len) {
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD n = 0;
    if (h == NULL || h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, buf, (DWORD)len, &n, NULL);
}
void crn_fiber_yield(void) {
    SwitchToThread();
}
#else
void* crn_valloc_reserve(size_t size) {
    void* p = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}
int crn_valloc_commit(void* addr, size_t len) {
    return mprotect(addr, len, PROT_READ | PROT_WRITE);
}
int crn_valloc_decommit(void* addr, size_t len) {
# if defined(__APPLE__) && defined(MADV_FREE)
    (void)madvise(addr, len, MADV_FREE);
# elif defined(MADV_DONTNEED)
    (void)madvise(addr, len, MADV_DONTNEED);
# endif
    return mprotect(addr, len, PROT_NONE);
}
void crn_valloc_release(void* addr, size_t size) {
    (void)munmap(addr, size);
}
void crn_write_stderr(const void* buf, size_t len) {
    (void)!write(STDERR_FILENO, buf, len);
}
void crn_fiber_yield(void) {
    sched_yield();
}
#endif

/////////// stack utils
#define NUM_DEADBEEF 0xDEADBEEF

// return wroted/modified
int crn_stack_fill_check(void* ptr, size_t len) {
    int wroted = 0;

    assert(ptr!=0); assert(len!=0);
    assert(len%4==0);

    for (void *p = ptr; p < (ptr+len); p+=sizeof(uint32_t)) {
        uint32_t val = *(uint32_t*)(p);
        if ( val != NUM_DEADBEEF) {
            wroted++;
            // printf("%p\n", (void*)(size_t)val);
        }
    }

    return wroted * sizeof(uint32_t);
}

int crn_stack_fill_chunk(void* ptr, size_t len) {
    assert(ptr!=0); assert(len!=0);
    assert(len%4==0);

    for (void *p = ptr; p < (ptr+len); p+=sizeof(uint32_t)) {
        *(uint32_t*)(p) = NUM_DEADBEEF;
    }

    int rv = crn_stack_fill_check(ptr, len);
    assert(rv==0);
    return 0;
}
// 内核 memset64 语义：按 uint64_t 单元填充 nwords 个值。
void* crn_memset64(void* dst, uint64_t val, size_t nwords) {
    uint64_t* p = (uint64_t*)dst;
    while (nwords--) {
        *p++ = val;
    }
    return dst;
}

int crn_is_ptr_onstack(void* ptr, void* stkbtm, size_t stksz, int out) {
    int rv = 0;
    if (stkbtm <= ptr && ptr <= (stkbtm+stksz)) {
        rv = 1;
    }
    size_t offset1 = (char*)ptr - (char*)stkbtm;
    size_t offset2 = (char*)stkbtm + stksz - (char*)ptr;
    if(out) printf("ptr onstk %d: btm %p, %lu, ptr %p, %lu, top %p, stksz %lu\n", rv, stkbtm, offset1, ptr, offset2, stkbtm+stksz, stksz);
    return rv;
}

//////////////

int crn_gettid(void) {
    #ifdef __APPLE__
        uint64_t tid = 0, tid2 = 0;
        // real prototype: int pthread_threadid_np(pthread_t, uint64_t *);
        // (was declared as returning void; NULL means the calling thread)
        extern int pthread_threadid_np(pthread_t, uint64_t*);
        int rv = pthread_threadid_np(NULL, &tid);
        assert(rv == 0);
        tid2 = (uint64_t)syscall(SYS_thread_selfid);
        assert(tid == tid2);
        // 仅用于日志；32 位截断可接受
        return (int)tid;
    #elif defined(__FreeBSD__)
        long lwpid = 0;
        thr_self(&lwpid);
        return (int)lwpid;
    #elif defined(__NetBSD__)
        return (int)_lwp_self();
    #elif defined(__OpenBSD__)
        return (int)getthrid();
    #elif defined(_WIN32)
        return (int)GetCurrentThreadId();
    #elif defined(SYS_gettid)
        return (int)syscall(SYS_gettid);
    #else
#error "no thread id primitive: add a branch for this platform"
        return 0;
    #endif
}

int (array_randcmp) (const void*a, const void*b) {
    int n = rand() % 3;
    return n-1;
}

// used before inited
#define lograw(fmt, ...)                                                \
    if (SHOWLOG) {                                                      \
        const char* filename = __FILE__; const char* fbname = strrchr(filename, '/'); \
        if (fbname != NULL) fbname ++;                                  \
        crn_loglock();                                                  \
        fprintf(stderr, "%s:%d %s: ", fbname, __LINE__, __func__); \
        fprintf(stderr, fmt, __VA_ARGS__);                              \
        fflush(stderr); crn_logunlock();                                \
    }

static rtsettings rtsetsobj = {.loglevel = LOGLVL_INFO,};
rtsettings* rtsets = &rtsetsobj;
static int loglvl = LOGLVL_INFO;
// or CRNDEBUG="loglvl=3,leakdt=1,gcpercent=30,gctrace=1,..."
static void crn_loglvl_forenv_CRNDEBUG() {
    char sep = ',';
    char* CRNDEBUG = getenv("CRNDEBUG");
    if (CRNDEBUG == 0 || strlen(CRNDEBUG) == 0) return;

    int keybpos = 0; // begin pos
    int keyepos = -1; // end pos
    int valbpos = -1;
    int valepos = -1;

    char* ptr = strdup(CRNDEBUG);
    int pos2 = 0;
    for (int pos = 0; pos <= strlen(CRNDEBUG) ; pos++) {
        char ch = CRNDEBUG[pos];
        if (pos2 == 0 && (ch == ' ' || ch == ',')) continue;
        if (ch == ' ') continue;
        ptr[pos2++] = ch;
    }
    for (int pos = 0; pos <= strlen(ptr) ; pos++) {
        if (ptr[pos] == '=') {
            keyepos = pos;
            valbpos = pos+1;
        }
        if (ptr[pos] == ',' || ptr[pos] == '\0') {
            valepos = pos;
            if (keybpos == -1 || keyepos == -1 || valbpos == -1 || valepos == -1) {
                break;
            }
            char* key = strndup(&ptr[keybpos], keyepos-keybpos);
            char* val = strndup(&ptr[valbpos], valepos-valbpos);
            if (strcmp(key, "loglvl") == 0) {
                int lvl = atoi(val);
                if (lvl >= LOGLVL_FATAL && lvl <= LOGLVL_TRACE) {
                    loglvl = lvl;
                }else{
                    lograw("Invalid setting log level %s\n", val);
                }
            }else if (strcmp(key, "gctrace") == 0) {
            }else if (strcmp(key, "gcrate") == 0) {
            }else{
                lograw("Invalid setting key %s\n", key);
            }
            free(key); free(val);

            if (ptr[pos] == '\0') {
                break;
            }
            keybpos = pos+1;
            keyepos = valbpos = valepos = -1;
        }
    }
    free(ptr);
}
void crn_loglvl_forenv() {
    crn_loglvl_forenv_CRNDEBUG();
    rtsets->loglevel = loglvl;
    rtsets->maxprocs = 3; // TODO CPU thread count + 1
    rtsets->gcpercent = 100;
}

static uintptr_t crn_loglk_tid = 0;
static int crn_loglk_inited = 0;
static pmutex_t crn_loglk;
void __attribute__((no_instrument_function))
crn_loglock() {
    // pmutex_lock(&loglk);
}
void __attribute__((no_instrument_function))
crn_logunlock() {
    // pmutex_unlock(&loglk);
    // pmutex_trylock(&loglk);
}
void __attribute__((no_instrument_function))
crn_loglock_rxilog(void* d, int islock) {
    assert(cxatomic_getint(&crn_loglk_inited));
    // maybe deadlock for other thread suspended
    uintptr_t tid = (uintptr_t)crn_gettid();
    if (islock) {
        cxatomic_setuptr(&crn_loglk_tid, tid);
        pmutex_lock(&crn_loglk);
    }else{
        pmutex_unlock(&crn_loglk);
        cxatomic_setuptr(&crn_loglk_tid, 0);
    }
}

void log_set_mutex() {
    if (cxatomic_casint(&crn_loglk_inited, 0, 1)) {
        pmutex_init(&crn_loglk, NULL);
    }
    log_set_lock(crn_loglock_rxilog);
}

int crn_log_set_level(int lvl) {
    return log_set_level(lvl);
}

void __attribute__((no_instrument_function))
crn_simlog(int level, const char *filename, int line, const char* funcname, const char *fmt, ...) {
    if (level > loglvl) return;
    static __thread char obuf[612] = {0};
    const char* fbname = strrchr(filename, '/');
    if (fbname != NULL) fbname ++;
    struct timeval ltv = {0};
    gettimeofday(&ltv, 0);
    crn_loglock();
    int len = snprintf(obuf, sizeof(obuf)-1,
                       "\x1b[90m%ld.%ld\x1b[0m ",
                       ltv.tv_sec, ltv.tv_usec);

    va_list args;
    va_start(args, fmt);
    // snprintf returns the WOULD-BE length; accumulate with clamp only
    if (len >= 0 && len < (int)sizeof(obuf) - 1) {
        int n2 = vsnprintf(obuf+len, sizeof(obuf)-len-1, fmt, args);
        len += (n2 >= 0 && n2 < (int)sizeof(obuf) - len) ? n2 : (int)sizeof(obuf) - len - 1;
    } else {
        len = (int)sizeof(obuf) - 1;
    }
    va_end(args);
    if (len > 0 && obuf[len - 1] == '\n') len--;
    if (len < (int)sizeof(obuf) - 1) {
        int n3 = snprintf(obuf + len, sizeof(obuf) - len - 1,
                          " %s \x1b[90m[%s:%d]\x1b[0m\n", funcname, fbname, line);
        if (n3 >= 0 && n3 < (int)sizeof(obuf) - len - 1) len += n3;
        else len = (int)sizeof(obuf) - 2;
    }
    obuf[len] = '\0';
    // fprintf(stderr, "%s", buf);
    // fflush(stderr);
    write(STDERR_FILENO, obuf, len);
    crn_logunlock();
}

// nolock version, used when stopped the world
void crn_simlog2(int level, const char *filename, int line, const char* funcname, const char *fmt, ...) {
    static __thread char obuf[612] = {0};
    const char* fbname = strrchr(filename, '/');
    if (fbname != NULL) fbname ++;
    struct timeval ltv = {0};
    gettimeofday(&ltv, 0);
    // loglock();
    int len = snprintf(obuf, sizeof(obuf)-1,
                       "\x1b[90m%ld.%ld\x1b[0m ",
                       ltv.tv_sec, ltv.tv_usec);
    if (len < 0) { len = 0; }
    if (len > (int)sizeof(obuf) - 1) { len = (int)sizeof(obuf) - 1; }

    va_list args;
    va_start(args, fmt);
    // vfprintf(stderr, fmt, args);
    // snprintf returns the WOULD-BE length; accumulate with clamp only
    if (len < (int)sizeof(obuf) - 1) {
        int n2 = vsnprintf(obuf+len, sizeof(obuf)-len, fmt, args);
        len += (n2 >= 0 && n2 < (int)sizeof(obuf) - len) ? n2 : (int)sizeof(obuf) - len;
    } else {
        len = (int)sizeof(obuf);
    }
    va_end(args);
    if (len > 0 && obuf[len - 1] == '\n') len--;
    if (len < (int)sizeof(obuf) - 1) {
        int n3 = snprintf(obuf + len, sizeof(obuf) - len - 1,
                          " %s \x1b[90m[%s:%d]\x1b[0m\n", funcname, fbname, line);
        if (n3 >= 0 && n3 < (int)sizeof(obuf) - len - 1) len += n3;
        else len = (int)sizeof(obuf) - 2;
    }
    if (len > (int)sizeof(obuf)) { len = (int)sizeof(obuf); }
    write(STDERR_FILENO, obuf, len);
    // fflush(stderr);
    // logunlock();
}


const char* yield_type_name(int ytype) {
    switch (ytype) {
    case YIELD_TYPE_NONE:
        return "none";
    case YIELD_TYPE_CHAN_SEND:
        return "chansend";
    case YIELD_TYPE_CHAN_RECV:
        return "chanrecv";
    case YIELD_TYPE_CHAN_SELECT:
        return "chanselect";
    case YIELD_TYPE_CHAN_SELECT_NOCASE:
        return "chanselectnocase";
    case YIELD_TYPE_CONNECT:
        return "connect";
    case YIELD_TYPE_READ:
        return "read";
    case YIELD_TYPE_READV:
        return "readv";
    case YIELD_TYPE_RECV:
        return "recv";
    case YIELD_TYPE_RECVFROM:
        return "recvfrom";
    case YIELD_TYPE_RECVMSG:
        return "recvmsg";
    case YIELD_TYPE_RECVMSG_TIMEOUT:
        return "recvmsgtimeo";
    case YIELD_TYPE_WRITE:
        return "write";
    case YIELD_TYPE_WRITEV:
        return "writev";
    case YIELD_TYPE_SEND:
        return "send";
    case YIELD_TYPE_SENDTO:
        return "sendto";
    case YIELD_TYPE_SENDMSG:
        return "sendmsg";

    case YIELD_TYPE_POLL:
        return "poll";
    case YIELD_TYPE_UUPOLL:
        return "uupoll";
    case YIELD_TYPE_SELECT:
        return "select";
    case YIELD_TYPE_ACCEPT:
        return "accept";

    case YIELD_TYPE_SLEEP:
        return "sleep";
    case YIELD_TYPE_MSLEEP:
        return "msleep";
    case YIELD_TYPE_USLEEP:
        return "usleep";
    case YIELD_TYPE_NANOSLEEP:
        return "nanosleep";
    case YIELD_TYPE_TICK_WAKE:
        return "tick_wake";

    case YIELD_TYPE_GETHOSTBYNAMER:
        return "gethostbynamer";
    case YIELD_TYPE_GETHOSTBYNAME2R:
        return "gethostbyname2r";
    case YIELD_TYPE_GETHOSTBYADDR:
        return "gethostbyaddr";
    case YIELD_TYPE_MAX:
        return "max";
    default:
        return "unknown";
    }
}

typedef enum grstate {nostack=0, runnable, executing, waiting, finished, } grstate;
const char* grstate2str(grstate s) {
    switch (s) {
    case nostack: return "nostack";
    case runnable: return "runnable";
    case executing: return "executing";
    case waiting: return "waiting";
    case finished: return "finished";
    default:
        assert(s >= nostack && s <= finished);
    }
}

// thread-local PRNG: the process-global rand()/srand() state was being
// stomped by every chan_select caller (srand on each call) and by the
// scheduler's steal randomization. rand_r keeps state per thread.
#if defined(_WIN32)
/* mingw 没有 POSIX rand_r()。用线程内 xorshift32 顶替：
 * 状态仍由 crn_rand() 的 __thread seed 持有，不碰进程全局 rand()。
 * 调用前已保证 seed != 0（xorshift 要求非 0 种子）。 */
static unsigned crn_rand_r(unsigned* s) {
    unsigned x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}
#else
static unsigned crn_rand_r(unsigned* s) { return (unsigned)rand_r(s); }
#endif
unsigned crn_rand() {
    static __thread unsigned seed;
    if (seed == 0) {
        seed = (unsigned)time(0) ^ (unsigned)(uintptr_t)pthread_self();
        if (seed == 0) { seed = 1; }
    }
    return (unsigned)crn_rand_r(&seed);
}
