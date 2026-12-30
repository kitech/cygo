#include "iohook.h"
#include "iohookcb.h"
#include "yieldtypes.h"
#include <time.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#if defined(LIBGO_SYS_Macos)
# include <mach-o/dyld.h>
# include <mach-o/loader.h>
# include "fishhook.h"
#endif
#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <poll.h>
#if defined(LIBGO_SYS_Linux)
# include <sys/epoll.h>
# include <sys/inotify.h>
#elif defined(LIBGO_SYS_FreeBSD)
# include <sys/event.h>
# include <sys/time.h>
#elif defined(LIBGO_SYS_Macos)
# include <sys/event.h>
# include <sys/time.h>
#endif

/* Mach-O needs weak_import for undefined symbols; ELF (Linux/Android/BSD)
 * uses plain weak.  macOS and the BSD family had no branch here at all,
 * which left ATTRIBUTE_WEAK undefined and broke the build. */
#if defined(LIBGO_SYS_Macos)
# define ATTRIBUTE_WEAK __attribute__((weak_import))
#else
# define ATTRIBUTE_WEAK __attribute__((weak))
#endif

pipe_t pipe_f = NULL;
socket_t socket_f = NULL;
socketpair_t socketpair_f = NULL;
connect_t connect_f = NULL;
read_t read_f = NULL;
readv_t readv_f = NULL;
recv_t recv_f = NULL;
recvfrom_t recvfrom_f = NULL;
recvmsg_t recvmsg_f = NULL;
write_t write_f = NULL;
writev_t writev_f = NULL;
send_t send_f = NULL;
sendto_t sendto_f = NULL;
sendmsg_t sendmsg_f = NULL;
poll_t poll_f = NULL;
ppoll_t ppoll_f = NULL;
select_t select_f = NULL;
pselect_t pselect_f = NULL;
accept_t accept_f = NULL;
sleep_t sleep_f = NULL;
usleep_t usleep_f = NULL;
nanosleep_t nanosleep_f = NULL;
int g_hooked_fncnt = 0;

close_t close_f = NULL;
fcntl_t fcntl_f = NULL;
ioctl_t ioctl_f = NULL;
getsockopt_t getsockopt_f = NULL;
setsockopt_t setsockopt_f = NULL;
dup_t dup_f = NULL;
dup2_t dup2_f = NULL;
dup3_t dup3_f = NULL;
fclose_t fclose_f = NULL;
fopen_t fopen_f = NULL;
open_t open_f = NULL;
open64_t open64_f = NULL;
creat_t creat_f = NULL;
openat_t openat_f = NULL;
fdopen_t fdopen_f = NULL;
eventfd_t eventfd_f = NULL;
pmutex_lock_t pmutex_lock_f = NULL;
pmutex_trylock_t pmutex_trylock_f = NULL;
pmutex_unlock_t pmutex_unlock_f = NULL;
pcond_timedwait_t pcond_timedwait_f = NULL;
pcond_wait_t pcond_wait_f = NULL;
pcond_signal_t pcond_signal_f = NULL;
pcond_broadcast_t pcond_broadcast_f = NULL;

#if defined(LIBGO_SYS_Linux) || defined(LIBGO_SYS_Android)
inotify_init_t inotify_init_f = NULL;
inotify_init1_t inotify_init1_f = NULL;

pipe2_t pipe2_f = NULL;
gethostbyname_r_t gethostbyname_r_f = NULL;
gethostbyname2_r_t gethostbyname2_r_f = NULL;
gethostbyaddr_r_t gethostbyaddr_r_f = NULL;
epoll_wait_t epoll_wait_f = NULL;
#elif defined(LIBGO_SYS_FreeBSD)
#endif

#if defined(LIBGO_SYS_Macos)
kqueue_t kqueue_f = NULL;
kevent_t kevent_f = NULL;
kevent64_t kevent64_f = NULL;
pread_t pread_f = NULL;
pwrite_t pwrite_f = NULL;
preadv_t preadv_f = NULL;
pwritev_t pwritev_f = NULL;
kevent_qos_t kevent_qos_f = NULL;
kevent_id_t kevent_id_f = NULL;
connectx_t connectx_f = NULL;
sendfile_t sendfile_f = NULL;
bind_t bind_f = NULL;
listen_t listen_f = NULL;
shutdown_t shutdown_f = NULL;
getsockname_t getsockname_f = NULL;
getpeername_t getpeername_f = NULL;
getifaddrs_t getifaddrs_f = NULL;
gethostbyname_t gethostbyname_f = NULL;
gethostbyname2_t gethostbyname2_f = NULL;
gethostbyaddr_t gethostbyaddr_f = NULL;
getnameinfo_t getnameinfo_f = NULL;
#endif


// #include "hookcb.h"
#include "coronapriv.h"

int pipe(int pipefd[2])
{
    if (!socket_f) initHook();
    linfo("%d %p\n", pipefd[0], pipefd);

    int rv = pipe_f(pipefd);
    if (rv == 0) {
        if (crn_in_procer()) {
            hookcb_oncreate(pipefd[0], FDISPIPE, false, 0,0,0);
            hookcb_oncreate(pipefd[1], FDISPIPE, false, 0,0,0);
        }
    }
    return rv;
}
int __pipe(int pipefd[2]) {
    linfo("%d\n", 11233456);
    assert(1==2);
}
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif

#if defined(LIBGO_SYS_Linux)
// why not hooked of glib2 use?
int pipe2(int pipefd[2], int flags)
{
    // if (crn_in_procer())
    if (!pipe2_f) initHook();
    // linfo("%d\n", flags);

    int rv = pipe2_f(pipefd, flags);
    if (rv == 0) {
        hookcb_oncreate(pipefd[0], FDISPIPE, !!(flags&O_NONBLOCK), 0,0,0);
        hookcb_oncreate(pipefd[1], FDISPIPE, !!(flags&O_NONBLOCK), 0,0,0);
    }
    return rv;
}
ATTRIBUTE_WEAK int __pipe2(int pipefd[2], int flags) {
    linfo("%d\n", flags);
    assert(1==2);
}

int inotify_init() {
    if (!inotify_init_f) initHook();
    // linfo("%d\n", 0);
    int rv = inotify_init_f();
    if (rv > 0) {
        hookcb_oncreate(rv, FDISPIPE, 0, 0,0,0);
    }
    return rv;
}
int inotify_init1(int flags) {
    if (!inotify_init1_f) initHook();
    int rv = inotify_init1_f(flags);
    // linfo("%d fd=%d %d %d\n", flags, rv, IN_NONBLOCK, IN_CLOEXEC);
    if (rv > 0) {
        hookcb_oncreate(rv, FDISPIPE, !!(flags&IN_NONBLOCK), 0,0,0);
    }
    return rv;
}
#endif

int socket(int domain, int type, int protocol)
{
    // if (!crn_in_procer()) return;
    if (!socket_f) initHook();
    // linfo("socket_f=%p\n", socket_f);

    int sock = socket_f(domain, type, protocol);
    if (sock >= 0) {
        hookcb_oncreate(sock, FDISSOCKET, false, domain, type, protocol);
        // linfo("task(%s) hook socket, returns %d nb %d.\n", "", sock, fd_is_nonblocking(sock));
        // linfo("domain=%d type=%s(%d) socket=%d\n", domain, type==SOCK_STREAM ? "tcp" : "what", type, sock);
    }

    return sock;
}

int socketpair(int domain, int type, int protocol, int sv[2])
{
    if (!socketpair_f) initHook();
    if (!crn_in_procer()) return socketpair_f(domain, type, protocol, sv);
    // linfo("%d\n", type);

    int rv = socketpair_f(domain, type, protocol, sv);
    if (rv == 0) {
        hookcb_oncreate(sv[0], FDISSOCKET, false, domain, type, protocol);
        hookcb_oncreate(sv[1], FDISSOCKET, false, domain, type, protocol);
    }
    return rv;
}

// ioctl read/write queue
static int crn_getiocq(int fd, int isout)  {
    // fix macos
#ifndef TIOCINQ
#ifdef FIONREAD
#define TIOCINQ FIONREAD
#else
#define TIOCINQ 0x541B
#endif
#endif

    int val = 0;
    int rv = ioctl_f(fd, isout>0 ? TIOCOUTQ : TIOCINQ, &val);
    if (rv == -1) {
        //         vpp.prtcerr('getiocinq $fd')
    }
    if (rv == -1) {
        // return 0
    }
    // assert rv != -1
    return val;
}

// iswr > 0, it length would send
static int crn_fd_would_blocking(int fd, int iswr) {

    fd_set read_fds;
    struct timeval timeout = {.tv_sec=0, .tv_usec=0};
    int fd_stdin = fd;//fileno(stdin); // Get file descriptor for stdin
    int activity;

    if (fd_is_nonblocking(fd)) {
        return 0;
    }

    if (fd >= FD_SETSIZE) {
        if (!poll_f) initHook();
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = iswr ? POLLOUT : POLLIN;
        pfd.revents = 0;
        int pr = poll_f(&pfd, 1, 0);
        if (pr < 0) {
            perror("poll error");
            return -1;
        }
        if (pr == 0) {
            return 1;
        }
        return 0;
    }

    // Clear the file descriptor set
    FD_ZERO(&read_fds);
    // Add stdin to the set
    FD_SET(fd_stdin, &read_fds);
    int bytes = 0;

    // Wait for activity on the file descriptor
    if (iswr) {
        activity = select_f(fd_stdin + 1, NULL, &read_fds, NULL, &timeout);
        bytes = crn_getiocq(fd, iswr);
        if (bytes>0) lwarn("sendbuf used %d %d\n", fd, bytes);
    }else{
        activity = select_f(fd_stdin + 1, &read_fds, NULL, NULL, &timeout);
    }

    // printf("activity=%d, %s\n", activity, strerror(activity));
    if (activity < 0) {
        perror("select error");
        return activity;
    } else if (activity == 0) {
        // printf("would blocking %d iswr %d... %s:%d\n", fd, iswr, __FILE__, __LINE__);
        return 1;
    } else {
        return 0; // nonblocking
    }
}

int crn_socket_geterr(int sock) {
    // Check the socket's status to confirm success or failure
    int so_error;
    socklen_t len = sizeof(so_error);
    getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_error, &len);
    return so_error;
}

int connect(int fd, const struct sockaddr *addr, socklen_t addrlen)
{
    if (!connect_f) initHook();
    if (!crn_in_procer()) return connect_f(fd, addr, addrlen);
    linfo("%d\n", fd);

    if (fd_is_nonblocking(fd)) return connect_f(fd, addr, addrlen);
    assert(!fd_is_nonblocking(fd));

    // handle blocking fd now
    // temporary set to O_NONBLOCING
    fd_set_nonblocking(fd, true);
    time_t btime = time(0);
    for (int i = 0;; i++) {
        char buf[200] = {0};
        struct sockaddr_in* sa = (struct sockaddr_in*) addr;
        // linfo("blocking?? fd=%d %d\n", fd, fd_is_nonblocking(fd));

        int rv = connect_f(fd, addr, addrlen);
        int eno = rv < 0 ? errno : 0;
        if (rv >= 0) {
            linfo("connect ok %d %d, %d, %d\n", fd, errno, time(0)-btime, i);
            fd_set_nonblocking(fd, false);
            return rv;
        }
        if (eno != EINPROGRESS && eno != EALREADY && eno != EWOULDBLOCK) {
            linfo("Unknown %d %d %d %d %s\n", fd, rv, eno, i, strerror(eno));
            fd_set_nonblocking(fd, false);
            return rv;
        }
        int soerr = crn_socket_geterr(fd);
        linfo("yield %d(%d) %d %d %s\n", fd, soerr, rv, eno, strerror(eno));
        if (soerr != 0) { fd_set_nonblocking(fd, false); return -1; }
        crn_procer_yield(fd, YIELD_TYPE_CONNECT);
    }
    assert(0); // unreachable
}

int accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen)
{
    if (!accept_f) initHook();
    if (!crn_in_procer()) return accept_f(sockfd, addr, addrlen);

    // linfo("%d fdnb=%d\n", sockfd, fd_is_nonblocking(sockfd));
    while(1){
        int beblk = crn_fd_would_blocking(sockfd, 0);
        if (beblk<0) { return beblk; }
        if (beblk) {
            linfo("accept yield %d\n", sockfd);
            crn_procer_yield(sockfd, YIELD_TYPE_ACCEPT);
            continue;
        }

        int rv = accept_f(sockfd, addr, addrlen);
        int eno = rv < 0 ? errno : 0;
        if (rv >= 0) {
            hookcb_oncreate(rv, FDISSOCKET, false, AF_INET, SOCK_STREAM, 0);
            linfo("%d fdnb=%d newfd=%d newnb=%d\n", sockfd, fd_is_nonblocking(sockfd),
                  rv, fd_is_nonblocking(rv));
            return rv;
        }
        if (eno != EINPROGRESS && eno != EAGAIN) {
            linfo("fd=%d err=%d eno=%d err=%s\n", sockfd, rv, errno, strerror(errno));
            return rv;
        }
	return rv;
    }
    assert(1==2); // unreachable
}

