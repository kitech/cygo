#ifndef _IOHOOK_WIN_H_
#define _IOHOOK_WIN_H_

#include <pthread.h>
#include <time.h>

/* Windows 最小 iohook 替身：W1 只提供 futex.c 需要的 pthread 包装指针，
 * 真实 IO hook（socket/read/write/epoll 等）留到 W2。 */

typedef int (*pmutex_lock_t)(pthread_mutex_t *mutex);
extern pmutex_lock_t pmutex_lock_f;
typedef int (*pmutex_trylock_t)(pthread_mutex_t *mutex);
extern pmutex_trylock_t pmutex_trylock_f;
typedef int (*pmutex_unlock_t)(pthread_mutex_t *mutex);
extern pmutex_unlock_t pmutex_unlock_f;

typedef int (*pcond_timedwait_t)(pthread_cond_t *restrict cond,
                                 pthread_mutex_t *restrict mutex,
                                 const struct timespec *restrict abstime);
extern pcond_timedwait_t pcond_timedwait_f;
typedef int (*pcond_wait_t)(pthread_cond_t *restrict cond,
                            pthread_mutex_t *restrict mutex);
extern pcond_wait_t pcond_wait_f;
typedef int (*pcond_signal_t)(pthread_cond_t *cond);
extern pcond_signal_t pcond_signal_f;
typedef int (*pcond_broadcast_t)(pthread_cond_t *cond);
extern pcond_broadcast_t pcond_broadcast_f;

void initHook(void);

/* 未经过 detour 的原始 Sleep（GC/调度内部使用）；ms 同 Win32 DWORD。 */
void crn_win_raw_sleep(unsigned long ms);

/* W2：真实 inline hook 的显式安装入口。当前只编译，不在主流程调用。 */
void crn_win_hook_install(void);
int crn_win_hook_ready(void);
int crn_win_hook_errs(void);
long crn_win_hook_hits(void);

#endif
