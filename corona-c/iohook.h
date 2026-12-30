#ifndef _HOOK_H_
#define _HOOK_H_

#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>
/* The prototypes below use these types directly.  glibc happens to drag most
 * of them in through <netdb.h>, but the BSD libcs do not, so name them
 * explicitly instead of relying on transitive includes. */
#include <signal.h>        /* sigset_t */
#include <sys/types.h>
#include <sys/time.h>      /* struct timeval */
#include <sys/select.h>    /* fd_set */
#include <sys/socket.h>    /* struct msghdr, struct sockaddr */
#include <sys/uio.h>       /* struct iovec */
#include <netdb.h>
#include <poll.h>

#ifdef __APPLE__
#define LIBGO_SYS_Macos
#elif _WIN32
#define LIBGO_SYS_Windows
#elif defined(__ANDROID__) || defined(__BIONIC__)
#define LIBGO_SYS_Android
#elif defined(__FreeBSD__)
#define LIBGO_SYS_BSD
#define LIBGO_SYS_FreeBSD
#elif defined(__OpenBSD__)
#define LIBGO_SYS_BSD
#define LIBGO_SYS_OpenBSD
#elif defined(__NetBSD__)
#define LIBGO_SYS_BSD
#define LIBGO_SYS_NetBSD
#else
#define LIBGO_SYS_Linux
#endif

#include <pthread.h>
#if !defined(LIBGO_SYS_Windows)
#include <sys/ioctl.h>
#endif
#if defined(LIBGO_SYS_Linux) || defined(LIBGO_SYS_Android)
#include <sys/epoll.h>
#include <sys/inotify.h>
#endif
#if defined(LIBGO_SYS_Macos)
#include <sys/event.h>
#include <ifaddrs.h>
#endif

typedef int (*pipe_t)(int pipefd[2]);
extern pipe_t pipe_f;

#if defined(LIBGO_SYS_Linux) || defined(LIBGO_SYS_Android)

typedef int (*pipe2_t)(int pipefd[2], int flags);
extern pipe2_t pipe2_f;
typedef int(*inotify_init_t)();
extern inotify_init_t inotify_init_f;
typedef int(*inotify_init1_t)(int flags);
extern inotify_init1_t inotify_init1_f;
#endif

typedef int (*socket_t)(int domain, int type, int protocol);
extern socket_t socket_f;

typedef int (*socketpair_t)(int domain, int type, int protocol, int sv[2]);
extern socketpair_t socketpair_f;

typedef int(*connect_t)(int, const struct sockaddr *, socklen_t);
extern connect_t connect_f;

typedef ssize_t(*read_t)(int, void *, size_t);
extern read_t read_f;

typedef ssize_t(*readv_t)(int, const struct iovec *, int);
extern readv_t readv_f;

typedef ssize_t(*recv_t)(int sockfd, void *buf, size_t len, int flags);
extern recv_t recv_f;

typedef ssize_t(*recvfrom_t)(int sockfd, void *buf, size_t len, int flags,
        struct sockaddr *src_addr, socklen_t *addrlen);
extern recvfrom_t recvfrom_f;

typedef ssize_t(*recvmsg_t)(int sockfd, struct msghdr *msg, int flags);
extern recvmsg_t recvmsg_f;

typedef ssize_t(*write_t)(int, const void *, size_t);
extern write_t write_f;

typedef ssize_t(*writev_t)(int, const struct iovec *, int);
extern writev_t writev_f;

typedef ssize_t(*send_t)(int sockfd, const void *buf, size_t len, int flags);
extern send_t send_f;

typedef ssize_t(*sendto_t)(int sockfd, const void *buf, size_t len, int flags,
        const struct sockaddr *dest_addr, socklen_t addrlen);
extern sendto_t sendto_f;

typedef ssize_t(*sendmsg_t)(int sockfd, const struct msghdr *msg, int flags);
extern sendmsg_t sendmsg_f;

typedef int(*poll_t)(struct pollfd *fds, nfds_t nfds, int timeout);
extern poll_t poll_f;

typedef int (*ppoll_t)(struct pollfd *fds, nfds_t nfds,
                       const struct timespec *tmo_p, const sigset_t *sigmask);
extern ppoll_t ppoll_f;

#if defined(LIBGO_SYS_Linux) || defined(LIBGO_SYS_Android)
typedef int (*epoll_wait_t)(int epfd, struct epoll_event *events,
        int maxevents, int timeout);