ssize_t read(int fd, void *buf, size_t count)
{
    if (!read_f) initHook();
    if (!crn_in_procer()) return read_f(fd, buf, count);

    while (1){
        int beblk = crn_fd_would_blocking(fd, 0);
        if (beblk<0) { return beblk; }
        if (beblk) {
            crn_procer_yield(fd, YIELD_TYPE_READ);
            continue;
        }

        ssize_t rv = read_f(fd, buf, count);
        int eno = rv < 0 ? errno : 0;
        if (rv >= 0) {
            return rv;
        }
        if (eno != EINPROGRESS && eno != EAGAIN) {
            linfo("fd=%d err=%d eno=%d err=%s\n", fd, rv, errno, strerror(errno));
            return rv;
        }
        bool inpoll = hookcb_getin_poll(fd, true);
        // linfo("read yeild %d n %d nb %d inpoll %d\n", fd, count, fd_is_nonblocking(fd), inpoll);
        if (inpoll) { // dont yeild inpoll fd read
            // hookcb_setin_poll(fd, false, true); // cannot clear flag, or unexpected yeild/suspend
            return rv;
        }
	return rv;
    }
    assert(1==2); // unreachable
}

ssize_t readv(int fd, const struct iovec *iov, int iovcnt)
{
    if (!readv_f) initHook();
    if (!crn_in_procer()) return readv_f(fd, iov, iovcnt);
    linfo("%d\n", fd);
    assert(1==2);
}

int fd_is_valid(int fd)
{
    return fcntl_f(fd, F_GETFD) != -1 || errno != EBADF;
}
ssize_t recv(int sockfd, void *buf, size_t len, int flags)
{
    if (!recv_f) initHook();
    if (!crn_in_procer()) return recv_f(sockfd, buf, len, flags);
    // linfo("%d %d %d\n", sockfd, len, flags);

    while (1) {
        int beblk = crn_fd_would_blocking(sockfd, 0);
        if (beblk<0) { return beblk; }
        if (beblk && (flags & MSG_DONTWAIT)) {
            errno = EWOULDBLOCK;
            return -1;
        }
        if (beblk) {
            crn_procer_yield(sockfd, YIELD_TYPE_RECV);
            continue;
        }

        ssize_t rv = recv_f(sockfd, buf, len, flags);
        int eno = rv < 0 ? errno : 0;
        if (rv == 0) {
            hookcb_onclose(sockfd);
        }
        if (rv >= 0) {
            return rv;
        }
        if (eno != EINPROGRESS && eno != EAGAIN) {
            linfo("fd=%d err=%d eno=%d err=%s\n", sockfd, rv, errno, strerror(errno));
            return rv;
        }
        int fdvalid = fd_is_valid(sockfd);
        if (fdvalid != 1) {
            linfo("invalid fd=%d val=%d\n", sockfd, fdvalid);
            // assert(fd_is_valid(sockfd) == 1);
            errno = EBADF;
            return -1;
        }
	linfo("fd=%d err=%d eno=%d err=%s\n", sockfd, rv, errno, strerror(errno));
	return rv;

    }
    assert(1==2); // unreachable
}

ssize_t recvfrom(int sockfd, void *buf, size_t len, int flags,
        struct sockaddr *src_addr, socklen_t *addrlen)
{
    if (!recvfrom_f) initHook();
    if (!crn_in_procer()) return recvfrom_f(sockfd, buf, len, flags, src_addr, addrlen);

    struct timeval btv = {0};
    struct timeval etv = {0};
    gettimeofday(&btv, 0);
    // linfo("%d %ld.%ld\n", sockfd, btv.tv_sec, btv.tv_usec);
    while (1){
        int beblk = crn_fd_would_blocking(sockfd, 0);
        if (beblk<0) { return beblk; }
        if (beblk && (flags & MSG_DONTWAIT)) {
            errno = EWOULDBLOCK;
            return -1;
        }
        if (beblk) {
            crn_procer_yield(sockfd, YIELD_TYPE_RECVFROM);
            continue;
        }

        ssize_t rv = recvfrom_f(sockfd, buf, len, flags, src_addr, addrlen);
        int eno = rv < 0 ? errno : 0;
        gettimeofday(&etv, 0);
        // linfo("%d %ld.%ld\n", sockfd, etv.tv_sec, etv.tv_usec);
        if (rv >= 0) {
            return rv;
        }
        if (eno != EINPROGRESS && eno != EAGAIN) {
            linfo("fd=%d rv=%d eno=%d err=%s\n", sockfd, rv, eno, strerror(eno));
            return rv;
        }
	return rv;
    }
    assert(1==2); // unreachable
}

ssize_t recvmsg(int sockfd, struct msghdr *msg, int flags)
{
    if (!recvmsg_f) initHook();
    if (!crn_in_procer()) return recvmsg_f(sockfd, msg, flags);

    // linfo("%d fdnb=%d flags=%d\n", sockfd, fd_is_nonblocking(sockfd), flags);
    assert(fd_is_nonblocking(sockfd)==1);
    time_t btime = time(0);
    for (int i = 0; ; i ++){
        int beblk = crn_fd_would_blocking(sockfd, 0);
        if (beblk<0) { return beblk; }
        if (beblk && (flags & MSG_DONTWAIT)) {
            errno = EWOULDBLOCK;
            return -1;
        }
        if (beblk) {
            crn_procer_yield(sockfd, YIELD_TYPE_RECVMSG);
            continue;
        }

        ssize_t rv = recvmsg_f(sockfd, msg, flags);
        int eno = rv < 0 ? errno : 0;
        if (rv >= 0) {
            return rv;
        }

        fdcontext* fdctx = hookcb_get_fdcontext(sockfd);
        bool isudp = fdcontext_is_socket(fdctx) && !fdcontext_is_tcpsocket(fdctx);
        bool isnb = fd_is_nonblocking(sockfd);
        // linfo("fd=%d isudp=%d rv=%d eno=%d err=%s\n", sockfd, isudp, rv, eno, strerror(eno));

        if (eno != EINPROGRESS && eno != EAGAIN && eno != EWOULDBLOCK) {
            linfo("fd=%d fdnb=%d rv=%d eno=%d err=%s\n", sockfd, isnb, rv, eno, strerror(eno));
            return rv;
        }
        // hotfix xlib fd nowait
        if (eno == EAGAIN && fdcontext_get_fdtype(fdctx) == FDXLIB) { return rv; }
	return rv;
    }
    assert(1==2); // unreachable
}

ssize_t write(int fd, const void *buf, size_t count)
{
    if (!write_f) initHook();
    if (!crn_in_procer()) return write_f(fd, buf, count);
    if (fd == 1 || fd == 2) return write_f(fd, buf, count);
    linfo("%d %d\n", fd, count);

    while(1){
        int beblk = crn_fd_would_blocking(fd, count);
        if (beblk<0) { return beblk; }
        if (beblk) {
            crn_procer_yield(fd, YIELD_TYPE_WRITE);
            continue;
        }

        ssize_t rv = write_f(fd, buf, count);
        int eno = rv < 0 ? errno : 0;
        // linfo("wrote fd=%d rv=%d\n", fd, rv);
        if (rv >= 0) {
            return rv;
        }
        if (eno != EINPROGRESS && eno != EAGAIN) {
            linfo("fd=%d rv=%d eno=%d err=%s\n", fd, rv, eno, strerror(eno));
            return rv;
        }

        bool inpoll = hookcb_getin_poll(fd, false);
        linfo("write yeild %d n %d nb %d inpoll %d\n", fd, count, fd_is_nonblocking(fd), inpoll);
	return rv;
    }
    assert(1==2); // unreachable
}

ssize_t writev(int fd, const struct iovec *iov, int iovcnt)
{
    if (!writev_f) initHook();
    if (!crn_in_procer()) return writev_f(fd, iov, iovcnt);

    int totlen = 0;
    for (int i = 0; i < iovcnt; i++) { totlen += iov[i].iov_len; }
    linfo("%d %d %d\n", fd, iovcnt, totlen);

    // assert(fd_is_nonblocking(fd) == 1);
    while (true) {
        int beblk = crn_fd_would_blocking(fd, 1);
        if (beblk<0) { return beblk; }
        if (beblk) {
            crn_procer_yield(fd, YIELD_TYPE_WRITE);
            continue;
        }

        ssize_t rv = writev_f(fd, iov, iovcnt);
        int eno = rv < 0 ? errno : 0;
        if (rv >= 0) {
            assert(rv == totlen);
            return rv;
        }
        if (eno != EINPROGRESS && eno != EAGAIN) {
            linfo("fd=%d rv=%d eno=%d err=%s\n", fd, rv, eno, strerror(eno));
            return rv;
        }
        // linfo("writev yield fd=%d rv=%d len=%d\n", fd, rv, totlen);
	return rv;
    }
    assert(1==2);
}

ssize_t send(int sockfd, const void *buf, size_t len, int flags)
{
    if (!send_f) initHook();
    if (!crn_in_procer()) return send_f(sockfd, buf, len, flags);
    linfo("%d %d %d fdnb=%d\n", sockfd, len, flags, fd_is_nonblocking(sockfd));

    int msgnosig = 0;
#ifdef __APPLE__
#elif _WIN32
#else
    msgnosig = MSG_NOSIGNAL;
#endif

    flags |= msgnosig; // fix SIGPIPE and exit with errro code 141
    while (true) {
        int beblk = crn_fd_would_blocking(sockfd, len);
        if (beblk<0) { return beblk; }
        if (beblk) {
            crn_procer_yield(sockfd, YIELD_TYPE_SEND);
            continue;
        }

        ssize_t rv = send_f(sockfd, buf, len, flags);
        int eno = rv < 0 ? errno : 0;
        if (rv >= 0) {
            assert(rv == len);
            return rv;
        }

        if (eno != EINPROGRESS && eno != EAGAIN) {
            linfo("fd=%d rv=%d eno=%d err=%s\n", sockfd, rv, eno, strerror(eno));
            return rv;
        }
	return rv;
    }
    assert(1==2); // unreachable
}

ssize_t sendto(int sockfd, const void *buf, size_t len, int flags,
        const struct sockaddr *dest_addr, socklen_t addrlen)
{
    if (!sendto_f) initHook();
    if (!crn_in_procer()) return sendto_f(sockfd, buf, len, flags, dest_addr, addrlen);
    linfo("%d %p\n", sockfd, crn_fiber_getcur());

    while(1) {
        int beblk = crn_fd_would_blocking(sockfd, len);
        if (beblk<0) { return beblk; }
        if (beblk) {
            crn_procer_yield(sockfd, YIELD_TYPE_SEND);
            continue;
        }

        int rv = sendto_f(sockfd, buf, len, flags, dest_addr, addrlen);
        if (rv >= 0) {
            return rv;
        }
        linfo("%d len %d %d %s\n", rv, len, errno, strerror(errno));
        return rv;
    }

    assert(1==2);
    return -1;
}

ssize_t sendmsg(int sockfd, const struct msghdr *msg, int flags)
{
    if (!sendmsg_f) initHook();
    if (!crn_in_procer()) return sendmsg_f(sockfd, msg, flags);
    linfo("%d fdnb=%d\n", sockfd, fd_is_nonblocking(sockfd));

    while (1){
        int beblk = crn_fd_would_blocking(sockfd, 1);
        if (beblk<0) { return beblk; }
        if (beblk) {
            crn_procer_yield(sockfd, YIELD_TYPE_SENDMSG);
            continue;
        }

        ssize_t rv = sendmsg_f(sockfd, msg, flags);
        int eno = rv < 0 ? errno : 0;
        if (rv >= 0) {
            return rv;
        }
        if (eno != EINPROGRESS && eno != EAGAIN) {
            linfo("fd=%d rv=%d eno=%d err=%s\n", sockfd, rv, eno, strerror(eno));
            return rv;
        }
	return rv;
    }
    assert(1==2); // unreachable
}


