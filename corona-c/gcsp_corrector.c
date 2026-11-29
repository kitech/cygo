// TODO: convert this to v code? handle all platforms
// currently if it's not macos or win it defaults to the linux impl

// GC_sp_corrector 回调在分配锁已持有、且 world 可能已停止的上下文中执行
// （bdwgc/include/gc/gc.h:GC_sp_corrector_proc 注释）。原回调直接调
// thread_getstack() -> pthread_getattr_np() -> getdelim()/realloc()，
// 会再次申请分配锁或 libc malloc arena 锁，与已暂停线程互等，造成
// 零 CPU 死锁。故新增 crn_sp_cache_self()：在正常上下文（线程启动时）
// 预先取一次栈边界缓存下来；回调里只做无锁只读查表，语义不变。
#define SP_CACHE_CAP 64
static struct {
    void* tid;              // pthread_t 经 PTHREAD_TO_VPTR 转成 void*
    char* stack_addr;
    size_t stack_size;
    int valid;
} spcache__[SP_CACHE_CAP];

// 必须在正常上下文调用（不能是 GC 回调/信号处理器）。
// 每个线程启动阶段调一次即可；重复调用同一 tid 不覆盖。
static void crn_sp_cache_self() {
#ifndef _WIN64
    void* tid = (void*)(uintptr_t)pthread_self();
    char* stack_addr = 0; size_t stack_size = 0;
    // corona_util.h: thread_getstack 在各平台取当前线程栈底/大小
    if (thread_getstack(pthread_self(), (void**)&stack_addr, &stack_size) != 0) return;
    for (int i = 0; i < SP_CACHE_CAP; i++) {
        if (__atomic_load_n(&spcache__[i].valid, __ATOMIC_ACQUIRE)) {
            if (spcache__[i].tid == tid) return; // 已缓存
            continue;
        }
        spcache__[i].tid = tid;
        spcache__[i].stack_addr = stack_addr;
        spcache__[i].stack_size = stack_size;
        __atomic_store_n(&spcache__[i].valid, 1, __ATOMIC_RELEASE);
        return;
    }
#endif
}

static void crn_sp_corrector(void** sp_ptr, void* tid) {
    size_t stack_size;
    char* stack_addr;
#ifdef _WIN64
    ULONG_PTR stack_low, stack_high;
    GetCurrentThreadStackLimits(&stack_low, &stack_high);
    stack_size = stack_high - stack_low;
    stack_addr = (char*)stack_low;
#else
    /* Darwin/Linux/Android/FreeBSD/NetBSD/OpenBSD: corona_util.h knows how to
     * ask each libc for a thread's stack (base + size). */
    // 回调内只查 crn_sp_cache_self() 预存的缓存，绝不调 pthread_getattr_np。
    // 查不到说明该线程没跑过 fiber，GC 捕获的 sp 本来就正确，不动。
    char* cached_addr = 0; size_t cached_size = 0;
    for (int i = 0; i < SP_CACHE_CAP; i++) {
        if (__atomic_load_n(&spcache__[i].valid, __ATOMIC_ACQUIRE)
            && spcache__[i].tid == tid) {
            cached_addr = spcache__[i].stack_addr;
            cached_size = spcache__[i].stack_size;
            break;
        }
    }
    if (cached_addr == 0) { return; }
    stack_addr = cached_addr;
    stack_size = cached_size;
#endif
    char *sp = (char*)*sp_ptr;
    if(sp <= stack_addr || sp >= stack_addr+stack_size) {
        *sp_ptr = (void*)stack_addr;
    }
}
