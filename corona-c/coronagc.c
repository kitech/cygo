#include <assert.h>
#if defined(_WIN32)
# include <windows.h>
# include "iohook_win.h"
#else
# include <dlfcn.h>
#endif
#include <stdlib.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

#include "coronagc.h"
#include "coronapriv.h"

void* crn_raw_malloc(size_t size) {
     return calloc(1, size);
}
/* void* crn_raw_realloc(void* ptr, size_t size) { */
/*     return realloc(ptr, size); */
/* } */
void crn_raw_free(void* ptr) {
    return free(ptr);
}
/* void* crn_raw_calloc(size_t n, size_t size) { */
/*     return calloc(n, size); */
/* } */

///////

gcstates crn_gc_states = {0};

static void crn_pre_gclock_void(const char* funcname) {}
static void crn_post_gclock_void(const char* funcname) {}

void (*crn_pre_gclock_fn)(const char* funcname) = crn_pre_gclock_void;
void (*crn_post_gclock_fn)(const char* funcname) = crn_post_gclock_void;

int crn_gc_ready() { return crn_pre_gclock_fn != 0; }

#ifdef USE_BDWGC

static void crn_pre_gclock(const char* funcname) {
    int rv = cxatomic_addint(&crn_gc_states.ingclock, 1);
    assert(rv >= 0);
    // if (crn_pre_gclock_fn == 0) { return ; } // temporary test
    assert(crn_pre_gclock_fn != 0);
    crn_pre_gclock_fn(funcname);
}
static void crn_post_gclock(const char* funcname) {
    int rv = cxatomic_addint(&crn_gc_states.ingclock, -1);
    assert(rv>0);
    // if (crn_post_gclock_fn == 0) { return ; }
    assert(crn_post_gclock_fn != 0);
    crn_post_gclock_fn(funcname);
}
static void crn_gc_finalizer(void*ptr, void*clientdata) {
    printf("ptr dtor %p\n", ptr);
}

int crn_sleepms_nohook(int val) {

    int64_t fd = 1000*(val <= 0 ? (1234/1000) : val); // in us
    int64_t us = fd > 0 ? fd : 1;
#if defined(_WIN32)
    /* 走未 hook 的原函数：GC/调度上下文不能意外 yield。 */
    crn_win_raw_sleep((unsigned long)(us / 1000));
    return 0;
#else
    struct timespec ts;
    ts.tv_sec  = (time_t)(us / 1000000);
    ts.tv_nsec = (long)(us % 1000000) * 1000L;
    
    typedef int (*nanosleep_t)(const struct timespec *, struct timespec *);
    static nanosleep_t mynanosleep = 0;
    if (mynanosleep == NULL) {
		mynanosleep = dlsym(RTLD_NEXT, "nanosleep");
	}
	assert(mynanosleep != NULL);
	int rc = mynanosleep(&ts, NULL);
    
    // int (*usleep_f)(long) = dlsym(RTLD_NEXT, "usleep");
    // assert(usleep_f != NULL);
    // extern void (*usleep_f)(int);
	
	return rc;
#endif
}

int crn_gc_deadlock_detect1() {
    if (cxatomic_getint(&crn_gc_states.stopworld)==1) {
        cxatomic_addu64(&crn_gc_states.stwdanger, 1);
        lwarn("stopworld little danger %d\n", 0);
        int waitcnt = 0;
        while(cxatomic_getint(&crn_gc_states.stopworld)==1) {
            // usleep_f(1234); // ~1ms
            crn_sleepms_nohook(2); // ~2ms
            waitcnt++;
        }
        lwarn("stopworld little danger avoided %d\n", waitcnt);
    }
    return 0;
}