// ---------------------------------------------------------------------------
// ------ for dns syscall
int __poll(struct pollfd fds[], nfds_t nfds, int timeout)
{
    if (!poll_f) initHook();
    if (!crn_in_procer()) return poll_f(fds, nfds, timeout);

    // linfo("%d fd0=%d timeo=%d\n", nfds, fds[0].fd, timeout);
    if (timeout == 0) {  // non-block
        int rv = poll_f(fds, nfds, timeout);
        return rv;
    }

    int nevts = 0;
    for (int i = 0; i < nfds; i ++) {
        if (fds[i].events & POLLIN) { nevts += 1; }
        if (fds[i].events & POLLOUT) { nevts += 1; }
        if (fds[i].events & POLLERR) {  }
        if ((POLLIN | POLLOUT) == fds[i].events ||
            POLLIN == fds[i].events || POLLOUT == fds[i].events) {
        }else{
            linfo("not supported poll event set %d %d\n", POLLIN | POLLOUT, fds[i].events);
        }
        if (fd_is_nonblocking(fds[i].fd) == 0) {
            linfo("blocking socket found %d %d\n", i, fds[i].fd);
        }
    }
    int64_t tfds[nevts+1];
    int tytypes[nevts+1];
    for (int i = 0, j = 0; i < nfds; i ++) {
        if (fds[i].events & POLLIN) {
            tfds[j] = fds[i].fd;
            tytypes[j] = YIELD_TYPE_READ;
            j++;
        }
        if (fds[i].events & POLLOUT) {
            tfds[j] = fds[i].fd;
            tytypes[j] = YIELD_TYPE_WRITE;
            j++;
        }
        // linfo("poll fd %d read %d write %d\n", fds[i].fd, fds[i].events & POLLIN, fds[i].events & POLLOUT);
    }
    int ynfds = nevts;
    if (timeout > 0) {
        tfds[ynfds] = timeout;
        tytypes[ynfds] = YIELD_TYPE_MSLEEP;
        ynfds += 1;
        // linfo("timeout set %d nfds=%d nevts=%d ynfds=%d\n", timeout, nfds, nevts, ynfds);
    }
    int overflow = (ynfds > 18);
    struct timespec ovdeadline = {0};
    int ovhasdl = 0;
    if (overflow && timeout > 0) {
        clock_gettime(CLOCK_MONOTONIC, &ovdeadline);
        ovdeadline.tv_sec += timeout / 1000;
        ovdeadline.tv_nsec += (long)(timeout % 1000) * 1000000L;
        if (ovdeadline.tv_nsec >= 1000000000L) {
            ovdeadline.tv_sec += 1;
            ovdeadline.tv_nsec -= 1000000000L;
        }
        ovhasdl = 1;
    }

    for (int i = 0; ; i++) {
        for (int i = 0; i < nfds; i ++) {
            if (fds[i].events&POLLIN) {
                hookcb_setin_poll(fds[i].fd, false, true);
            }
            if (fds[i].events&POLLOUT) {
                hookcb_setin_poll(fds[i].fd, false, false);
            }
        }
        int rv = poll_f(fds, nfds, 0);
        int eno = rv < 0 ? errno : 0;
        int qval = nfds > 0 ? crn_getiocq(fds[0].fd, 0) : 0;
        // linfo("i=%d %d fd0=%d timeo=%d rv=%d qval=%d\n", i, nfds, fds[0].fd, timeout, rv, qval);
        if (rv > 0) {
            // when clear
            for (int i = 0; i < nfds; i ++) {
                if (fds[i].events&POLLIN) {
                    hookcb_setin_poll(fds[i].fd, true, true);
                }
                if (fds[i].events&POLLOUT) {
                    hookcb_setin_poll(fds[i].fd, true, false);
                }
            }
            return rv;
        }
        if (timeout >= 0 && i > 0) {
            if (!overflow) {
                return 0;
            }
            if (ovhasdl) {
                struct timespec nowts = {0};
                clock_gettime(CLOCK_MONOTONIC, &nowts);
                if (nowts.tv_sec > ovdeadline.tv_sec ||
                    (nowts.tv_sec == ovdeadline.tv_sec && nowts.tv_nsec >= ovdeadline.tv_nsec)) {
                    return 0;
                }
            }
        }
        if (rv < 0) {
            if (eno != EINPROGRESS && eno != EAGAIN) {
                linfo("rv=%d eno=%d err=%s\n", rv, eno, strerror(eno));
                return rv;
            }
        }

        // linfo("poll yeild %d timeo %d rv %d\n", i, timeout, rv);
        int fixyn = i == 0 ? ynfds : (ynfds-1);
        if (overflow) {
            crn_procer_yield(1, YIELD_TYPE_MSLEEP);
        } else {
            crn_procer_yield_multi(YIELD_TYPE_UUPOLL, fixyn, tfds, tytypes);
        }
        // 多fd唤醒：本轮其余fd的事件仍挂着。返回后先全部取消再重探，
        // 否则每自旋一轮就叠加一批重复注册，残留最终打在已销毁fiber上
        netpoller_cancelfiber(crn_fiber_getcur());
    }
    assert(1==2);
}
int poll(struct pollfd fds[], nfds_t nfds, int timeout)
{
    if (g_hooked_fncnt < 0) g_hooked_fncnt--;
    return __poll(fds, nfds, timeout);
}

int ppoll_wip(struct pollfd *fds, nfds_t nfds,
          const struct timespec *tmo_p, const sigset_t *sigmask)
{
    linfo("%d fd0=%d timeo=%d\n", nfds, fds[0].fd, tmo_p);
    assert(1==2);
    if (!crn_in_procer()) return ppoll_f(fds, nfds, tmo_p, sigmask);
    if (!ppoll_f) initHook();
    linfo("%d fd0=%d timeo=%d\n", nfds, fds[0].fd, tmo_p);
    assert(1==2);
}

#ifndef NETDB_INTERNAL
#define NETDB_INTERNAL (-1)
#endif
#if defined(LIBGO_SYS_Linux)
struct hostent* gethostbyname(const char* name)
{
    if (!gethostbyname_r_f) initHook();
    // linfo("%s\n", name);
    if (!crn_in_procer()) {
        static __thread struct hostent host_ = {0};
        static __thread char buf[4096] = {0};
        struct hostent* host = &host_;
        struct hostent* result = 0;
        int herrno = 0;
        int rv = gethostbyname_r(name, host, buf, sizeof(buf), &result, &herrno);
        if (rv == 0 && result == host) {
            return host;
        }
        return 0;
    }

    // below should be fiber vars, not thread vars
    static __thread int bufkey;
    static __thread int reskey;
    struct hostent* result = nilptr;
    struct hostent *host;
    char *buf;
    int herrno = 0;

    buf = crn_fiber_getspec(&bufkey);
    if (buf == nilptr) {
        buf = crn_gc_malloc(5096);
        crn_fiber_setspec(&bufkey, buf);
    }
    host = crn_fiber_getspec(&reskey);
    if (host == nilptr) {
        host = crn_gc_malloc(sizeof(struct hostent));
        crn_fiber_setspec(&reskey, host);
    }
    assert(buf != nilptr); assert(host != nilptr);

    int rv = -1;
    // buf is 5096 bytes (line 789) but only 4096 is declared here; the
    // extra 1000 bytes are headroom. note ERANGE path below asserts.
    rv = gethostbyname_r(name, host, &buf[0], 4096, &result, &herrno);
    int eno = rv;
    if (rv == 0 && host == result) {
        return host;
    }
    if (rv == ERANGE && herrno == NETDB_INTERNAL) {
        linfo("bufsz too small %s\n", name);
        assert(1==2);
    }
    // linfo("host=%p, result=%p\n", host, result);
    if (eno != EINPROGRESS && eno != EAGAIN) {
        linfo("rv=%d eno=%d err=%s\n", rv, eno, strerror(eno));
    }

    // linfo("rv=%d eno=%d err=%s\n", rv, herrno, strerror(herrno));
    // linfo("rv=%d eno=%d err=%s\n", rv, errno, strerror(errno));
    return 0;
}
int gethostbyname_r(const char *__restrict name,
			    struct hostent *__restrict __result_buf,
			    char *__restrict __buf, size_t __buflen,
			    struct hostent **__restrict __result,
			    int *__restrict __h_errnop)
{
    if (!gethostbyname_r_f) initHook();
    // linfo("%ld\n", __buflen);

    int rv = gethostbyname_r_f(name, __result_buf, __buf, __buflen, __result, __h_errnop);
    int eno = rv == 0 ? 0 : errno;
    // linfo("%s rv=%d eno=%d, err=%d\n", name, rv, eno, strerror(eno));
    // linfo("%s rv=%d eno=%d, err=%d\n", name, rv, *__h_errnop, strerror(*__h_errnop));
    return rv;
}

struct hostent* gethostbyname2(const char* name, int af)
{
    linfo("%d\n", af);
    assert(1==2);
    return NULL;
}
// why this call cannot hooked?
int gethostbyname2_r(const char *name, int af,
        struct hostent *ret, char *buf, size_t buflen,
        struct hostent **result, int *h_errnop)
{
    if (!gethostbyname2_r_f) initHook();
    linfo("%s %d\n", name, af);
    assert(1==2);
}

struct hostent *gethostbyaddr(const void *addr, socklen_t len, int type)
{
    linfo("%d\n", type);
    assert(1==2);
    return NULL;

}
int gethostbyaddr_r(const void *addr, socklen_t len, int type,
        struct hostent *ret, char *buf, size_t buflen,
        struct hostent **result, int *h_errnop)
{
    if (!gethostbyaddr_r_f) initHook();
    linfo("%d\n", type);
    assert(1==2);
}
#endif

// ---------------------------------------------------------------------------

int select(int nfds, fd_set *readfds, fd_set *writefds,
           fd_set *exceptfds, struct timeval *timeout)
{
    if (!select_f) initHook();
    if (!crn_in_procer()) return select_f(nfds, readfds, writefds, exceptfds, timeout);
    linfo("%d %p %d.%d\n", nfds, timeout, timeout? timeout->tv_sec : -1, timeout? timeout->tv_usec : -1);

    if (timeout != 0) {
        struct timespec ts = {0};
        ts.tv_sec = timeout->tv_sec;
        ts.tv_nsec = timeout->tv_usec * 1000;

        return pselect(nfds, readfds, writefds, exceptfds, &ts, 0);
    } else {
        return pselect(nfds, readfds, writefds, exceptfds, 0, 0);
    }
}

int pselect(int nfds, fd_set *readfds, fd_set *writefds,
           fd_set *exceptfds, const struct timespec *timeout, const sigset_t *sigmask)
{
    if (!pselect_f) initHook();
    if (!crn_in_procer()) return pselect_f(nfds, readfds, writefds, exceptfds, timeout, sigmask);
    linfo("%d %p %d.%d\n", nfds, timeout, timeout? timeout->tv_sec : -1, timeout? timeout->tv_nsec : -1);

    // not blocking
    if (timeout != 0 && timeout->tv_sec==0 && timeout->tv_nsec == 0) {
        return pselect_f(nfds, readfds, writefds, exceptfds, timeout, sigmask);
    }

    long nsu = 1000*1000*1000;
    struct timespec bts = {0};
    clock_gettime(CLOCK_REALTIME, &bts);
    long  tons = bts.tv_nsec + ((long)bts.tv_sec)*nsu;
    if (timeout != 0) {
        // was bts.tv_sec here: added the current time twice instead of the timeout
        tons += timeout->tv_nsec + ((long)timeout->tv_sec)*nsu;
    }

    while (1) {
        int rdcnt = 0; int wrcnt = 0; int etcnt = 0;
        int n = 0; int64_t fds[nfds*2+1]; int ytypes[nfds*2+1];

        for (int i = 0; i < nfds; i++) {
            if (readfds != 0 && FD_ISSET(i, readfds)) {
		fds[n] = i;
		ytypes[n] = YIELD_TYPE_READ;
		n ++; rdcnt ++;
            }
            if (writefds != 0 && FD_ISSET(i, writefds)) {
		fds[n] = i;
		ytypes[n] = YIELD_TYPE_WRITE;
		n ++; wrcnt ++;
            }
            if (exceptfds != 0 && FD_ISSET(i, exceptfds)) {
                etcnt ++;
                assert(0); // not impl
            }
        }
	if (timeout != 0) {
	    struct timespec ts = {0};
	    clock_gettime(CLOCK_REALTIME, &ts);
	    long nowns = ts.tv_nsec + ((long)ts.tv_sec)*nsu;
	    if (nowns >= tons) {
		return 0;
	    }

	    fds[n] = tons - nowns;
	    ytypes[n] = YIELD_TYPE_NANOSLEEP;
	    n++;
	}
        int overflow = (n > 18);
        if (overflow) {
            fds[0] = 1;
            ytypes[0] = YIELD_TYPE_MSLEEP;
            n = 1;
        }
        linfo("rdcnt/wrcnt/etcnt %d/%d/%d n %d\n", rdcnt, wrcnt, etcnt, n);
	// n == 0, no timeout set, some fd(s) nonblocing
        if (n > 0) {
            crn_procer_yield_multi(YIELD_TYPE_PSELECT, n, fds, ytypes);
            // 同 __poll：唤醒后取消本轮其余fd的残留注册
            netpoller_cancelfiber(crn_fiber_getcur());
        }

        struct timespec ztv = {0};
        int rc = pselect_f(nfds, readfds, writefds, exceptfds, &ztv, sigmask);
	linfo("wtrc %d %d %s\n", rc, errno, strerror(errno));
        if (rc == 0 && overflow) {
            continue;
        }
        return rc;
    }

    assert(0);
}

#if defined(LIBGO_SYS_Macos)
int kqueue(void)
{
    if (!kqueue_f) initHook();
    return kqueue_f();
}

int kevent(int kq, const struct kevent *changelist, int nchanges,
           struct kevent *eventlist, int nevents,
           const struct timespec *timeout)
{
    if (!kevent_f) initHook();
    if (!crn_in_procer()) {
        return kevent_f(kq, changelist, nchanges, eventlist, nevents, timeout);
    }

    struct timespec ztv = {0, 0};
    int rv = kevent_f(kq, changelist, nchanges, eventlist, nevents, &ztv);
    if (rv != 0) { return rv; }

    long nsu = 1000*1000*1000;
    struct timespec bts = {0};
    clock_gettime(CLOCK_MONOTONIC, &bts);
    long tons = bts.tv_nsec + ((long)bts.tv_sec)*nsu;
    if (timeout != 0) {
        tons += timeout->tv_nsec + ((long)timeout->tv_sec)*nsu;
    }

    while (1) {
        int64_t fds[2];
        int ytypes[2];
        int n = 0;
        fds[n] = kq;
        ytypes[n] = YIELD_TYPE_READ;
        n++;
        if (timeout != 0) {
            struct timespec nowts = {0};
            clock_gettime(CLOCK_MONOTONIC, &nowts);
            long nowns = nowts.tv_nsec + ((long)nowts.tv_sec)*nsu;
            if (nowns >= tons) { return 0; }
            fds[n] = tons - nowns;
            ytypes[n] = YIELD_TYPE_NANOSLEEP;
            n++;
        }
        crn_procer_yield_multi(YIELD_TYPE_PSELECT, n, fds, ytypes);
        netpoller_cancelfiber(crn_fiber_getcur());

        rv = kevent_f(kq, NULL, 0, eventlist, nevents, &ztv);
        if (rv != 0) { return rv; }
        if (timeout == 0) { continue; }
    }
    assert(1==2);
}
#endif

