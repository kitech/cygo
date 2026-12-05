#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdio.h>
#include <assert.h>
#include <time.h>

#include <gc.h>
#include <coro.h>
//#include <collectc/hashtable.h>
//#include <collectc/array.h>
#include <collect_cds.h>
#include "corona.h"
#include "coronagc.h"
#include "coronapriv.h"
#include "futex.h"
#include "rxilog.h"
#include "corona_util.h"

#include "iohook.h"
extern fcntl_t fcntl_f;
extern getsockopt_t getsockopt_f;
extern setsockopt_t setsockopt_f;
extern int g_hooked_fncnt;
extern int crn_hooked_fncnt(void);

#if defined(LIBGO_SYS_Linux) || defined(LIBGO_SYS_Android)
#include <sys/epoll.h>
extern epoll_wait_t epoll_wait_f;

int crn_epoll_create() {
    int fd = epoll_create1(EPOLL_CLOEXEC);
    return fd;
}
int crn_epoll_wait(int epfd, struct epoll_event *events,
                     int maxevents, int timeout) {
    return epoll_wait_f(epfd, events, maxevents, timeout);
}
#endif

void hello(void*arg) {
    int tid = crn_gettid();
    linfo("called %d %d, %ld\n", arg, tid, time(0));
    // assert(1==2);
    for (int i = 0; i < 9; i++) {
        crn_gc_malloc(15550);
    }
    for (int i = 0; i < 1; i ++) {
        linfo("hello(%d) step. %d %d\n", arg, i, tid);
        sleep(1);
        crn_gc_malloc(25550);
    }
    sleep(2);
    linfo("hello(%d) end %d %ld\n", arg, tid, time(0)); // this tid not begin tid???
    assert(crn_gettid() == tid);
}


// will block no return for ever
static void test_norm_run() {
    sleep(1);
    for (int i = 0; i < 3; i ++) {
        crn_post(hello, (void*)(uintptr_t)(i+1));
    }
    // seems there is race condition when strart up, and malloc big size object below.
    // so collectc once with lucky
    GC_gcollect();
    for (int j=100;;j++) {
        for (int i = 0; i < 9; i ++) {
            crn_gc_malloc(35679);
        }
        crn_post(hello, (void*)(uintptr_t)j);
        int fd = socket(PF_INET, SOCK_STREAM, 0);
        assert(fd>0);
        sleep(1);
        close(fd);
    }
}

static void test_glob_sigsegv_handle(void*arg) {
    memcpy((void*)0x3, (void*)0x4, ((size_t)arg)%5); // no warn
}

static void test_sigsegv_mprot(void*arg) {

}

static void test_stack_overflow(void*arg) {
    char buf[8] = {0};
    for (int i = 0; i < 160; i++) {
        buf[i] = 42;
    }
}

static void test_stack_growth(void*arg) {

}

static corona* nr = nilptr;

int main() {
    extern void initHook(); initHook();
    {
        struct timespec ts = {0, 0};
        g_hooked_fncnt = -1;
        (void)sleep(0);
        (void)usleep(0);
        (void)nanosleep(&ts, 0);
        (void)poll(0, 0, 0);
        if (g_hooked_fncnt < 0) g_hooked_fncnt = -g_hooked_fncnt - 1;
    }
    linfo("main: hooked_fncnt=%d tid=%d\n", crn_hooked_fncnt(), crn_gettid());
    nr = crn_new();
    crn_init(nr);
    crn_wait_init_done(nr);
    linfo("corona init done %d, %d, pth %p\n", 12345, crn_gettid(), pthread_self());

    // test_glob_sigsegv_handle();
    // crn_post(test_glob_sigsegv_handle, (void*)42);

    // test_stack_overflow(0); // main thread catch ok
    // crn_post(test_stack_overflow, (void*)42); // other thread catch ok

    // test_norm_run(); // set dftstksz=5,6,7k, then can trap sigsegv
    test_norm_run();

    sleep(5);
    return 0;
}