extern epoll_wait_t epoll_wait_f;
#elif defined(LIBGO_SYS_FreeBSD)
#endif

typedef int(*select_t)(int nfds, fd_set *readfds, fd_set *writefds,
        fd_set *exceptfds, struct timeval *timeout);
extern select_t select_f;

typedef int(*pselect_t)(int nfds, fd_set *readfds, fd_set *writefds,
        fd_set *exceptfds, const struct timespec *timeout, const sigset_t *sigmask);
extern pselect_t pselect_f;

#if defined(LIBGO_SYS_Macos)
typedef int (*kqueue_t)(void);
extern kqueue_t kqueue_f;

typedef int (*kevent_t)(int kq, const struct kevent *changelist, int nchanges,
                        struct kevent *eventlist, int nevents,
                        const struct timespec *timeout);
extern kevent_t kevent_f;

typedef int (*kevent64_t)(int kq, const struct kevent64_s *changelist, int nchanges,
                          struct kevent64_s *eventlist, int nevents,
                          unsigned int flags, const struct timespec *timeout);
extern kevent64_t kevent64_f;

typedef ssize_t (*pread_t)(int fd, void *buf, size_t count, off_t offset);
extern pread_t pread_f;

typedef ssize_t (*pwrite_t)(int fd, const void *buf, size_t count, off_t offset);
extern pwrite_t pwrite_f;

typedef ssize_t (*preadv_t)(int fd, const struct iovec *iov, int iovcnt, off_t offset);
extern preadv_t preadv_f;

typedef ssize_t (*pwritev_t)(int fd, const struct iovec *iov, int iovcnt, off_t offset);
extern pwritev_t pwritev_f;

struct crn_kevent_qos_s {
    uint64_t ident;
    int16_t filter;
    uint16_t flags;
    int32_t qos;
    uint64_t udata;
    uint32_t fflags;
    uint32_t xflags;
    int64_t data;
    uint64_t ext[4];
};

typedef int (*kevent_qos_t)(int kq, const struct crn_kevent_qos_s *changelist,
                            int nchanges, struct crn_kevent_qos_s *eventlist,
                            int nevents, void *data_out, size_t *data_available,
                            unsigned int flags);
extern kevent_qos_t kevent_qos_f;

typedef int (*kevent_id_t)(uint64_t id, const struct crn_kevent_qos_s *changelist,
                           int nchanges, struct crn_kevent_qos_s *eventlist,
                           int nevents, void *data_out, size_t *data_available,
                           unsigned int flags);
extern kevent_id_t kevent_id_f;

#if !defined(__MAC_OS_X_VERSION_MAX_ALLOWED) || __MAC_OS_X_VERSION_MAX_ALLOWED < 101100
typedef struct crn_sa_endpoints {
    unsigned int sae_srcif;
    const struct sockaddr *sae_srcaddr;
    socklen_t sae_srcaddrlen;
    const struct sockaddr *sae_dstaddr;
    socklen_t sae_dstaddrlen;
} sa_endpoints_t;
typedef uint32_t sae_associd_t;
typedef uint32_t sae_connid_t;
#endif

typedef int (*connectx_t)(int socket, const sa_endpoints_t *endpoints,
                          sae_associd_t associd, unsigned int flags,
                          const struct iovec *iov, unsigned int iovcnt,
                          size_t *len, sae_connid_t *connid);
extern connectx_t connectx_f;

struct sf_hdtr;
typedef int (*sendfile_t)(int fd, int s, off_t offset, off_t *len,
                          struct sf_hdtr *hdtr, int flags);
extern sendfile_t sendfile_f;

typedef int (*bind_t)(int fd, const struct sockaddr *addr, socklen_t addrlen);
extern bind_t bind_f;

typedef int (*listen_t)(int fd, int backlog);
extern listen_t listen_f;

typedef int (*shutdown_t)(int fd, int how);
extern shutdown_t shutdown_f;

typedef int (*getsockname_t)(int fd, struct sockaddr *addr, socklen_t *len);
extern getsockname_t getsockname_f;

typedef int (*getpeername_t)(int fd, struct sockaddr *addr, socklen_t *len);
extern getpeername_t getpeername_f;

typedef int (*getifaddrs_t)(struct ifaddrs **ifap);
extern getifaddrs_t getifaddrs_f;