#if defined(LIBGO_SYS_Macos)
int kevent64(int kq, const struct kevent64_s *changelist, int nchanges,
             struct kevent64_s *eventlist, int nevents,
             unsigned int flags, const struct timespec *timeout)
{
    if (!kevent64_f) initHook();
    if (!crn_in_procer()) {
        return kevent64_f(kq, changelist, nchanges, eventlist, nevents, flags, timeout);
    }

    struct timespec ztv = {0, 0};
    int rv = kevent64_f(kq, changelist, nchanges, eventlist, nevents, flags, &ztv);
    if (rv != 0) { return rv; }

    long nsu = 1000*1000*1000;
    struct timespec bts = {0};
    clock_gettime(CLOCK_MONOTONIC, &bts);
    long tons = bts.tv_nsec + ((long)bts.tv_sec)*nsu;
    if (timeout != 0) {
        tons += timeout->tv_nsec + ((long)timeout->tv_sec)*nsu;
    }

    while (1) {
        int64_t fds[2];
        int ytypes[2];
        int n = 0;
        fds[n] = kq;
        ytypes[n] = YIELD_TYPE_READ;
        n++;
        if (timeout != 0) {
            struct timespec nowts = {0};
            clock_gettime(CLOCK_MONOTONIC, &nowts);
            long nowns = nowts.tv_nsec + ((long)nowts.tv_sec)*nsu;
            if (nowns >= tons) { return 0; }
            fds[n] = tons - nowns;
            ytypes[n] = YIELD_TYPE_NANOSLEEP;
            n++;
        }
        crn_procer_yield_multi(YIELD_TYPE_PSELECT, n, fds, ytypes);
        netpoller_cancelfiber(crn_fiber_getcur());

        rv = kevent64_f(kq, NULL, 0, eventlist, nevents, flags, &ztv);
        if (rv != 0) { return rv; }
        if (timeout == 0) { continue; }
    }
}

ssize_t pread(int fd, void *buf, size_t count, off_t offset)
{
    if (!pread_f) initHook();
    if (!pread_f) { errno = ENOSYS; return -1; }
    if (!crn_in_procer()) return pread_f(fd, buf, count, offset);

    while (1) {
        int beblk = crn_fd_would_blocking(fd, 0);
        if (beblk < 0) { return beblk; }
        if (beblk) {
            crn_procer_yield(fd, YIELD_TYPE_READ);
            continue;
        }
        ssize_t rv = pread_f(fd, buf, count, offset);
        if (rv >= 0) { return rv; }
        int eno = errno;
        if (eno != EINPROGRESS && eno != EAGAIN && eno != EWOULDBLOCK) {
            return rv;
        }
        crn_procer_yield(fd, YIELD_TYPE_READ);
    }
}

ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset)
{
    if (!pwrite_f) initHook();
    if (!pwrite_f) { errno = ENOSYS; return -1; }
    if (!crn_in_procer()) return pwrite_f(fd, buf, count, offset);

    while (1) {
        int beblk = crn_fd_would_blocking(fd, 1);
        if (beblk < 0) { return beblk; }
        if (beblk) {
            crn_procer_yield(fd, YIELD_TYPE_WRITE);
            continue;
        }
        ssize_t rv = pwrite_f(fd, buf, count, offset);
        if (rv >= 0) { return rv; }
        int eno = errno;
        if (eno != EINPROGRESS && eno != EAGAIN && eno != EWOULDBLOCK) {
            return rv;
        }
        crn_procer_yield(fd, YIELD_TYPE_WRITE);
    }
}

ssize_t preadv(int fd, const struct iovec *iov, int iovcnt, off_t offset)
{
    if (!preadv_f) initHook();
    if (!preadv_f) { errno = ENOSYS; return -1; }
    if (!crn_in_procer()) return preadv_f(fd, iov, iovcnt, offset);

    while (1) {
        int beblk = crn_fd_would_blocking(fd, 0);
        if (beblk < 0) { return beblk; }
        if (beblk) {
            crn_procer_yield(fd, YIELD_TYPE_READ);
            continue;
        }
        ssize_t rv = preadv_f(fd, iov, iovcnt, offset);
        if (rv >= 0) { return rv; }
        int eno = errno;
        if (eno != EINPROGRESS && eno != EAGAIN && eno != EWOULDBLOCK) {
            return rv;
        }
        crn_procer_yield(fd, YIELD_TYPE_READ);
    }
}

ssize_t pwritev(int fd, const struct iovec *iov, int iovcnt, off_t offset)
{
    if (!pwritev_f) initHook();
    if (!pwritev_f) { errno = ENOSYS; return -1; }
    if (!crn_in_procer()) return pwritev_f(fd, iov, iovcnt, offset);

    while (1) {
        int beblk = crn_fd_would_blocking(fd, 1);
        if (beblk < 0) { return beblk; }
        if (beblk) {
            crn_procer_yield(fd, YIELD_TYPE_WRITE);
            continue;
        }
        ssize_t rv = pwritev_f(fd, iov, iovcnt, offset);
        if (rv >= 0) { return rv; }
        int eno = errno;
        if (eno != EINPROGRESS && eno != EAGAIN && eno != EWOULDBLOCK) {
            return rv;
        }
        crn_procer_yield(fd, YIELD_TYPE_WRITE);
    }
}

ssize_t read$NOCANCEL(int fd, void *buf, size_t count)
{
    return read(fd, buf, count);
}
ssize_t write$NOCANCEL(int fd, const void *buf, size_t count)
{
    return write(fd, buf, count);
}
ssize_t recv$NOCANCEL(int sockfd, void *buf, size_t len, int flags)
{
    return recv(sockfd, buf, len, flags);
}
ssize_t send$NOCANCEL(int sockfd, const void *buf, size_t len, int flags)
{
    return send(sockfd, buf, len, flags);
}
int accept$NOCANCEL(int sockfd, struct sockaddr *addr, socklen_t *addrlen)
{
    return accept(sockfd, addr, addrlen);
}
int connect$NOCANCEL(int fd, const struct sockaddr *addr, socklen_t addrlen)
{
    return connect(fd, addr, addrlen);
}
int poll$NOCANCEL(struct pollfd fds[], nfds_t nfds, int timeout)
{
    return poll(fds, nfds, timeout);
}
int select$NOCANCEL(int nfds, fd_set *readfds, fd_set *writefds,
                    fd_set *exceptfds, struct timeval *timeout)
{
    return select(nfds, readfds, writefds, exceptfds, timeout);
}
int pselect$NOCANCEL(int nfds, fd_set *readfds, fd_set *writefds,
                     fd_set *exceptfds, const struct timespec *timeout,
                     const sigset_t *sigmask)
{
    return pselect(nfds, readfds, writefds, exceptfds, timeout, sigmask);
}
int kqueue$NOCANCEL(void)
{
    return kqueue();
}
int kevent$NOCANCEL(int kq, const struct kevent *changelist, int nchanges,
                    struct kevent *eventlist, int nevents,
                    const struct timespec *timeout)
{
    return kevent(kq, changelist, nchanges, eventlist, nevents, timeout);
}
#endif

#if defined(LIBGO_SYS_Macos)
#define CRN_KEVENT_FLAG_IMMEDIATE    0x000001u
#define CRN_KEVENT_FLAG_ERROR_EVENTS 0x000002u

/* kevent_qos/kevent_id 仅在内核私有头 <sys/event_private.h> 中声明，
 * 这里用自定 ABI 等价结构体 + dlsym，不依赖 SDK 版本；运行期无符号返回 ENOSYS。 */
int kevent_qos(int kq, const struct crn_kevent_qos_s *changelist, int nchanges,
               struct crn_kevent_qos_s *eventlist, int nevents,
               void *data_out, size_t *data_available, unsigned int flags)
{
    if (!kevent_qos_f) initHook();
    if (!kevent_qos_f) { errno = ENOSYS; return -1; }
    if (!crn_in_procer()) {
        return kevent_qos_f(kq, changelist, nchanges, eventlist, nevents,
                            data_out, data_available, flags);
    }
    /* WORKQ/WORKLOOP/STACK_DATA 等扩展 flags 或 machport 接收缓冲不做协程改写 */
    if ((flags & ~CRN_KEVENT_FLAG_ERROR_EVENTS) != 0 ||
        data_out != NULL || data_available != NULL) {
        return kevent_qos_f(kq, changelist, nchanges, eventlist, nevents,
                            data_out, data_available, flags);
    }

    int rv = kevent_qos_f(kq, changelist, nchanges, eventlist, nevents,
                          data_out, data_available,
                          flags | CRN_KEVENT_FLAG_IMMEDIATE);
    if (rv != 0) { return rv; }

    while (1) {
        int64_t fds[1] = { kq };
        int ytypes[1] = { YIELD_TYPE_READ };
        crn_procer_yield_multi(YIELD_TYPE_PSELECT, 1, fds, ytypes);
        netpoller_cancelfiber(crn_fiber_getcur());

        rv = kevent_qos_f(kq, NULL, 0, eventlist, nevents,
                          data_out, data_available,
                          flags | CRN_KEVENT_FLAG_IMMEDIATE);
        if (rv != 0) { return rv; }
    }
}

int kevent_id(uint64_t id, const struct crn_kevent_qos_s *changelist, int nchanges,
              struct crn_kevent_qos_s *eventlist, int nevents,
              void *data_out, size_t *data_available, unsigned int flags)
{
    if (!kevent_id_f) initHook();
    if (!kevent_id_f) { errno = ENOSYS; return -1; }
    return kevent_id_f(id, changelist, nchanges, eventlist, nevents,
                       data_out, data_available, flags);
}

int connectx(int fd, const sa_endpoints_t *endpoints, sae_associd_t associd,
             unsigned int flags, const struct iovec *iov, unsigned int iovcnt,
             size_t *len, sae_connid_t *connid)
{
    if (!connectx_f) initHook();
    if (!connectx_f) { errno = ENOSYS; return -1; }
    if (!crn_in_procer()) {
        return connectx_f(fd, endpoints, associd, flags, iov, iovcnt, len, connid);
    }
    /* 仅改写纯 connect 语义；带 TFO/flags/发送数据或非阻塞 fd 一律透传 */
    if (flags != 0 || iov != NULL || iovcnt != 0 || fd_is_nonblocking(fd)) {
        return connectx_f(fd, endpoints, associd, flags, iov, iovcnt, len, connid);
    }

    fd_set_nonblocking(fd, true);
    for (int i = 0;; i++) {
        int rv = connectx_f(fd, endpoints, associd, flags, iov, iovcnt, len, connid);
        int eno = rv < 0 ? errno : 0;
        if (rv >= 0) {
            fd_set_nonblocking(fd, false);
            return rv;
        }
        if (eno != EINPROGRESS && eno != EALREADY && eno != EWOULDBLOCK) {
            fd_set_nonblocking(fd, false);
            return rv;
        }
        int soerr = crn_socket_geterr(fd);
        if (soerr != 0) {
            fd_set_nonblocking(fd, false);
            errno = soerr;
            return -1;
        }
        crn_procer_yield(fd, YIELD_TYPE_CONNECT);
    }
}
#endif

#if defined(LIBGO_SYS_Macos)
int sendfile(int fd, int s, off_t offset, off_t *len,
             struct sf_hdtr *hdtr, int flags)
{
    if (!sendfile_f) initHook();
    if (!sendfile_f) { errno = ENOSYS; return -1; }
    /* 带 headers/trailers 时重试会重复发送，透传；len==NULL 非法也透传 */
    if (!crn_in_procer() || hdtr != NULL || len == NULL ||
        fd_is_nonblocking(s)) {
        return sendfile_f(fd, s, offset, len, hdtr, flags);
    }

    off_t total = *len;
    off_t sent = 0;
    fd_set_nonblocking(s, true);
    while (sent < total) {
        off_t len2 = total - sent;
        int rv = sendfile_f(fd, s, offset + sent, &len2, hdtr, flags);
        int eno = rv < 0 ? errno : 0;
        sent += len2;
        if (rv == 0) {
            *len = sent;
            fd_set_nonblocking(s, false);
            return 0;
        }
        if (eno == EINTR) {
            continue;
        }
        if (eno != EAGAIN && eno != EWOULDBLOCK) {
            *len = sent;
            fd_set_nonblocking(s, false);
            errno = eno;
            return -1;
        }
        *len = sent;
        crn_procer_yield(s, YIELD_TYPE_WRITE);
    }
    *len = sent;
    fd_set_nonblocking(s, false);
    return 0;
}

int bind(int fd, const struct sockaddr *addr, socklen_t addrlen)
{
    if (!bind_f) initHook();
    if (!bind_f) { errno = ENOSYS; return -1; }
    return bind_f(fd, addr, addrlen);
}

int listen(int fd, int backlog)
{
    if (!listen_f) initHook();
    if (!listen_f) { errno = ENOSYS; return -1; }
    return listen_f(fd, backlog);
}

int shutdown(int fd, int how)
{
    if (!shutdown_f) initHook();
    if (!shutdown_f) { errno = ENOSYS; return -1; }
    return shutdown_f(fd, how);
}

