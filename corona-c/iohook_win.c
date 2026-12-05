#include <pthread.h>
#include "iohook_win.h"

/* W1：Windows 下没有 LD_PRELOAD 式 hook，直接把内部包装指针指向 libc 实现。
 * 未列出的 *_f（socket/read/write/epoll 等）W1 不提供，W2 再接真实后端。 */
pmutex_lock_t pmutex_lock_f = pthread_mutex_lock;
pmutex_trylock_t pmutex_trylock_f = pthread_mutex_trylock;
pmutex_unlock_t pmutex_unlock_f = pthread_mutex_unlock;

pcond_timedwait_t pcond_timedwait_f = pthread_cond_timedwait;
pcond_wait_t pcond_wait_f = pthread_cond_wait;
pcond_signal_t pcond_signal_f = pthread_cond_signal;
pcond_broadcast_t pcond_broadcast_f = pthread_cond_broadcast;

void initHook(void) {
    /* 幂等：futex.c 懒初始化时会调用；指针已是静态初值，这里无需动作。 */
}

/* W1 Windows 没有 LD_PRELOAD 式 hook，被 hook 的函数数为 0。 */
int g_hooked_fncnt = 0;
int crn_hooked_fncnt(void) { return g_hooked_fncnt; }