void* crn_gc_malloc(size_t size) {
    assert(cxatomic_getint(&crn_gc_states.stopworld2)==0); // or deadlock
    // linux only deadlock
#ifdef __APPLE__
#else
    crn_gc_deadlock_detect1();
#endif

    crn_pre_gclock(__func__);
    void* ptr = GC_MALLOC(size);
    crn_post_gclock(__func__);
    if (ptr == nilptr) { return ptr; } // OOM: callers already check NULL, do not memset
    memset(ptr, 0, size);
    // GC_register_finalizer(ptr, crn_gc_finalizer, 0, 0, 0);
    return ptr;
}
void* crn_gc_realloc(void* ptr, size_t size) {
    assert(cxatomic_getint(&crn_gc_states.stopworld2)==0); // or deadlock
    crn_pre_gclock(__func__);
    void* newptr = GC_REALLOC(ptr, size);
    crn_post_gclock(__func__);
    return newptr;
}
static void* crn_gc_free_block(void* ptr) {
    // crn_pre_gclock();
    GC_FREE(ptr);
    // crn_post_gclock();
    return 0;
}
// GC_clear_fl_marks loops https://www.hpl.hp.com/hosted/linux/mail-archives/gc/2008-March/002176.html
// The only way I know for this to happen is if you call GC_free() on thesame object twice.
static int __we_take_free_owner = 0;
void crn_gc_free(void* ptr) {
    if (ptr == 0) return;
    crn_pre_gclock(__func__);
    if (__we_take_free_owner == 1) {
        GC_FREE(ptr);
        // GC_do_blocking(crn_gc_free_block, ptr);
    }else{
        // no-op by design: memory stays in the GC heap and is reclaimed later.
        // Callers must NOT assume reuse-after-free safety here; bzero'ing
        // "freed" memory actually zeroes live GC memory (see hchan close).
#ifdef GC_DEBUG
		// GC_DEBUG 下 GC_base() 返回调试头而非用户指针，base==ptr 不成立；
		// 交给 GC_debug_free 自己校验（重复释放/非法指针会报）。
		if (GC_is_heap_ptr(ptr)) { 
			crn_memset64(ptr, 0xDEADBEEFDEADBEEFULL, GC_size(ptr) / sizeof(uint64_t)); // 毒化后归还：悬空引用读到 0xDEADBEEFDEADBEEF…
			GC_FREE(ptr); }
		else { free(ptr); crn_assert(0); }
#else
		if (GC_is_heap_ptr(ptr) && GC_base(ptr)==ptr) {
			crn_memset64(ptr, 0xDEADBEEFDEADBEEFULL, GC_size(ptr) / sizeof(uint64_t)); // 毒化后归还：悬空引用读到 0xDEADBEEFDEADBEEF…
			GC_FREE(ptr);
		}
		else { free(ptr); crn_assert(0); }
#endif
    }
    crn_post_gclock(__func__);
}
void crn_gc_free_uncollectable(void* ptr) {
    crn_pre_gclock(__func__);
#ifdef GC_DEBUG
	if (GC_is_heap_ptr(ptr)) { 
		crn_memset64(ptr, 0xDEADBEEFDEADBEEFULL, GC_size(ptr) / sizeof(uint64_t)); // 毒化后归还：悬空引用读到 0xDEADBEEFDEADBEEF…
		GC_FREE(ptr); }
	else { free(ptr); crn_assert(0); }
#else
	if (GC_is_heap_ptr(ptr) && GC_base(ptr)==ptr) {
		crn_memset64(ptr, 0xDEADBEEFDEADBEEFULL, GC_size(ptr) / sizeof(uint64_t)); // 毒化后归还：悬空引用读到 0xDEADBEEFDEADBEEF…
		GC_FREE(ptr); }
	else { free(ptr); crn_assert(0); }
#endif
    crn_post_gclock(__func__);
}
void* crn_gc_calloc(size_t n, size_t size) {
    // assert(cxatomic_getint(&crn_gc_states.incollect)==0); // or deadlock
    // 与 crn_gc_malloc 一致：stopworld 期间不要进 GC，否则会与自定义
    // stopworld 抢分配锁（hashtable resize 走这里，full 场景曾因此死锁）。
#ifdef __APPLE__
#else
    crn_gc_deadlock_detect1();
#endif
    crn_pre_gclock(__func__);
    void* ptr = GC_MALLOC(n*size);
    crn_post_gclock(__func__);
    if (ptr == nilptr) { return ptr; } // OOM: do not memset
    memset(ptr, 0, n*size);
    return ptr;
}
void* crn_gc_malloc_uncollectable(size_t size) {
    // assert(cxatomic_getint(&crn_gc_states.incollect)==0); // or deadlock
    // 同 crn_gc_calloc：stopworld 期间不进 GC 分配路径。
#ifdef __APPLE__
#else
    crn_gc_deadlock_detect1();
#endif
    crn_pre_gclock(__func__);
    void* ptr = GC_MALLOC_UNCOLLECTABLE(size);
    crn_post_gclock(__func__);
    if (ptr == nilptr) { return ptr; } // OOM: do not memset
    memset(ptr, 0, size);
    return ptr;
}