int getsockname(int fd, struct sockaddr *addr, socklen_t *len)
{
    if (!getsockname_f) initHook();
    if (!getsockname_f) { errno = ENOSYS; return -1; }
    return getsockname_f(fd, addr, len);
}

int getpeername(int fd, struct sockaddr *addr, socklen_t *len)
{
    if (!getpeername_f) initHook();
    if (!getpeername_f) { errno = ENOSYS; return -1; }
    return getpeername_f(fd, addr, len);
}

int getifaddrs(struct ifaddrs **ifap)
{
    if (!getifaddrs_f) initHook();
    if (!getifaddrs_f) { errno = ENOSYS; return -1; }
    return getifaddrs_f(ifap);
}

ssize_t readv$NOCANCEL(int fd, const struct iovec *iov, int iovcnt)
{
    return readv(fd, iov, iovcnt);
}
ssize_t writev$NOCANCEL(int fd, const struct iovec *iov, int iovcnt)
{
    return writev(fd, iov, iovcnt);
}
ssize_t recvfrom$NOCANCEL(int sockfd, void *buf, size_t len, int flags,
                          struct sockaddr *src_addr, socklen_t *addrlen)
{
    return recvfrom(sockfd, buf, len, flags, src_addr, addrlen);
}
ssize_t recvmsg$NOCANCEL(int sockfd, struct msghdr *msg, int flags)
{
    return recvmsg(sockfd, msg, flags);
}
ssize_t sendto$NOCANCEL(int sockfd, const void *buf, size_t len, int flags,
                        const struct sockaddr *dest_addr, socklen_t addrlen)
{
    return sendto(sockfd, buf, len, flags, dest_addr, addrlen);
}
ssize_t sendmsg$NOCANCEL(int sockfd, const struct msghdr *msg, int flags)
{
    return sendmsg(sockfd, msg, flags);
}
int socket$NOCANCEL(int domain, int type, int protocol)
{
    return socket(domain, type, protocol);
}
int socketpair$NOCANCEL(int domain, int type, int protocol, int sv[2])
{
    return socketpair(domain, type, protocol, sv);
}
int open$NOCANCEL(const char *pathname, int flags, ...)
{
    va_list ap;
    mode_t mode;
    va_start(ap, flags);
    mode = va_arg(ap, int);
    va_end(ap);
    return open(pathname, flags, mode);
}
int openat$NOCANCEL(int dirfd, const char *pathname, int flags, ...)
{
    va_list ap;
    mode_t mode;
    va_start(ap, flags);
    mode = va_arg(ap, int);
    va_end(ap);
    return openat(dirfd, pathname, flags, mode);
}
int close$NOCANCEL(int fd)
{
    return close(fd);
}
int dup$NOCANCEL(int oldfd)
{
    return dup(oldfd);
}
int dup2$NOCANCEL(int oldfd, int newfd)
{
    return dup2(oldfd, newfd);
}
int kevent64$NOCANCEL(int kq, const struct kevent64_s *changelist, int nchanges,
                      struct kevent64_s *eventlist, int nevents,
                      unsigned int flags, const struct timespec *timeout)
{
    return kevent64(kq, changelist, nchanges, eventlist, nevents, flags, timeout);
}
ssize_t pread$NOCANCEL(int fd, void *buf, size_t count, off_t offset)
{
    return pread(fd, buf, count, offset);
}
ssize_t pwrite$NOCANCEL(int fd, const void *buf, size_t count, off_t offset)
{
    return pwrite(fd, buf, count, offset);
}
int nanosleep$NOCANCEL(const struct timespec *req, struct timespec *rem)
{
    return nanosleep(req, rem);
}
int fcntl$NOCANCEL(int fd, int cmd, ...)
{
    va_list va;
    va_start(va, cmd);
    switch (cmd) {
        case F_DUPFD:
        case F_DUPFD_CLOEXEC:
        case F_SETFD:
        case F_SETOWN:
        case F_SETFL:
            {
                int arg = va_arg(va, int);
                va_end(va);
                return fcntl(fd, cmd, arg);
            }
        case F_GETLK:
        case F_SETLK:
        case F_SETLKW:
            {
                struct flock* arg = va_arg(va, struct flock*);
                va_end(va);
                return fcntl(fd, cmd, arg);
            }
        default:
            {
                va_end(va);
                return fcntl(fd, cmd);
            }
    }
}
int ioctl$NOCANCEL(int fd, unsigned long int request, ...)
{
    va_list va;
    va_start(va, request);
    void* arg = va_arg(va, void*);
    va_end(va);
    return ioctl(fd, request, arg);
}
int pselect$DARWIN_EXTSN$NOCANCEL(int nfds, fd_set *readfds, fd_set *writefds,
                                  fd_set *exceptfds,
                                  const struct timespec *timeout,
                                  const sigset_t *sigmask)
{
    return pselect(nfds, readfds, writefds, exceptfds, timeout, sigmask);
}
int select$DARWIN_EXTSN$NOCANCEL(int nfds, fd_set *readfds, fd_set *writefds,
                                 fd_set *exceptfds, struct timeval *timeout)
{
    return select(nfds, readfds, writefds, exceptfds, timeout);
}
int sigsuspend$NOCANCEL(const sigset_t *sigmask)
{
    return sigsuspend(sigmask);
}
#endif

#if defined(LIBGO_SYS_Macos)
typedef struct crn_hentbox {
    struct hostent he;
    char *aliases[1];
    char *addr_list[9];
    unsigned char addrs[8][16];
    char name[256];
} crn_hentbox;

static __thread int g_dns_key;

static void crn_set_herrno_from_gai(int rv)
{
    switch (rv) {
        case EAI_AGAIN:
            h_errno = TRY_AGAIN;
            break;
        case EAI_FAIL:
        case EAI_SYSTEM:
            h_errno = NO_RECOVERY;
            break;
        default:
            h_errno = HOST_NOT_FOUND;
            break;
    }
}

static struct hostent* crn_hostent_from_addrinfo(const char *name, int af,
                                                 struct addrinfo *res)
{
    crn_hentbox *box = crn_fiber_getspec(&g_dns_key);
    if (box == NULL) {
        box = crn_gc_malloc(sizeof(*box));
        if (box == NULL) { return NULL; }
        crn_fiber_setspec(&g_dns_key, box);
    }
    memset(box, 0, sizeof(*box));

    const char *canon = name;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        if (ai->ai_family == af && ai->ai_canonname != NULL &&
            ai->ai_canonname[0] != '\0') {
            canon = ai->ai_canonname;
            break;
        }
    }
    if (canon == NULL) { canon = ""; }
    strncpy(box->name, canon, sizeof(box->name) - 1);
    box->he.h_name = box->name;
    box->he.h_aliases = box->aliases;
    box->he.h_addrtype = af;
    box->he.h_length = (af == AF_INET6) ? 16 : 4;

    int n = 0;
    for (struct addrinfo *ai = res; ai != NULL && n < 8; ai = ai->ai_next) {
        if (ai->ai_family != af || ai->ai_addr == NULL) { continue; }
        if (af == AF_INET) {
            if (ai->ai_addrlen < sizeof(struct sockaddr_in)) { continue; }
            memcpy(box->addrs[n], &((struct sockaddr_in *)ai->ai_addr)->sin_addr, 4);
        } else {
            if (ai->ai_addrlen < sizeof(struct sockaddr_in6)) { continue; }
            memcpy(box->addrs[n], &((struct sockaddr_in6 *)ai->ai_addr)->sin6_addr, 16);
        }
        box->addr_list[n] = (char *)box->addrs[n];
        n++;
    }
    box->addr_list[n] = NULL;
    if (n == 0) { return NULL; }
    box->he.h_addr_list = box->addr_list;
    return &box->he;
}

struct hostent* gethostbyname(const char* name)
{
    if (!gethostbyname_f) initHook();
    if (!gethostbyname_f) { h_errno = NO_RECOVERY; return NULL; }
    if (!crn_in_procer() || name == NULL || name[0] == '\0') {
        return gethostbyname_f(name);
    }

    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_CANONNAME;
    int rv = getaddrinfo(name, NULL, &hints, &res);
    if (rv != 0 || res == NULL) {
        if (res != NULL) { freeaddrinfo(res); }
        crn_set_herrno_from_gai(rv);
        return NULL;
    }
    struct hostent *he = crn_hostent_from_addrinfo(name, AF_INET, res);
    freeaddrinfo(res);
    if (he == NULL) { h_errno = NO_DATA; }
    return he;
}

struct hostent* gethostbyname2(const char* name, int af)
{
    if (!gethostbyname2_f) initHook();
    if (!gethostbyname2_f) { h_errno = NO_RECOVERY; return NULL; }
    if (!crn_in_procer() || name == NULL || name[0] == '\0' ||
        (af != AF_INET && af != AF_INET6)) {
        return gethostbyname2_f(name, af);
    }

    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = af;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_CANONNAME;
    int rv = getaddrinfo(name, NULL, &hints, &res);
    if (rv != 0 || res == NULL) {
        if (res != NULL) { freeaddrinfo(res); }
        crn_set_herrno_from_gai(rv);
        return NULL;
    }
    struct hostent *he = crn_hostent_from_addrinfo(name, af, res);
    freeaddrinfo(res);
    if (he == NULL) { h_errno = NO_DATA; }
    return he;
}

typedef struct crn_haddrbox {
    struct hostent he;
    char *aliases[9];
    char *addr_list[9];
    unsigned char addrs[8][16];
    char name[256];
    char aliasbuf[1024];
} crn_haddrbox;

static __thread int g_haddr_key;

struct hostent *gethostbyaddr(const void *addr, socklen_t len, int type)
{
    if (!gethostbyaddr_f) initHook();
    if (!gethostbyaddr_f) { h_errno = NO_RECOVERY; return NULL; }
    struct hostent *h = gethostbyaddr_f(addr, len, type);
    if (!crn_in_procer() || h == NULL) { return h; }

    crn_haddrbox *box = crn_fiber_getspec(&g_haddr_key);
    if (box == NULL) {
        box = crn_gc_malloc(sizeof(*box));
        if (box == NULL) { return h; }
        crn_fiber_setspec(&g_haddr_key, box);
    }
    memset(box, 0, sizeof(*box));

    const char *nm = (h->h_name != NULL) ? h->h_name : "";
    strncpy(box->name, nm, sizeof(box->name) - 1);

    size_t off = 0;
    int na = 0;
    if (h->h_aliases != NULL) {
        for (char **pa = h->h_aliases; *pa != NULL && na < 8; pa++) {
            size_t alen = strlen(*pa) + 1;
            if (off + alen > sizeof(box->aliasbuf)) { break; }
            memcpy(box->aliasbuf + off, *pa, alen);
            box->aliases[na++] = box->aliasbuf + off;
            off += alen;
        }
    }
    box->aliases[na] = NULL;

    int n = 0;
    if (h->h_addr_list != NULL && h->h_length > 0) {
        size_t alen = (size_t)h->h_length;
        if (alen > sizeof(box->addrs[0])) { alen = sizeof(box->addrs[0]); }
        for (char **pa = h->h_addr_list; *pa != NULL && n < 8; pa++) {
            memcpy(box->addrs[n], *pa, alen);
            box->addr_list[n] = (char *)box->addrs[n];
            n++;
        }
    }
    box->addr_list[n] = NULL;

    box->he.h_name = box->name;
    box->he.h_aliases = box->aliases;
    box->he.h_addrtype = h->h_addrtype;
    box->he.h_length = h->h_length;
    box->he.h_addr_list = box->addr_list;
    return &box->he;
}

int getnameinfo(const struct sockaddr *sa, socklen_t salen,
                char *host, socklen_t hostlen,
                char *serv, socklen_t servlen, int flags)
{
    if (!getnameinfo_f) initHook();
    if (!getnameinfo_f) { errno = ENOSYS; return EAI_SYSTEM; }
    return getnameinfo_f(sa, salen, host, hostlen, serv, servlen, flags);
}
#endif

unsigned int sleep(unsigned int seconds)
{
    if (g_hooked_fncnt < 0) g_hooked_fncnt--;
    if (!sleep_f) initHook();
    if (!crn_in_procer()) return sleep_f(seconds);
    // linfo("%d\n", seconds);

    unsigned int leftsec = seconds;
    time_t btime = time(0);
    while(1){ // maybe resume by some previours timer???
        int rv = crn_procer_yield(leftsec, YIELD_TYPE_SLEEP);
        time_t etime = time(0);
        int dtime = etime-btime;
        if (dtime >= seconds) { return 0; }
        leftsec = seconds - dtime;
        // linfo("leftsec=%d dtime=%d etime=%d btime=%d\n", leftsec, etime-btime, etime, btime);
    }
}