typedef struct hostent *(*gethostbyname_t)(const char *name);
extern gethostbyname_t gethostbyname_f;

typedef struct hostent *(*gethostbyname2_t)(const char *name, int af);
extern gethostbyname2_t gethostbyname2_f;

typedef struct hostent *(*gethostbyaddr_t)(const void *addr, socklen_t len, int type);
extern gethostbyaddr_t gethostbyaddr_f;

typedef int (*getnameinfo_t)(const struct sockaddr *sa, socklen_t salen,
                             char *host, socklen_t hostlen,
                             char *serv, socklen_t servlen, int flags);
extern getnameinfo_t getnameinfo_f;
#endif

typedef int(*accept_t)(int sockfd, struct sockaddr *addr, socklen_t *addrlen);
extern accept_t accept_f;

typedef unsigned int(*sleep_t)(unsigned int seconds);
extern sleep_t sleep_f;

typedef int (*usleep_t)(useconds_t usec);
extern usleep_t usleep_f;

typedef int(*nanosleep_t)(const struct timespec *req, struct timespec *rem);
extern nanosleep_t nanosleep_f;

// new-syscall
typedef int(*close_t)(int);
extern close_t close_f;

typedef int(*fcntl_t)(int __fd, int __cmd, ...);
extern fcntl_t fcntl_f;

typedef int(*ioctl_t)(int fd, unsigned long int request, ...);
extern ioctl_t ioctl_f;

typedef int (*getsockopt_t)(int sockfd, int level, int optname,
        void *optval, socklen_t *optlen);
extern getsockopt_t getsockopt_f;

typedef int (*setsockopt_t)(int sockfd, int level, int optname,
        const void *optval, socklen_t optlen);
extern setsockopt_t setsockopt_f;

typedef int(*dup_t)(int);
extern dup_t dup_f;

typedef int(*dup2_t)(int, int);
extern dup2_t dup2_f;

typedef int(*dup3_t)(int, int, int);
extern dup3_t dup3_f;

typedef int (*fclose_t)(FILE *fp);
extern fclose_t fclose_f;

typedef FILE*(*fopen_t)(const char *pathname, const char *mode);
extern fopen_t fopen_f;
typedef int (*open_t)(const char *pathname, int flags, mode_t mode);
extern open_t open_f;
typedef int (*open64_t)(const char *pathname, int flags, mode_t mode);
extern open64_t open64_f;
typedef int (*creat_t)(const char *pathname, mode_t mode);
extern creat_t creat_f;
typedef int (*openat_t)(int dirfd, const char *pathname, int flags, mode_t mode);
extern openat_t openat_f;
typedef FILE *(*fdopen_t)(int fd, const char *mode);
extern fdopen_t fdopen_f;
typedef int (*eventfd_t)(unsigned int initval, int flags);
extern eventfd_t eventfd_f;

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

#if defined(LIBGO_SYS_Linux) || defined(LIBGO_SYS_Android)
// DNS by libcares
// gethostent

// gethostbyname
// gethostbyname_r
typedef int (*gethostbyname_r_t) (const char *__restrict __name,
			    struct hostent *__restrict __result_buf,
			    char *__restrict __buf, size_t __buflen,
			    struct hostent **__restrict __result,
			    int *__restrict __h_errnop);
extern gethostbyname_r_t gethostbyname_r_f;
// gethostbyname2
// gethostbyname2_r
typedef int (*gethostbyname2_r_t) (const char *name, int af,
        struct hostent *ret, char *buf, size_t buflen,
        struct hostent **result, int *h_errnop);
extern gethostbyname2_r_t gethostbyname2_r_f;
// gethostbyaddr
// gethostbyaddr_r
typedef int (*gethostbyaddr_r_t) (const void *addr, socklen_t len, int type,
        struct hostent *ret, char *buf, size_t buflen,
        struct hostent **result, int *h_errnop);
extern gethostbyaddr_r_t gethostbyaddr_r_f;
#endif



    extern bool setTcpConnectTimeout(int fd, int milliseconds);

#if defined(LIBGO_SYS_Linux) || defined(LIBGO_SYS_Android)
    // libgo提供的协程版epoll_wait接口
    extern int libgo_epoll_wait(int epfd, struct epoll_event *events,
            int maxevents, int timeout);
#endif
    extern void initHook();



#endif