void crn_call_with_alloc_lock(void*(*fnptr)(void* arg1), void* arg) {
    crn_pre_gclock(__func__);
    #ifdef __APPLE__
    // GC_call_with_alloc_lock(fnptr, arg);
    // GC_do_blocking(fnptr, arg);
    GC_call_with_gc_active(fnptr, arg);
    #elif __ANDROID__ || __BIONIC__
    GC_call_with_gc_active(fnptr, arg);
    #else
    // NOTE: enabling this on Linux activates GC_set_stackbottom in the fiber
    // switch path. Verified correct in isolation, but it destabilizes the
    // runtime: corona's GC coordination layer (crn_gc_start/stop_proc,
    // machine parking/wantgclock safepoints, the collector-yield usleep
    // guards) assumes these paths never block on the GC reader lock.
    // s12 showed marker SIGSEGV, in-scenario hangs and exit hangs within a
    // single run. Do not enable without redesigning that coordination.
    // GC_call_with_gc_active(fnptr, arg);
    #endif
    crn_post_gclock(__func__);
}

static void crn_finalizer_fwd(void* ptr, void* fnptr) {
    ((void (*)(void*))fnptr)(ptr);
}
// 返回 NULL 表示 ptr 是合法 GC 对象起始地址；否则返回具体原因。
// 注意：GC_is_heap_ptr() 不是存活判定，已释放/unmap 的块仍可能返回 true；
// 这里只能拦截 NULL、GC 未初始化、非 GC 指针和 interior pointer。
static const char* crn_gc_ptr_reason(void* ptr) {
    if (ptr == nilptr) { return "null"; }
    if (!GC_is_init_called()) { return "gc-not-initialized"; }
    if (!GC_is_heap_ptr(ptr)) { return "not-gc-heap"; }
#ifndef GC_DEBUG
    // GC_DEBUG 下 GC_base() 返回调试头而非用户指针，base==ptr 不成立。
    if (GC_base(ptr) != ptr) { return "interior-pointer"; }
#endif
    return NULL;
}
void crn_set_finalizer(void* ptr, void(*ufin)(void* ptr)) {
    const char* reason = crn_gc_ptr_reason(ptr);
    if (reason != NULL) {
        lerror("crn_set_finalizer drop invalid ptr=%p reason=%s ufin=%p caller=%p\n",
               ptr, reason, (void*)(uintptr_t)ufin,
               __builtin_return_address(0));
        return;
    }
    crn_pre_gclock(__func__);
    if (ufin == NULL) {
        GC_REGISTER_FINALIZER(ptr, NULL, NULL, NULL, NULL);
    }else{
        GC_REGISTER_FINALIZER(ptr, crn_finalizer_fwd, ufin, NULL, NULL);
    }
    crn_post_gclock(__func__);
}

void crn_gc_set_nprocs(int n) {
    char strn[32] = {0};
    snprintf(strn, sizeof(strn)-1, "%d", n);
#if defined(_WIN32)
    _putenv_s("GC_NPROCS", strn);
#else
    setenv("GC_NPROCS", strn, false);
#endif
    // bdwgc default is NCPU-1
}

const char* crn_gc_event_name(GC_EventType evty) {
    switch (evty) {
    case GC_EVENT_START: /* COLLECTION */
        return "clct-start";
    case GC_EVENT_MARK_START:
        return "mark-start";
    case GC_EVENT_MARK_END:
        return "mark-end";
    case GC_EVENT_RECLAIM_START:
        return "reclaim-start";
    case GC_EVENT_RECLAIM_END:
        return "reclaim-end";
    case GC_EVENT_END: /* COLLECTION */
        return "clct-end";
    case GC_EVENT_PRE_STOP_WORLD: /* STOPWORLD_BEGIN */
        return "pre-stopworld";
    case GC_EVENT_POST_STOP_WORLD: /* STOPWORLD_END */
        return "post-stopworld";
    case GC_EVENT_PRE_START_WORLD: /* STARTWORLD_BEGIN */
        return "pre-startworld";
    case GC_EVENT_POST_START_WORLD: /* STARTWORLD_END */
        return "post-startworld";
    case GC_EVENT_THREAD_SUSPENDED:
        return "thread-suspend";
    case GC_EVENT_THREAD_UNSUSPENDED:
        return "thread-unsuspend";
    }
    assert(1==2);
}
#endif