int usleep(useconds_t usec)
{
    if (g_hooked_fncnt < 0) g_hooked_fncnt--;
    if (!usleep_f) initHook();
    if (!crn_in_procer()) return usleep_f(usec);

    // linfo("%d\n", usec);
    long long total = (long long)usec * 1000LL;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);

    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        long long elapsed = (long long)(now.tv_sec - start.tv_sec) * 1000000000LL
                          + (now.tv_nsec - start.tv_nsec);
        long long left = total - elapsed;
        if (left < 0) left = 0;

        if (crn_signal_interrupt_flag) {
            errno = EINTR;
            return -1;
        }

       if (left <= 50000LL) {          /* ≤50µs 自旋 */
            do {
                clock_gettime(CLOCK_MONOTONIC, &now);
                /* 重新算 elapsed/left，或直接和 total 比较 */
            } while ((long long)(now.tv_sec - start.tv_sec) * 1000000000LL
                     + (now.tv_nsec - start.tv_nsec) < total);
            return 0;
        }
        
        long long slice_us = left / 1000LL;
        if (slice_us > 100000LL) slice_us = 100000LL; /* max 100ms */
        errno = 0;
        int rv = crn_procer_yield((int64_t)slice_us, YIELD_TYPE_USLEEP);
        if (rv != 0) {
            errno = EINTR;
            return -1;
        }
        /* rv == 0: early wakeup (stale timer/tick/GC) -> retry */
    }
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
    if (g_hooked_fncnt < 0) g_hooked_fncnt--;
    if (!nanosleep_f) initHook();
    if (!crn_in_procer()) return nanosleep_f(req, rem);

    // linfo("%d, %d\n", req->tv_sec, req->tv_nsec);
    long long total = (long long)req->tv_sec * 1000000000LL + req->tv_nsec;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);

    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        long long elapsed = (long long)(now.tv_sec - start.tv_sec) * 1000000000LL
                          + (now.tv_nsec - start.tv_nsec);
        long long left = total - elapsed;
        if (left < 0) left = 0;

        if (crn_signal_interrupt_flag) {
            if (rem) {
                rem->tv_sec  = (time_t)(left / 1000000000LL);
                rem->tv_nsec = (long)(left % 1000000000LL);
            }
            errno = EINTR;
            return -1;
        }

        if (left <= 1000000LL)      /* 1ms tolerance */
            return 0;

        long long slice = left < 100000000LL ? left : 100000000LL; /* max 100ms */
        errno = 0;
        int rv = crn_procer_yield((int64_t)slice, YIELD_TYPE_NANOSLEEP);
        if (rv != 0) {
            /* unexpected scheduler failure: report EINTR + remaining */
            if (rem) {
                rem->tv_sec  = (time_t)(left / 1000000000LL);
                rem->tv_nsec = (long)(left % 1000000000LL);
            }
            errno = EINTR;
            return -1;
        }
        /* rv == 0: early wakeup (stale timer/tick/GC) -> retry */
    }
}

int close(int fd)
{
    if (!close_f) initHook();
    // linfo("%d\n", fd);

    hookcb_onclose(fd);
    {
        return close_f(fd);
    }
    return 0;
}

int __close(int fd)
{
    if (!close_f) initHook();
    linfo("%d\n", fd);

    hookcb_onclose(fd);
    {
        return close_f(fd);
    }
    return 0;
}

int fcntl(int __fd, int __cmd, ...)
{
    if (!fcntl_f) initHook();
    // linfo("%d\n", __fd);

    va_list va;
    va_start(va, __cmd);

    switch (__cmd) {
        // int
        case F_DUPFD:
        case F_DUPFD_CLOEXEC:
            {
                // TODO: support FD_CLOEXEC
                int fd = va_arg(va, int);
                va_end(va);
                int newfd = fcntl_f(__fd, __cmd, fd);
                if (newfd < 0) return newfd;

                hookcb_ondup(__fd, newfd);
                return newfd;
            }

        // int
        case F_SETFD:
        case F_SETOWN:

#if defined(LIBGO_SYS_Linux)
        case F_SETSIG:
        case F_SETLEASE:
        case F_NOTIFY:
#endif

#if defined(F_SETPIPE_SZ)
        case F_SETPIPE_SZ:
#endif
            {
                int arg = va_arg(va, int);
                va_end(va);
                return fcntl_f(__fd, __cmd, arg);
            }

        // int
        case F_SETFL:
            {
                int flags = va_arg(va, int);
                va_end(va);

                bool isNonBlocking = !!(flags & O_NONBLOCK);
                hookcb_fd_set_nonblocking(__fd, isNonBlocking);
                return fcntl_f(__fd, __cmd, flags);
            }

        // struct flock*
        case F_GETLK:
        case F_SETLK:
        case F_SETLKW:
            {
                struct flock* arg = va_arg(va, struct flock*);
                va_end(va);
                return fcntl_f(__fd, __cmd, arg);
            }

        // struct f_owner_ex*
#if defined(LIBGO_SYS_Linux)
        case F_GETOWN_EX:
        case F_SETOWN_EX:
            {
                struct f_owner_exlock* arg = va_arg(va, struct f_owner_exlock*);
                va_end(va);
                return fcntl_f(__fd, __cmd, arg);
            }
#endif

        // void
        case F_GETFL:
            {
                va_end(va);
                return fcntl_f(__fd, __cmd);
            }

        // void
        case F_GETFD:
        case F_GETOWN:

#if defined(LIBGO_SYS_Linux)
        case F_GETSIG:
        case F_GETLEASE:
#endif

#if defined(F_GETPIPE_SZ)
        case F_GETPIPE_SZ:
#endif
        default:
            {
                void* arg = va_arg(va, void*);
                va_end(va);
                return fcntl_f(__fd, __cmd, arg);
            }
    }
    assert(1==2);
}

/*
 * ioctl(2) 的 request 参数类型：
 *   glibc / uClibc / BSD / macOS : int ioctl(int, unsigned long, ...)
 *   musl / bionic                : int ioctl(int, int, ...)
 * musl 不定义 __MUSL__，但它的 <sys/ioctl.h> 会拉入 bits/alltypes.h，
 * 留下 __DEFINED_struct_winsize；glibc/uClibc/macOS/BSD 都不定义它。
 * 按 libc 判（而非 __linux__）可覆盖「musl 跑在非 Linux 内核」，
 * 同时 macOS/BSD 继续走 unsigned long。
 * 末尾 __linux__ 子句只是内部宏将来被改名时的兜底。
 */
#if defined(LIBGO_SYS_Android) || defined(__BIONIC__) \
        || defined(__DEFINED_struct_winsize) \
        || (defined(__linux__) && !defined(__GLIBC__))
int ioctl(int fd, int request, ...)
#else
int ioctl(int fd, unsigned long int request, ...)
#endif
{
    if (!ioctl_f) initHook();
    // linfo("%d\n", fd);

    va_list va;
    va_start(va, request);
#if defined(LIBGO_SYS_Macos)
    void* arg = NULL;
    if (IOCPARM_LEN(request) != 0) {
        arg = va_arg(va, void*);
    }
#else
    void* arg = va_arg(va, void*);
#endif
    va_end(va);

    if (FIONBIO == request) {
        bool isNonBlocking = !!*(int*)arg;
        hookcb_fd_set_nonblocking(fd, isNonBlocking);
    }

    return ioctl_f(fd, request, arg);
}

int getsockopt(int sockfd, int level, int optname, void *optval, socklen_t *optlen)
{
    if (!getsockopt_f) initHook();
    // linfo("%d %d %d\n", sockfd, level, optname);
    {
        int rv = getsockopt_f(sockfd, level, optname, optval, optlen);
        // linfo("%d %d %d ret=%d optlen=%d\n", sockfd, level, optname, rv, *optlen);
        return rv;
    }
}
int setsockopt(int sockfd, int level, int optname, const void *optval, socklen_t optlen)
{
    if (!setsockopt_f) initHook();
    // linfo("%d %d %d\n", sockfd, level, optname);
    {
        int rv = setsockopt_f(sockfd, level, optname, optval, optlen);
        if (rv == 0 && level == SOL_SOCKET) {
            if (optname == SO_RCVTIMEO || optname == SO_SNDTIMEO) {
                linfo("what can i do %d\n", sockfd);
            }
        }
        return rv;
    }
    assert(1==2);
}

int dup(int oldfd)
{
    if (!dup_f) initHook();
    linfo("%d\n", oldfd);
    int rv = dup_f(oldfd);
    return rv;
}
// TODO: support FD_CLOEXEC
int dup2(int oldfd, int newfd)
{
    if (!dup2_f) initHook();
    if (!crn_in_procer()) return dup2_f(oldfd, newfd);

    linfo("%d\n", newfd);
    int rv = dup2_f(oldfd, newfd);
    return rv;
}
// TODO: support FD_CLOEXEC
int dup3(int oldfd, int newfd, int flags)
{
    if (!dup3_f) initHook();
    if (!crn_in_procer()) return dup3_f(oldfd, newfd, flags);

    linfo("%d\n", flags);
    int rv = dup3_f(oldfd, newfd, flags);
    return rv;
}

int fclose(FILE* fp)
{
    if (!fclose_f) initHook();
    // if (!crn_in_procer()) return fclose_f(fp);

    int fd = fileno(fp);
    // linfo("%p, %d\n", fp, fd);
    return fclose_f(fp);
}
FILE* fopen(const char *pathname, const char *mode)
{
    if (!fopen_f) initHook();
    // if (!crn_in_procer()) return fopen_f(fds, nfds, timeout);
    // linfo("%s %s\n", pathname, mode);

    FILE* fp = fopen_f(pathname, mode);
    // linfo("fopen fp=%p fnlen=%d %s\n", fp, strlen(pathname), pathname);
    if (fp == 0) { return 0; }
    int fd = fileno(fp);
    hookcb_oncreate(fd, FDISFILE, 0, 0,0,0);
    // linfo("%s %s %d fdnb=%d\n", pathname, mode, fd, fd_is_nonblocking(fd));
    return fp;
}
FILE * freopen (const char *filename, const char *opentype, FILE *stream) {
    assert(1==2);
}
FILE * freopen64 (const char *filename, const char *opentype, FILE *stream){
    assert(1==2);
}

int open(const char *pathname, int flags, ...) {
    if (!open_f) initHook();
    // if (!crn_in_procer()) return open_f(fds, nfds, timeout);
    // linfo("%s %d\n", pathname, flags);

    va_list ap;
    mode_t mode;
    va_start(ap, flags);
    mode = va_arg(ap, int);
    va_end(ap);

    int fd = open_f(pathname, flags, mode);
    // linfo("%s %d %d %s\n", pathname, 0, fd, strerror(errno));
    if (fd > 0) {
        hookcb_oncreate(fd, FDISFILE, 0, 0,0,0);
    }
    return fd;
}
int __open(const char *pathname, int flags, mode_t mode) {
    linfo("%s %d\n", pathname, mode);
    return open(pathname, flags, mode);
}
int open64 (const char *filename, int flags, ...) {
    if (!open64_f) initHook();
    // if (!crn_in_procer()) return open_f(fds, nfds, timeout);
    // linfo("%s %d\n", filename, flags);

    va_list ap;
    mode_t mode;
    va_start(ap, flags);
    mode = va_arg(ap, int);
    va_end(ap);

    int fd = open64_f(filename, flags, mode);
    // linfo("%s %d %d %s\n", filename, 0, fd, strerror(errno));
    if (fd > 0) {
        hookcb_oncreate(fd, FDISFILE, 0, 0,0,0);
    }
    return fd;
}

int creat(const char *pathname, mode_t mode) {
    if (!creat_f) initHook();
    // if (!crn_in_procer()) return open_f(fds, nfds, timeout);
    linfo("%s %d\n", pathname, mode);

    int rv = creat_f(pathname,  mode);
    linfo("%s %d %d %s\n", pathname, mode, rv, strerror(errno));
    if (rv > 0) {
        if (strstr(pathname, "fonts")) {
        }else{
            // memcpy(0x1, 0x2, 3);
        }
    }
    return rv;
}
int openat(int dirfd, const char *pathname, int flags, ...) {
    mode_t mode = 022;
    if (!openat_f) initHook();
    // if (!crn_in_procer()) return open_f(fds, nfds, timeout);
    linfo("%d %s %d\n", dirfd, pathname, mode);

    int rv = openat_f(dirfd, pathname, flags,  mode);
    linfo("%s %d %d %s\n", pathname, mode, rv, strerror(errno));
    if (rv > 0) {
        if (strstr(pathname, "fonts")) {
        }else{
            // memcpy(0x1, 0x2, 3);
        }
    }
    return rv;
}
FILE *fdopen(int fd, const char *mode) {
    if (!fdopen_f) initHook();
    if (!crn_in_procer()) return fdopen_f(fd, mode);
    // if (!crn_in_procer()) return open_f(fds, nfds, timeout);
    linfo("%d %s\n", fd, mode);
    assert(1==2);

    FILE* rv = fdopen_f(fd, mode);
    int fd2 = -1;
    if (rv != 0) {}
    linfo("%d %s %d %s\n", fd, mode, rv, strerror(errno));
    if (rv != 0) {
    }
    return rv;
}

int eventfd(unsigned int initval, int flags) {
    if (!eventfd_f) initHook();
    // if (!crn_in_procer()) return open_f(fds, nfds, timeout);
    // linfo("%d %d\n", initval, flags);
    if (GC_thread_is_registered() == 0) { // hotfix qt event dispatch thread
        linfo("%d %d not gcreg thread %p\n", initval, flags, pthread_self());
        struct GC_stack_base stkbase;
        GC_get_stack_base(&stkbase);
        GC_register_my_thread(&stkbase);
    }

    int rv = eventfd_f(initval, flags);
    // linfo("%d %d\n", initval, flags);
    int fd2 = -1;
    if (rv != 0) {}
    // linfo("%d %d %d %s\n", initval, flags, rv, strerror(errno));
    if (rv != 0) {
        hookcb_oncreate(rv, EVENTFD, 0, 0,0,0);
    }
    return rv;
}

#define CRN_HOOK_PTHREAD
#ifdef CRN_HOOK_PTHREAD
int pthread_create111(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start_routine) (void *), void *arg) {
    linfo("ooo %d\n", 123);
    return 0;
}
#endif

#define CRN_HOOK_MUTEX
#ifdef CRN_HOOK_MUTEX
int pthread_mutex_lock_wip(pthread_mutex_t *mutex)
{
    if (!pmutex_lock_f) initHook();
    ldebug("mtx=%p\n", mutex);
    assert(1==2);
}
int pthread_mutex_trylock_wip(pthread_mutex_t *mutex)
{
    if (!pmutex_trylock_f) initHook();
    ldebug("mtx=%p\n", mutex);
    assert(1==2);
}
int pthread_mutex_unlock_wip(pthread_mutex_t *mutex)
{
    if (!pmutex_unlock_f) initHook();
    ldebug("mtx=%p\n", mutex);
    assert(1==2);
}
int pthread_cond_timedwait_wip(pthread_cond_t *restrict cond,
                           pthread_mutex_t *restrict mutex,
                           const struct timespec *restrict abstime)
{
    if (!pcond_timedwait_f) initHook();
    ldebug("mtx=%p\n", mutex);
    assert(1==2);
}
int pthread_cond_wait_wip(pthread_cond_t *restrict cond,
                      pthread_mutex_t *restrict mutex)
{
    if (!pcond_wait_f) initHook();
    ldebug("mtx=%p\n", mutex);
    assert(1==2);
}
int pthread_cond_broadcast_wip(pthread_cond_t *cond)
{
    if (!pcond_broadcast_f) initHook();
    ldebug("mtx=%p\n", cond);
    assert(1==2);
}
int pthread_cond_signal_wip(pthread_cond_t *cond)
{
    if (!pcond_signal_f) initHook();
    ldebug("mtx=%p\n", cond);
    assert(1==2);
}
#endif

#define CRN_HOOK_EPOLL
#ifdef CRN_HOOK_EPOLL
#if defined(LIBGO_SYS_Linux)
// TODO conflict with libevent epoll_wait
int epoll_wait_wip(int epfd, struct epoll_event *events, int maxevents, int timeout)
{
    if (!epoll_wait_f) initHook();
    linfo("epfd=%d maxevents=%d timeout=%d\n", epfd, maxevents, timeout);
    {
        int rv = epoll_wait_f(epfd, events, maxevents, timeout);
        return rv;
    }
    // return libgo_epoll_wait(epfd, events, maxevents, timeout);
}
#endif
#elif defined(LIBGO_SYS_FreeBSD)
#endif

#if defined(LIBGO_SYS_Linux)
ATTRIBUTE_WEAK extern int __socket(int domain, int type, int protocol);
ATTRIBUTE_WEAK extern int __socketpair(int domain, int type, int protocol, int sv[2]);
ATTRIBUTE_WEAK extern int __connect(int fd, const struct sockaddr *addr, socklen_t addrlen);
ATTRIBUTE_WEAK extern ssize_t __read(int fd, void *buf, size_t count);
ATTRIBUTE_WEAK extern ssize_t __readv(int fd, const struct iovec *iov, int iovcnt);
ATTRIBUTE_WEAK extern ssize_t __recv(int sockfd, void *buf, size_t len, int flags);
ATTRIBUTE_WEAK extern ssize_t __recvfrom(int sockfd, void *buf, size_t len, int flags,
        struct sockaddr *src_addr, socklen_t *addrlen);
ATTRIBUTE_WEAK extern ssize_t __recvmsg(int sockfd, struct msghdr *msg, int flags);
ATTRIBUTE_WEAK extern ssize_t __write(int fd, const void *buf, size_t count);
ATTRIBUTE_WEAK extern ssize_t __writev(int fd, const struct iovec *iov, int iovcnt);
ATTRIBUTE_WEAK extern ssize_t __send(int sockfd, const void *buf, size_t len, int flags);
ATTRIBUTE_WEAK extern ssize_t __sendto(int sockfd, const void *buf, size_t len, int flags,
        const struct sockaddr *dest_addr, socklen_t addrlen);
ATTRIBUTE_WEAK extern ssize_t __sendmsg(int sockfd, const struct msghdr *msg, int flags);
ATTRIBUTE_WEAK extern int __libc_accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen);
ATTRIBUTE_WEAK extern int __libc_poll(struct pollfd *fds, nfds_t nfds, int timeout);
ATTRIBUTE_WEAK extern int __libc_ppoll(struct pollfd *fds, nfds_t nfds,
                          const struct timespec *tmo_p, const sigset_t *sigmask);
ATTRIBUTE_WEAK extern int __select(int nfds, fd_set *readfds, fd_set *writefds,
                          fd_set *exceptfds, struct timeval *timeout);
ATTRIBUTE_WEAK extern int __pselect(int nfds, fd_set *readfds, fd_set *writefds,
                          fd_set *exceptfds, const struct timespec *timeout, const sigset_t *sigmask);
ATTRIBUTE_WEAK extern unsigned int __sleep(unsigned int seconds);
ATTRIBUTE_WEAK extern int __nanosleep(const struct timespec *req, struct timespec *rem);
ATTRIBUTE_WEAK extern int __libc_close(int);
ATTRIBUTE_WEAK extern int __fcntl(int __fd, int __cmd, ...);
ATTRIBUTE_WEAK extern int __ioctl(int fd, unsigned long int request, ...);
ATTRIBUTE_WEAK extern int __getsockopt(int sockfd, int level, int optname,
        void *optval, socklen_t *optlen);
ATTRIBUTE_WEAK extern int __setsockopt(int sockfd, int level, int optname,
        const void *optval, socklen_t optlen);
ATTRIBUTE_WEAK extern int __dup(int);
ATTRIBUTE_WEAK extern int __dup2(int, int);
ATTRIBUTE_WEAK extern int __dup3(int, int, int);
ATTRIBUTE_WEAK extern int __usleep(useconds_t usec);
ATTRIBUTE_WEAK extern int __new_fclose(FILE *fp);
#if defined(LIBGO_SYS_Linux)
ATTRIBUTE_WEAK extern int __gethostbyname_r(const char *__restrict __name,
			    struct hostent *__restrict __result_buf,
			    char *__restrict __buf, size_t __buflen,
			    struct hostent **__restrict __result,
			    int *__restrict __h_errnop);
ATTRIBUTE_WEAK extern int __gethostbyname2_r(const char *name, int af,
        struct hostent *ret, char *buf, size_t buflen,
        struct hostent **result, int *h_errnop);
ATTRIBUTE_WEAK extern int __gethostbyaddr_r(const void *addr, socklen_t len, int type,
        struct hostent *ret, char *buf, size_t buflen,
        struct hostent **result, int *h_errnop);
ATTRIBUTE_WEAK extern int __epoll_wait_nocancel(int epfd, struct epoll_event *events,
        int maxevents, int timeout);
#elif defined(LIBGO_SYS_FreeBSD)
#endif

// 某些版本libc.a中没有__usleep.
ATTRIBUTE_WEAK int __usleep(useconds_t usec)
{
    struct timespec req = {usec / 1000000, usec * 1000};
    return __nanosleep(&req, NULL);
}
#endif


static int doInitHook()
{
    if (connect_f) return 0;
    connect_f = (connect_t)dlsym(RTLD_NEXT, "connect");
    // linfo("%s:%d, doInitHook %p\n", __FILE__, __LINE__, connect_f);
    assert(connect_f != 0);

    if (connect_f) {
        pipe_f = (pipe_t)dlsym(RTLD_NEXT, "pipe");
        socket_f = (socket_t)dlsym(RTLD_NEXT, "socket");
        socketpair_f = (socketpair_t)dlsym(RTLD_NEXT, "socketpair");
        connect_f = (connect_t)dlsym(RTLD_NEXT, "connect");
        read_f = (read_t)dlsym(RTLD_NEXT, "read");
        readv_f = (readv_t)dlsym(RTLD_NEXT, "readv");
        recv_f = (recv_t)dlsym(RTLD_NEXT, "recv");
        recvfrom_f = (recvfrom_t)dlsym(RTLD_NEXT, "recvfrom");
        recvmsg_f = (recvmsg_t)dlsym(RTLD_NEXT, "recvmsg");
        write_f = (write_t)dlsym(RTLD_NEXT, "write");
        writev_f = (writev_t)dlsym(RTLD_NEXT, "writev");
        send_f = (send_t)dlsym(RTLD_NEXT, "send");
        sendto_f = (sendto_t)dlsym(RTLD_NEXT, "sendto");
        sendmsg_f = (sendmsg_t)dlsym(RTLD_NEXT, "sendmsg");
        accept_f = (accept_t)dlsym(RTLD_NEXT, "accept");
        poll_f = (poll_t)dlsym(RTLD_NEXT, "poll");
        ppoll_f = (ppoll_t)dlsym(RTLD_NEXT, "ppoll");
        select_f = (select_t)dlsym(RTLD_NEXT, "select");
        pselect_f = (pselect_t)dlsym(RTLD_NEXT, "pselect");
#if defined(LIBGO_SYS_Macos)
        kqueue_f = (kqueue_t)dlsym(RTLD_NEXT, "kqueue");
        kevent_f = (kevent_t)dlsym(RTLD_NEXT, "kevent");
        kevent64_f = (kevent64_t)dlsym(RTLD_NEXT, "kevent64");
        pread_f = (pread_t)dlsym(RTLD_NEXT, "pread");
        pwrite_f = (pwrite_t)dlsym(RTLD_NEXT, "pwrite");
        preadv_f = (preadv_t)dlsym(RTLD_NEXT, "preadv");
        pwritev_f = (pwritev_t)dlsym(RTLD_NEXT, "pwritev");
        kevent_qos_f = (kevent_qos_t)dlsym(RTLD_NEXT, "kevent_qos");
        kevent_id_f = (kevent_id_t)dlsym(RTLD_NEXT, "kevent_id");
        connectx_f = (connectx_t)dlsym(RTLD_NEXT, "connectx");
        sendfile_f = (sendfile_t)dlsym(RTLD_NEXT, "sendfile");
        bind_f = (bind_t)dlsym(RTLD_NEXT, "bind");
        listen_f = (listen_t)dlsym(RTLD_NEXT, "listen");
        shutdown_f = (shutdown_t)dlsym(RTLD_NEXT, "shutdown");
        getsockname_f = (getsockname_t)dlsym(RTLD_NEXT, "getsockname");
        getpeername_f = (getpeername_t)dlsym(RTLD_NEXT, "getpeername");
        getifaddrs_f = (getifaddrs_t)dlsym(RTLD_NEXT, "getifaddrs");
        gethostbyname_f = (gethostbyname_t)dlsym(RTLD_NEXT, "gethostbyname");
        gethostbyname2_f = (gethostbyname2_t)dlsym(RTLD_NEXT, "gethostbyname2");
        gethostbyaddr_f = (gethostbyaddr_t)dlsym(RTLD_NEXT, "gethostbyaddr");
        getnameinfo_f = (getnameinfo_t)dlsym(RTLD_NEXT, "getnameinfo");
#endif
        sleep_f = (sleep_t)dlsym(RTLD_NEXT, "sleep");
        usleep_f = (usleep_t)dlsym(RTLD_NEXT, "usleep");
        nanosleep_f = (nanosleep_t)dlsym(RTLD_NEXT, "nanosleep");
        close_f = (close_t)dlsym(RTLD_NEXT, "close");
        fcntl_f = (fcntl_t)dlsym(RTLD_NEXT, "fcntl");
        ioctl_f = (ioctl_t)dlsym(RTLD_NEXT, "ioctl");
        getsockopt_f = (getsockopt_t)dlsym(RTLD_NEXT, "getsockopt");
        setsockopt_f = (setsockopt_t)dlsym(RTLD_NEXT, "setsockopt");
        dup_f = (dup_t)dlsym(RTLD_NEXT, "dup");
        dup2_f = (dup2_t)dlsym(RTLD_NEXT, "dup2");
        dup3_f = (dup3_t)dlsym(RTLD_NEXT, "dup3");
        fclose_f = (fclose_t)dlsym(RTLD_NEXT, "fclose");
        fopen_f = (fopen_t)dlsym(RTLD_NEXT, "fopen");
        open_f = (open_t)dlsym(RTLD_NEXT, "open");
        open64_f = (open_t)dlsym(RTLD_NEXT, "open64");
        creat_f = (creat_t)dlsym(RTLD_NEXT, "creat");
        openat_f = (openat_t)dlsym(RTLD_NEXT, "openat");
        fdopen_f = (fdopen_t)dlsym(RTLD_NEXT, "fdopen");
        eventfd_f = (eventfd_t)dlsym(RTLD_NEXT, "eventfd");
        pmutex_lock_f = (pmutex_lock_t)dlsym(RTLD_NEXT, "pthread_mutex_lock");
        pmutex_trylock_f = (pmutex_trylock_t)dlsym(RTLD_NEXT, "pthread_mutex_trylock");
        pmutex_unlock_f = (pmutex_unlock_t)dlsym(RTLD_NEXT, "pthread_mutex_unlock");
        pcond_timedwait_f = (pcond_timedwait_t)dlsym(RTLD_NEXT, "pthread_cond_timedwait");
        pcond_wait_f = (pcond_wait_t)dlsym(RTLD_NEXT, "pthread_cond_wait");
        pcond_signal_f = (pcond_signal_t)dlsym(RTLD_NEXT, "pthread_cond_signal");
        pcond_broadcast_f = (pcond_broadcast_t)dlsym(RTLD_NEXT, "pthread_cond_broadcast");

#if defined(LIBGO_SYS_Linux)
        inotify_init_f = (inotify_init_t)dlsym(RTLD_NEXT, "inotify_init");
        inotify_init1_f = (inotify_init1_t)dlsym(RTLD_NEXT, "inotify_init1");
        pipe2_f = (pipe2_t)dlsym(RTLD_NEXT, "pipe2");
        gethostbyname_r_f = (gethostbyname_r_t)dlsym(RTLD_NEXT, "gethostbyname_r");
        gethostbyname2_r_f = (gethostbyname2_r_t)dlsym(RTLD_NEXT, "gethostbyname2_r");
        gethostbyaddr_r_f = (gethostbyaddr_r_t)dlsym(RTLD_NEXT, "gethostbyaddr_r");
        epoll_wait_f = (epoll_wait_t)dlsym(RTLD_NEXT, "epoll_wait");
#elif defined(LIBGO_SYS_FreeBSD)
#endif
    } else {
#if defined(LIBGO_SYS_Linux)
        pipe_f = &__pipe;
//        printf("use static hook. pipe_f=%p\n", (void*)pipe_f);
        socket_f = &__socket;
        socketpair_f = &__socketpair;
        connect_f = &__connect;
        read_f = &__read;
        readv_f = &__readv;
        recv_f = &__recv;
        recvfrom_f = &__recvfrom;
        recvmsg_f = &__recvmsg;
        write_f = &__write;
        writev_f = &__writev;
        send_f = &__send;
        sendto_f = &__sendto;
        sendmsg_f = &__sendmsg;
        accept_f = &__libc_accept;
        poll_f = &__libc_poll;
        ppoll_f = &__libc_ppoll;
        select_f = &__select;
        pselect_f = &__pselect;
        sleep_f = &__sleep;
        usleep_f = &__usleep;
        nanosleep_f = &__nanosleep;
        close_f = &__libc_close;
        fcntl_f = &__fcntl;
        ioctl_f = &__ioctl;
        getsockopt_f = &__getsockopt;
        setsockopt_f = &__setsockopt;
        dup_f = &__dup;
        dup2_f = &__dup2;
        dup3_f = &__dup3;
        fclose_f = &__new_fclose;

#if defined(LIBGO_SYS_Linux)
        pipe2_f = &__pipe2;
        gethostbyname_r_f = &__gethostbyname_r;
        gethostbyname2_r_f = &__gethostbyname2_r;
        gethostbyaddr_r_f = &__gethostbyaddr_r;
        epoll_wait_f = &__epoll_wait_nocancel;
#elif defined(LIBGO_SYS_FreeBSD)
#endif
#endif
    }

    if (!pipe_f || !socket_f || !socketpair_f ||
            !connect_f || !read_f || !write_f || !readv_f || !writev_f || !send_f
            || !sendto_f || !sendmsg_f || !accept_f || !poll_f || !select_f
            || !sleep_f|| !usleep_f || !nanosleep_f || !close_f || !fcntl_f || !setsockopt_f
            || !getsockopt_f || !dup_f || !dup2_f || !fclose_f
#if defined(LIBGO_SYS_Linux)
            || !pipe2_f
            || !gethostbyname_r_f
            || !gethostbyname2_r_f
            || !gethostbyaddr_r_f
            || !epoll_wait_f
#elif defined(LIBGO_SYS_FreeBSD)
#endif
            // 老版本linux中没有dup3, 无需校验
            // || !dup3_f
            )
    {
        fprintf(stderr, "Hook syscall failed. Please don't remove libc.a when static-link.\n");
        exit(1);
    }
    return 0;
}

#if defined(LIBGO_SYS_Macos)
static void crn_check_macho_fixups(void)
{
    const struct mach_header_64 *mh =
        (const struct mach_header_64 *)_dyld_get_image_header(0);
    if (!mh || mh->magic != MH_MAGIC_64) {
        crn_simlog(LOGLVL_INFO, __FILE__, __LINE__, __func__,
                   "macho main fixups: skip magic=%08x\n",
                   mh ? (unsigned)mh->magic : 0u);
        return;
    }

    const uint32_t crn_lc_dyld_chained_fixups = 0x80000034u;
    const uint8_t *cur = (const uint8_t *)mh + sizeof(*mh);
    int chained = 0;
    unsigned int la_sz = 0;
    unsigned int nl_sz = 0;

    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)cur;
        if (lc->cmd == crn_lc_dyld_chained_fixups) chained = 1;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg =
                (const struct segment_command_64 *)lc;
            if (strcmp(seg->segname, SEG_DATA) == 0 ||
                strcmp(seg->segname, "__DATA_CONST") == 0) {
                const struct section_64 *sect =
                    (const struct section_64 *)(seg + 1);
                for (uint32_t j = 0; j < seg->nsects; j++, sect++) {
                    if ((sect->flags & SECTION_TYPE) == S_LAZY_SYMBOL_POINTERS) {
                        la_sz += (unsigned int)sect->size;
                    }
                    if ((sect->flags & SECTION_TYPE) == S_NON_LAZY_SYMBOL_POINTERS) {
                        nl_sz += (unsigned int)sect->size;
                    }
                }
            }
        }
        cur += lc->cmdsize;
    }

    crn_simlog(LOGLVL_INFO, __FILE__, __LINE__, __func__,
               "macho main fixups: chained=%d la=%u nl=%u fishhook=%s\n",
               chained, la_sz, nl_sz,
               (!chained && (la_sz || nl_sz)) ? "yes" : "no");
}
#endif

#if defined(LIBGO_SYS_Macos)
static void crn_rebind_libc_symbols(void)
{
    static int done = 0;
    if (done) return;
    done = 1;

    void *header = (void *)_dyld_get_image_header(0);
    if (!header) return;

    /* fishhook 的 replaced 只作输出；不能写进 *_f，否则会把 doInitHook()
     * 用 dlsym 填好的真实 libc 地址覆盖成未绑定的 dyld stub，造成 wrapper 递归。 */
    void* orig_slot = NULL;
    struct rebinding rbs[] = {
        { "sleep", (void *)sleep, &orig_slot },
        { "usleep", (void *)usleep, &orig_slot },
        { "nanosleep", (void *)nanosleep, &orig_slot },
        { "poll", (void *)poll, &orig_slot },
        { "select", (void *)select, &orig_slot },
        { "pselect", (void *)pselect, &orig_slot },
        { "accept", (void *)accept, &orig_slot },
        { "read", (void *)read, &orig_slot },
        { "recv", (void *)recv, &orig_slot },
        { "recvfrom", (void *)recvfrom, &orig_slot },
        { "recvmsg", (void *)recvmsg, &orig_slot },
        { "write", (void *)write, &orig_slot },
        { "writev", (void *)writev, &orig_slot },
        { "send", (void *)send, &orig_slot },
        { "sendto", (void *)sendto, &orig_slot },
        { "sendmsg", (void *)sendmsg, &orig_slot },
        { "close", (void *)close, &orig_slot },
        { "fcntl", (void *)fcntl, &orig_slot },
        { "ioctl", (void *)ioctl, &orig_slot },
        { "getsockopt", (void *)getsockopt, &orig_slot },
        { "setsockopt", (void *)setsockopt, &orig_slot },
        { "dup", (void *)dup, &orig_slot },
        { "dup2", (void *)dup2, &orig_slot },
        { "socket", (void *)socket, &orig_slot },
        { "socketpair", (void *)socketpair, &orig_slot },
        { "connect", (void *)connect, &orig_slot },
        { "pipe", (void *)pipe, &orig_slot },
        { "open", (void *)open, &orig_slot },
        { "creat", (void *)creat, &orig_slot },
        { "openat", (void *)openat, &orig_slot },
        { "fopen", (void *)fopen, &orig_slot },
        { "fclose", (void *)fclose, &orig_slot },
        { "readv", (void *)readv, &orig_slot },
        { "getaddrinfo", (void *)getaddrinfo, &orig_slot },
        { "kqueue", (void *)kqueue, &orig_slot },
        { "kevent", (void *)kevent, &orig_slot },
        { "kevent64", (void *)kevent64, &orig_slot },
        { "pread", (void *)pread, &orig_slot },
        { "pwrite", (void *)pwrite, &orig_slot },
        { "preadv", (void *)preadv, &orig_slot },
        { "pwritev", (void *)pwritev, &orig_slot },
        { "read$NOCANCEL", (void *)read$NOCANCEL, &orig_slot },
        { "write$NOCANCEL", (void *)write$NOCANCEL, &orig_slot },
        { "recv$NOCANCEL", (void *)recv$NOCANCEL, &orig_slot },
        { "send$NOCANCEL", (void *)send$NOCANCEL, &orig_slot },
        { "accept$NOCANCEL", (void *)accept$NOCANCEL, &orig_slot },
        { "connect$NOCANCEL", (void *)connect$NOCANCEL, &orig_slot },
        { "poll$NOCANCEL", (void *)poll$NOCANCEL, &orig_slot },
        { "select$NOCANCEL", (void *)select$NOCANCEL, &orig_slot },
        { "pselect$NOCANCEL", (void *)pselect$NOCANCEL, &orig_slot },
        { "kqueue$NOCANCEL", (void *)kqueue$NOCANCEL, &orig_slot },
        { "kevent$NOCANCEL", (void *)kevent$NOCANCEL, &orig_slot },
        { "kevent_qos", (void *)kevent_qos, &orig_slot },
        { "kevent_id", (void *)kevent_id, &orig_slot },
        { "connectx", (void *)connectx, &orig_slot },
        { "sendfile", (void *)sendfile, &orig_slot },
        { "bind", (void *)bind, &orig_slot },
        { "listen", (void *)listen, &orig_slot },
        { "shutdown", (void *)shutdown, &orig_slot },
        { "getsockname", (void *)getsockname, &orig_slot },
        { "getpeername", (void *)getpeername, &orig_slot },
        { "getifaddrs", (void *)getifaddrs, &orig_slot },
        { "readv$NOCANCEL", (void *)readv$NOCANCEL, &orig_slot },
        { "writev$NOCANCEL", (void *)writev$NOCANCEL, &orig_slot },
        { "recvfrom$NOCANCEL", (void *)recvfrom$NOCANCEL, &orig_slot },
        { "recvmsg$NOCANCEL", (void *)recvmsg$NOCANCEL, &orig_slot },
        { "sendto$NOCANCEL", (void *)sendto$NOCANCEL, &orig_slot },
        { "sendmsg$NOCANCEL", (void *)sendmsg$NOCANCEL, &orig_slot },
        { "socket$NOCANCEL", (void *)socket$NOCANCEL, &orig_slot },
        { "socketpair$NOCANCEL", (void *)socketpair$NOCANCEL, &orig_slot },
        { "open$NOCANCEL", (void *)open$NOCANCEL, &orig_slot },
        { "close$NOCANCEL", (void *)close$NOCANCEL, &orig_slot },
        { "dup$NOCANCEL", (void *)dup$NOCANCEL, &orig_slot },
        { "dup2$NOCANCEL", (void *)dup2$NOCANCEL, &orig_slot },
        { "kevent64$NOCANCEL", (void *)kevent64$NOCANCEL, &orig_slot },
        { "pread$NOCANCEL", (void *)pread$NOCANCEL, &orig_slot },
        { "pwrite$NOCANCEL", (void *)pwrite$NOCANCEL, &orig_slot },
        { "nanosleep$NOCANCEL", (void *)nanosleep$NOCANCEL, &orig_slot },
        { "gethostbyname", (void *)gethostbyname, &orig_slot },
        { "gethostbyname2", (void *)gethostbyname2, &orig_slot },
        { "gethostbyaddr", (void *)gethostbyaddr, &orig_slot },
        { "getnameinfo", (void *)getnameinfo, &orig_slot },
        { "fcntl$NOCANCEL", (void *)fcntl$NOCANCEL, &orig_slot },
        { "ioctl$NOCANCEL", (void *)ioctl$NOCANCEL, &orig_slot },
        { "select$DARWIN_EXTSN", (void *)select, &orig_slot },
        { "pselect$DARWIN_EXTSN", (void *)pselect, &orig_slot },
        { "select$DARWIN_EXTSN$NOCANCEL", (void *)select$DARWIN_EXTSN$NOCANCEL, &orig_slot },
        { "sigsuspend$NOCANCEL", (void *)sigsuspend$NOCANCEL, &orig_slot },
        { "openat$NOCANCEL", (void *)openat$NOCANCEL, &orig_slot },
        { "pselect$DARWIN_EXTSN$NOCANCEL", (void *)pselect$DARWIN_EXTSN$NOCANCEL, &orig_slot },
    };

    int rv = rebind_symbols_image(header, _dyld_get_image_vmaddr_slide(0),
                                  rbs, sizeof(rbs) / sizeof(rbs[0]));
    crn_simlog(LOGLVL_INFO, __FILE__, __LINE__, __func__,
               "fishhook rebind main rv=%d\n", rv);
}
#endif

static int isInit = 0;
void initHook()
{
    isInit = doInitHook();
#if defined(LIBGO_SYS_Macos)
    crn_check_macho_fixups();
    crn_rebind_libc_symbols();
#endif
    (void)isInit;
}

int crn_hooked_fncnt(void) { return g_hooked_fncnt; }

#ifdef STANDALONE_HOOK
void main() {
    int a = socket(1, 1,1);
    printf("a=%d\n", a);
}
#endif
