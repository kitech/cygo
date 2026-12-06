#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <stdint.h>
#include <string.h>

#include "MinHook.h"
#include "coronapriv.h"
#include "yieldtypes.h"
#include "iohook_win.h"

/* pthread 包装指针：futex.c 通过它调用 libc 实现（W1 起保持不变）。 */
pmutex_lock_t pmutex_lock_f = pthread_mutex_lock;
pmutex_trylock_t pmutex_trylock_f = pthread_mutex_trylock;
pmutex_unlock_t pmutex_unlock_f = pthread_mutex_unlock;

pcond_timedwait_t pcond_timedwait_f = pthread_cond_timedwait;
pcond_wait_t pcond_wait_f = pthread_cond_wait;
pcond_signal_t pcond_signal_f = pthread_cond_signal;
pcond_broadcast_t pcond_broadcast_f = pthread_cond_broadcast;

/* 接入：initHook() 是各入口（winprobe boot / main2 / tests）统一的 hook
 * 初始化点，Windows 下转调 crn_win_hook_install() 安装进程内 detour。 */
void initHook(void) {
    crn_win_hook_install();
}

int g_hooked_fncnt = 0;
static int g_hook_errs = 0;
static volatile LONG g_hook_hits = 0;
static volatile LONG g_init_done = 0;

/* ---------------------------------------------------- 原函数（trampoline） */
typedef SOCKET (WSAAPI *crn_pfn_socket)(int, int, int);
typedef int    (WSAAPI *crn_pfn_connect)(SOCKET, const struct sockaddr *, int);
typedef SOCKET (WSAAPI *crn_pfn_accept)(SOCKET, struct sockaddr *, int *);
typedef int    (WSAAPI *crn_pfn_wsaconnect)(SOCKET, const struct sockaddr *, int, LPWSABUF, LPWSABUF, LPQOS, LPQOS);
typedef SOCKET (WSAAPI *crn_pfn_wsaaccept)(SOCKET, struct sockaddr *, LPINT, LPCONDITIONPROC, DWORD_PTR);
typedef int    (WSAAPI *crn_pfn_recv)(SOCKET, char *, int, int);
typedef int    (WSAAPI *crn_pfn_send)(SOCKET, const char *, int, int);
typedef int    (WSAAPI *crn_pfn_recvfrom)(SOCKET, char *, int, int, struct sockaddr *, int *);
typedef int    (WSAAPI *crn_pfn_sendto)(SOCKET, const char *, int, int, const struct sockaddr *, int);
typedef int    (WSAAPI *crn_pfn_shutdown)(SOCKET, int);
typedef int    (WSAAPI *crn_pfn_closesocket)(SOCKET);
typedef int    (WSAAPI *crn_pfn_ioctlsocket)(SOCKET, long, u_long *);
typedef int    (__cdecl *crn_pfn_read)(int, void *, unsigned int);
typedef int    (__cdecl *crn_pfn_write)(int, const void *, unsigned int);
typedef int    (__cdecl *crn_pfn_close)(int);
typedef int    (__cdecl *crn_pfn_open_osfhandle)(intptr_t, int);
typedef int    (__cdecl *crn_pfn_dup)(int);
typedef int    (__cdecl *crn_pfn_dup2)(int, int);
typedef int    (WSAAPI *crn_pfn_select)(int, fd_set *, fd_set *, fd_set *, const struct timeval *);
typedef int    (WSAAPI *crn_pfn_wsapoll)(WSAPOLLFD *, ULONG, INT);
typedef SOCKET (WSAAPI *crn_pfn_wsasocketa)(int, int, int, LPWSAPROTOCOL_INFOA, GROUP, DWORD);
typedef SOCKET (WSAAPI *crn_pfn_wsasocketw)(int, int, int, LPWSAPROTOCOL_INFOW, GROUP, DWORD);
typedef int    (WSAAPI *crn_pfn_wsarecv)(SOCKET, LPWSABUF, DWORD, LPDWORD, LPDWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int    (WSAAPI *crn_pfn_wsasend)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int    (WSAAPI *crn_pfn_wsarecvfrom)(SOCKET, LPWSABUF, DWORD, LPDWORD, LPDWORD, struct sockaddr *, LPINT, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int    (WSAAPI *crn_pfn_wsasendto)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const struct sockaddr *, int, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int    (WSAAPI *crn_pfn_wsasendmsg)(SOCKET, LPWSAMSG, DWORD, LPDWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef void   (WINAPI *crn_pfn_sleep)(DWORD);
typedef DWORD  (WINAPI *crn_pfn_sleepex)(DWORD, BOOL);
typedef int    (WSAAPI *crn_pfn_wsaeventselect)(SOCKET, WSAEVENT, long);
typedef int    (WSAAPI *crn_pfn_wsaasyncselect)(SOCKET, HWND, u_int, long);
typedef struct hostent *(WSAAPI *crn_pfn_gethostbyname)(const char *);
typedef int    (WSAAPI *crn_pfn_getaddrinfo)(const char *, const char *, const struct addrinfo *, struct addrinfo **);
typedef void   (WSAAPI *crn_pfn_freeaddrinfo)(struct addrinfo *);
typedef struct hostent *(WSAAPI *crn_pfn_gethostbyaddr)(const char *, int, int);
typedef int    (WSAAPI *crn_pfn_getaddrinfow)(PCWSTR, PCWSTR, const ADDRINFOW *, PADDRINFOW *);
typedef int    (WSAAPI *crn_pfn_getaddrinfoexa)(PCSTR, PCSTR, DWORD, LPGUID, const ADDRINFOEXA *, PADDRINFOEXA *, PTIMEVAL, LPOVERLAPPED, LPLOOKUPSERVICE_COMPLETION_ROUTINE, LPHANDLE);
typedef int    (WSAAPI *crn_pfn_getaddrinfoexw)(PCWSTR, PCWSTR, DWORD, LPGUID, const ADDRINFOEXW *, PADDRINFOEXW *, PTIMEVAL, LPOVERLAPPED, LPLOOKUPSERVICE_COMPLETION_ROUTINE, LPHANDLE);
typedef HANDLE (WSAAPI *crn_pfn_wsaasyncgethostbyname)(HWND, u_int, const char *, char *, int);
typedef HANDLE (WSAAPI *crn_pfn_wsaasyncgethostbyaddr)(HWND, u_int, const char *, int, int, char *, int);

typedef int    (WSAAPI *crn_pfn_getnameinfo)(const struct sockaddr *, socklen_t, char *, DWORD, char *, DWORD, int);
typedef INT    (WSAAPI *crn_pfn_getnameinfow)(const SOCKADDR *, socklen_t, PWCHAR, DWORD, PWCHAR, DWORD, INT);

static crn_pfn_socket      p_socket      = NULL;
static crn_pfn_connect     p_connect     = NULL;
static crn_pfn_accept      p_accept      = NULL;
static crn_pfn_wsaconnect  p_wsaconnect  = NULL;
static crn_pfn_wsaaccept   p_wsaaccept   = NULL;
static crn_pfn_recv        p_recv        = NULL;
static crn_pfn_send        p_send        = NULL;
static crn_pfn_recvfrom    p_recvfrom    = NULL;
static crn_pfn_sendto      p_sendto      = NULL;
static crn_pfn_shutdown    p_shutdown    = NULL;
static crn_pfn_closesocket p_closesocket = NULL;
static crn_pfn_ioctlsocket p_ioctlsocket = NULL;
static crn_pfn_select      p_select      = NULL;
static crn_pfn_wsapoll     p_wsapoll     = NULL;
static crn_pfn_wsasocketa  p_wsasocketa  = NULL;
static crn_pfn_wsasocketw  p_wsasocketw  = NULL;
static crn_pfn_wsarecv     p_wsarecv     = NULL;
static crn_pfn_wsasend     p_wsasend     = NULL;
static crn_pfn_wsarecvfrom p_wsarecvfrom = NULL;
static crn_pfn_wsasendto   p_wsasendto   = NULL;
static crn_pfn_wsasendmsg  p_wsasendmsg  = NULL;
static crn_pfn_sleep            p_sleep            = NULL;
static crn_pfn_sleepex          p_sleepex          = NULL;
static crn_pfn_wsaeventselect   p_wsaeventselect   = NULL;
static crn_pfn_wsaasyncselect   p_wsaasyncselect   = NULL;
static crn_pfn_gethostbyname    p_gethostbyname    = NULL;
static crn_pfn_getaddrinfo      p_getaddrinfo      = NULL;
static crn_pfn_freeaddrinfo     p_freeaddrinfo     = NULL;
static crn_pfn_gethostbyaddr    p_gethostbyaddr    = NULL;
static crn_pfn_getaddrinfow     p_GetAddrInfoW     = NULL;
static crn_pfn_getaddrinfoexa   p_GetAddrInfoExA   = NULL;
static crn_pfn_getaddrinfoexw   p_GetAddrInfoExW   = NULL;
static crn_pfn_wsaasyncgethostbyname p_WSAAsyncGetHostByName = NULL;
static crn_pfn_wsaasyncgethostbyaddr p_WSAAsyncGetHostByAddr = NULL;
static crn_pfn_getnameinfo     p_getnameinfo     = NULL;
static crn_pfn_getnameinfow    p_GetNameInfoW    = NULL;
static crn_pfn_read        p__read       = NULL;
static crn_pfn_write       p__write      = NULL;
static crn_pfn_close       p__close      = NULL;
static crn_pfn_open_osfhandle p__open_osfhandle = NULL;
static crn_pfn_dup         p__dup        = NULL;
static crn_pfn_dup2        p__dup2       = NULL;

/* -------------------------------------------- SOCKET 集合（按低 32 位匹配） */
#define CRN_WS_MAX 256

typedef struct {
    volatile uintptr_t sock;    /* 完整 SOCKET；0 表示空槽 */
    volatile int       user_nb; /* 调用方通过 ioctlsocket 显式设过非阻塞 */
} crn_wsent;

static crn_wsent g_ws[CRN_WS_MAX];
static volatile LONG g_ws_lock = 0;

static void ws_lock(void) {
    while (InterlockedCompareExchange(&g_ws_lock, 1, 0) != 0) { }
}
static void ws_unlock(void) {
    InterlockedExchange(&g_ws_lock, 0);
}

static void ws_add(SOCKET s) {
    if (s == INVALID_SOCKET) return;
    uintptr_t v = (uintptr_t)s;
    ws_lock();
    int empty = -1;
    for (int i = 0; i < CRN_WS_MAX; i++) {
        if (g_ws[i].sock == v) { ws_unlock(); return; }
        if (g_ws[i].sock == 0 && empty < 0) empty = i;
    }
    if (empty >= 0) { g_ws[empty].sock = v; g_ws[empty].user_nb = 0; }
    ws_unlock();
}

static void ws_remove(SOCKET s) {
    uintptr_t v = (uintptr_t)s;
    ws_lock();
    for (int i = 0; i < CRN_WS_MAX; i++) {
        if (g_ws[i].sock == v) { g_ws[i].sock = 0; g_ws[i].user_nb = 0; break; }
    }
    ws_unlock();
}

static SOCKET ws_find_low(uint32_t low) {
    SOCKET ret = INVALID_SOCKET;
    ws_lock();
    for (int i = 0; i < CRN_WS_MAX; i++) {
        uintptr_t v = g_ws[i].sock;
        if (v != 0 && (uint32_t)v == low) { ret = (SOCKET)v; break; }
    }
    ws_unlock();
    return ret;
}

/* 归一化：调用方传下来的 SOCKET 可能只在低 32 位有效（跨 DLL/CRT 的 fd），
 * 统一换成登记表里的完整句柄；未登记的原样返回。 */
static SOCKET ws_map_sock(SOCKET s) {
    if (s == INVALID_SOCKET) return s;
    SOCKET real = ws_find_low((uint32_t)(uintptr_t)s);
    return real != INVALID_SOCKET ? real : s;
}

static int ws_user_nb(SOCKET s) {
    uintptr_t v = (uintptr_t)s;
    int nb = 0;
    ws_lock();
    for (int i = 0; i < CRN_WS_MAX; i++) {
        if (g_ws[i].sock == v) { nb = g_ws[i].user_nb; break; }
    }
    ws_unlock();
    return nb;
}

static void ws_set_user_nb(SOCKET s, int nb) {
    uintptr_t v = (uintptr_t)s;
    ws_lock();
    for (int i = 0; i < CRN_WS_MAX; i++) {
        if (g_ws[i].sock == v) { g_ws[i].user_nb = nb; break; }
    }
    ws_unlock();
}

static void ws_ensure(SOCKET s) {
    if (s == INVALID_SOCKET) return;
    if (ws_find_low((uint32_t)(uintptr_t)s) == s) return;
    ws_add(s);
    if (p_ioctlsocket) {
        u_long one = 1;
        p_ioctlsocket(s, FIONBIO, &one);
    }
}

static void ws_yield(SOCKET s, int ytype) {
    crn_procer_yield((int64_t)(uintptr_t)s, ytype);
}

/* yieldinfo.fds[19]：多 fd 最多 18 项（含 1 个超时项）。 */
#define CRN_WIN_YFDS 18

/* 追加一个待挂起事件；容量满或 INVALID 时原样返回 n。 */
static int ws_push_ev(int64_t *fds, int *ytypes, int n, SOCKET s, int ytype) {
    if (n >= CRN_WIN_YFDS) return n;
    if (s == INVALID_SOCKET) return n;
    fds[n] = (int64_t)(uintptr_t)s;
    ytypes[n] = ytype;
    return n + 1;
}

/* ------------------------------------------------------------ ws2_32 detours */
static SOCKET WSAAPI det_socket(int af, int type, int protocol) {
    InterlockedIncrement(&g_hook_hits);
    SOCKET s = p_socket(af, type, protocol);
    if (s != INVALID_SOCKET && crn_in_procer()) ws_ensure(s);
    return s;
}

static SOCKET WSAAPI det_wsasocketa(int af, int type, int protocol,
                                    LPWSAPROTOCOL_INFOA info, GROUP group, DWORD flags) {
    InterlockedIncrement(&g_hook_hits);
    SOCKET s = p_wsasocketa(af, type, protocol, info, group, flags);
    if (s != INVALID_SOCKET && crn_in_procer()) ws_ensure(s);
    return s;
}

static SOCKET WSAAPI det_wsasocketw(int af, int type, int protocol,
                                    LPWSAPROTOCOL_INFOW info, GROUP group, DWORD flags) {
    InterlockedIncrement(&g_hook_hits);
    SOCKET s = p_wsasocketw(af, type, protocol, info, group, flags);
    if (s != INVALID_SOCKET && crn_in_procer()) ws_ensure(s);
    return s;
}

static int WSAAPI det_connect(SOCKET s, const struct sockaddr *name, int namelen) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    if (!crn_in_procer()) return p_connect(s, name, namelen);
    ws_ensure(s);
    if (ws_user_nb(s)) return p_connect(s, name, namelen);

    int rv = p_connect(s, name, namelen);
    if (rv == 0) return 0;
    int err = WSAGetLastError();
    if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS && err != WSAEALREADY)
        return SOCKET_ERROR;

    for (;;) {
        ws_yield(s, YIELD_TYPE_CONNECT);
        int soerr = 0;
        int slen = (int)sizeof(soerr);
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen) == SOCKET_ERROR)
            return SOCKET_ERROR;
        if (soerr == 0) return 0;
        if (soerr == WSAEWOULDBLOCK || soerr == WSAEINPROGRESS || soerr == WSAEALREADY)
            continue;
        WSASetLastError(soerr);
        return SOCKET_ERROR;
    }
}

static SOCKET WSAAPI det_accept(SOCKET s, struct sockaddr *addr, int *addrlen) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    if (!crn_in_procer()) return p_accept(s, addr, addrlen);
    ws_ensure(s);
    if (ws_user_nb(s)) return p_accept(s, addr, addrlen);

    for (;;) {
        SOCKET rv = p_accept(s, addr, addrlen);
        if (rv != INVALID_SOCKET) { ws_ensure(rv); return rv; }
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) { ws_yield(s, YIELD_TYPE_ACCEPT); continue; }
        return INVALID_SOCKET;
    }
}

static int WSAAPI det_wsaconnect(SOCKET s, const struct sockaddr *name, int namelen,
                                 LPWSABUF lpCallerData, LPWSABUF lpCalleeData,
                                 LPQOS lpSQOS, LPQOS lpGQOS) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    /* 带 QoS / 连接数据时无法在协程里同步模拟握手，直接透传。 */
    if (lpCallerData != NULL || lpCalleeData != NULL || lpSQOS != NULL || lpGQOS != NULL)
        return p_wsaconnect(s, name, namelen, lpCallerData, lpCalleeData, lpSQOS, lpGQOS);
    if (!crn_in_procer())
        return p_wsaconnect(s, name, namelen, lpCallerData, lpCalleeData, lpSQOS, lpGQOS);
    ws_ensure(s);
    if (ws_user_nb(s))
        return p_wsaconnect(s, name, namelen, lpCallerData, lpCalleeData, lpSQOS, lpGQOS);

    int rv = p_wsaconnect(s, name, namelen, lpCallerData, lpCalleeData, lpSQOS, lpGQOS);
    if (rv == 0) return 0;
    int err = WSAGetLastError();
    if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS && err != WSAEALREADY)
        return SOCKET_ERROR;

    for (;;) {
        ws_yield(s, YIELD_TYPE_CONNECT);
        int soerr = 0;
        int slen = (int)sizeof(soerr);
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen) == SOCKET_ERROR)
            return SOCKET_ERROR;
        if (soerr == 0) return 0;
        if (soerr == WSAEWOULDBLOCK || soerr == WSAEINPROGRESS || soerr == WSAEALREADY)
            continue;
        WSASetLastError(soerr);
        return SOCKET_ERROR;
    }
}

static SOCKET WSAAPI det_wsaaccept(SOCKET s, struct sockaddr *addr, LPINT addrlen,
                                   LPCONDITIONPROC lpfnCondition, DWORD_PTR dwCallbackData) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    /* 条件回调会被 OS 同步重复调用，无法与协程重试对齐，带回调直接透传。 */
    if (lpfnCondition != NULL)
        return p_wsaaccept(s, addr, addrlen, lpfnCondition, dwCallbackData);
    if (!crn_in_procer())
        return p_wsaaccept(s, addr, addrlen, lpfnCondition, dwCallbackData);
    ws_ensure(s);
    if (ws_user_nb(s))
        return p_wsaaccept(s, addr, addrlen, lpfnCondition, dwCallbackData);

    for (;;) {
        SOCKET rv = p_wsaaccept(s, addr, addrlen, lpfnCondition, dwCallbackData);
        if (rv != INVALID_SOCKET) { ws_ensure(rv); return rv; }
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) { ws_yield(s, YIELD_TYPE_ACCEPT); continue; }
        return INVALID_SOCKET;
    }
}

static int det_recv_impl(SOCKET s, char *buf, int len, int flags) {
    if (!crn_in_procer()) return p_recv(s, buf, len, flags);
    ws_ensure(s);
    if (ws_user_nb(s)) return p_recv(s, buf, len, flags);

    for (;;) {
        int rv = p_recv(s, buf, len, flags);
        if (rv >= 0) return rv;
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) { ws_yield(s, YIELD_TYPE_RECV); continue; }
        return SOCKET_ERROR;
    }
}

static int det_send_impl(SOCKET s, const char *buf, int len, int flags) {
    if (!crn_in_procer()) return p_send(s, buf, len, flags);
    ws_ensure(s);
    if (ws_user_nb(s)) return p_send(s, buf, len, flags);

    for (;;) {
        int rv = p_send(s, buf, len, flags);
        if (rv >= 0) return rv;
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) { ws_yield(s, YIELD_TYPE_SEND); continue; }
        return SOCKET_ERROR;
    }
}

static int det_recvfrom_impl(SOCKET s, char *buf, int len, int flags,
                             struct sockaddr *from, int *fromlen) {
    if (!crn_in_procer()) return p_recvfrom(s, buf, len, flags, from, fromlen);
    ws_ensure(s);
    if (ws_user_nb(s)) return p_recvfrom(s, buf, len, flags, from, fromlen);

    for (;;) {
        int rv = p_recvfrom(s, buf, len, flags, from, fromlen);
        if (rv >= 0) return rv;
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) { ws_yield(s, YIELD_TYPE_RECVFROM); continue; }
        return SOCKET_ERROR;
    }
}

static int det_sendto_impl(SOCKET s, const char *buf, int len, int flags,
                           const struct sockaddr *to, int tolen) {
    if (!crn_in_procer()) return p_sendto(s, buf, len, flags, to, tolen);
    ws_ensure(s);
    if (ws_user_nb(s)) return p_sendto(s, buf, len, flags, to, tolen);

    for (;;) {
        int rv = p_sendto(s, buf, len, flags, to, tolen);
        if (rv >= 0) return rv;
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) { ws_yield(s, YIELD_TYPE_SENDTO); continue; }
        return SOCKET_ERROR;
    }
}

static int WSAAPI det_recv(SOCKET s, char *buf, int len, int flags) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    return det_recv_impl(s, buf, len, flags);
}

static int WSAAPI det_send(SOCKET s, const char *buf, int len, int flags) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    return det_send_impl(s, buf, len, flags);
}

static int WSAAPI det_recvfrom(SOCKET s, char *buf, int len, int flags,
                               struct sockaddr *from, int *fromlen) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    return det_recvfrom_impl(s, buf, len, flags, from, fromlen);
}

static int WSAAPI det_sendto(SOCKET s, const char *buf, int len, int flags,
                             const struct sockaddr *to, int tolen) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    return det_sendto_impl(s, buf, len, flags, to, tolen);
}

/* ---- WSA 同步收发：仅 lpOverlapped/lpCompletionRoutine 均为空才挂起重试；
 * 带 overlapped 或完成例程属于 IOCP 模型，原样透传。 ---- */
static int WSAAPI det_wsarecv(SOCKET s, LPWSABUF bufs, DWORD nbufs, LPDWORD nread,
                              LPDWORD flags, LPWSAOVERLAPPED ov,
                              LPWSAOVERLAPPED_COMPLETION_ROUTINE cr) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    if (!crn_in_procer()) return p_wsarecv(s, bufs, nbufs, nread, flags, ov, cr);
    ws_ensure(s);
    if (ws_user_nb(s) || ov != NULL || cr != NULL)
        return p_wsarecv(s, bufs, nbufs, nread, flags, ov, cr);

    for (;;) {
        if (p_wsarecv(s, bufs, nbufs, nread, flags, ov, cr) == 0) return 0;
        if (WSAGetLastError() != WSAEWOULDBLOCK) return SOCKET_ERROR;
        ws_yield(s, YIELD_TYPE_RECV);
    }
}

static int WSAAPI det_wsasend(SOCKET s, LPWSABUF bufs, DWORD nbufs, LPDWORD nsent,
                              DWORD flags, LPWSAOVERLAPPED ov,
                              LPWSAOVERLAPPED_COMPLETION_ROUTINE cr) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    if (!crn_in_procer()) return p_wsasend(s, bufs, nbufs, nsent, flags, ov, cr);
    ws_ensure(s);
    if (ws_user_nb(s) || ov != NULL || cr != NULL)
        return p_wsasend(s, bufs, nbufs, nsent, flags, ov, cr);

    for (;;) {
        /* 返回 0 即成功，含部分发送（*nsent < 总长）；不循环重发。 */
        if (p_wsasend(s, bufs, nbufs, nsent, flags, ov, cr) == 0) return 0;
        if (WSAGetLastError() != WSAEWOULDBLOCK) return SOCKET_ERROR;
        ws_yield(s, YIELD_TYPE_SEND);
    }
}

static int WSAAPI det_wsarecvfrom(SOCKET s, LPWSABUF bufs, DWORD nbufs, LPDWORD nread,
                                  LPDWORD flags, struct sockaddr *from, LPINT fromlen,
                                  LPWSAOVERLAPPED ov,
                                  LPWSAOVERLAPPED_COMPLETION_ROUTINE cr) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    if (!crn_in_procer())
        return p_wsarecvfrom(s, bufs, nbufs, nread, flags, from, fromlen, ov, cr);
    ws_ensure(s);
    if (ws_user_nb(s) || ov != NULL || cr != NULL)
        return p_wsarecvfrom(s, bufs, nbufs, nread, flags, from, fromlen, ov, cr);

    for (;;) {
        if (p_wsarecvfrom(s, bufs, nbufs, nread, flags, from, fromlen, ov, cr) == 0) return 0;
        if (WSAGetLastError() != WSAEWOULDBLOCK) return SOCKET_ERROR;
        ws_yield(s, YIELD_TYPE_RECVFROM);
    }
}

static int WSAAPI det_wsasendto(SOCKET s, LPWSABUF bufs, DWORD nbufs, LPDWORD nsent,
                                DWORD flags, const struct sockaddr *to, int tolen,
                                LPWSAOVERLAPPED ov,
                                LPWSAOVERLAPPED_COMPLETION_ROUTINE cr) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    if (!crn_in_procer())
        return p_wsasendto(s, bufs, nbufs, nsent, flags, to, tolen, ov, cr);
    ws_ensure(s);
    if (ws_user_nb(s) || ov != NULL || cr != NULL)
        return p_wsasendto(s, bufs, nbufs, nsent, flags, to, tolen, ov, cr);

    for (;;) {
        if (p_wsasendto(s, bufs, nbufs, nsent, flags, to, tolen, ov, cr) == 0) return 0;
        if (WSAGetLastError() != WSAEWOULDBLOCK) return SOCKET_ERROR;
        ws_yield(s, YIELD_TYPE_SENDTO);
    }
}

static int WSAAPI det_wsasendmsg(SOCKET s, LPWSAMSG msg, DWORD flags, LPDWORD nsent,
                                 LPWSAOVERLAPPED ov,
                                 LPWSAOVERLAPPED_COMPLETION_ROUTINE cr) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    if (!crn_in_procer()) return p_wsasendmsg(s, msg, flags, nsent, ov, cr);
    ws_ensure(s);
    if (ws_user_nb(s) || ov != NULL || cr != NULL)
        return p_wsasendmsg(s, msg, flags, nsent, ov, cr);

    for (;;) {
        if (p_wsasendmsg(s, msg, flags, nsent, ov, cr) == 0) return 0;
        if (WSAGetLastError() != WSAEWOULDBLOCK) return SOCKET_ERROR;
        ws_yield(s, YIELD_TYPE_SENDMSG);
    }
}

static int WSAAPI det_closesocket(SOCKET s) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    ws_remove(s);
    return p_closesocket(s);
}

static int WSAAPI det_ioctlsocket(SOCKET s, long cmd, u_long *argp) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    if (cmd == FIONBIO && argp != NULL) ws_set_user_nb(s, *argp != 0);
    return p_ioctlsocket(s, cmd, argp);
}

static int WSAAPI det_shutdown(SOCKET s, int how) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    return p_shutdown(s, how);
}

/* select ↔ Linux pselect：把 read/write 集合拆成 N 个单 fd watcher，
 * 挂起后由 netpoller 先到先唤醒；醒来先取消其余注册，再零超时重探。 */
static int WSAAPI det_select(int nfds, fd_set *readfds, fd_set *writefds,
                             fd_set *exceptfds, const struct timeval *timeout) {
    InterlockedIncrement(&g_hook_hits);
    (void)nfds;
    if (!crn_in_procer()) return p_select(nfds, readfds, writefds, exceptfds, timeout);

    /* 零超时按原语义立即探测。 */
    if (timeout != NULL && timeout->tv_sec == 0 && timeout->tv_usec == 0)
        return p_select(nfds, readfds, writefds, exceptfds, timeout);

    int64_t deadline = -1;
    if (timeout != NULL)
        deadline = (int64_t)GetTickCount64()
                 + (int64_t)timeout->tv_sec * 1000
                 + ((int64_t)timeout->tv_usec + 999) / 1000;

    for (;;) {
        int64_t fds[CRN_WIN_YFDS];
        int ytypes[CRN_WIN_YFDS];
        int n = 0;
        if (readfds != NULL) {
            for (unsigned i = 0; i < readfds->fd_count; i++) {
                SOCKET s = readfds->fd_array[i];
                if (!ws_user_nb(s)) n = ws_push_ev(fds, ytypes, n, s, YIELD_TYPE_READ);
            }
        }
        if (writefds != NULL) {
            for (unsigned i = 0; i < writefds->fd_count; i++) {
                SOCKET s = writefds->fd_array[i];
                if (!ws_user_nb(s)) n = ws_push_ev(fds, ytypes, n, s, YIELD_TYPE_WRITE);
            }
        }
        /* exceptfds 无对应 netpoller ytype：靠零超时重探。 */

        int64_t waitms = -1;
        if (deadline >= 0) {
            int64_t now = (int64_t)GetTickCount64();
            waitms = deadline > now ? deadline - now : 0;
        }
        if (n == 0 && waitms < 0) {
            struct timeval z = {0, 0};
            return p_select(nfds, readfds, writefds, exceptfds, &z);
        }
        if (waitms >= 0 && n < CRN_WIN_YFDS) {
            fds[n] = waitms > 0 ? waitms : 1;
            ytypes[n] = YIELD_TYPE_MSLEEP;
            n++;
        } else if (n >= CRN_WIN_YFDS) {
            /* 事件多于 yieldinfo 上限：退化为 1ms 轮询，避免漏唤醒/挂死。 */
            fds[0] = 1;
            ytypes[0] = YIELD_TYPE_MSLEEP;
            n = 1;
        }

        crn_procer_yield_multi(YIELD_TYPE_SELECT, n, fds, ytypes);
        netpoller_cancelfiber(crn_fiber_getcur());

        struct timeval z = {0, 0};
        int rv = p_select(nfds, readfds, writefds, exceptfds, &z);
        if (rv != 0) return rv;
        if (deadline >= 0 && (int64_t)GetTickCount64() >= deadline) return 0;
    }
}

/* WSAPoll ↔ Linux __poll：与 select 同一套多 fd 挂起/取消/重探循环，
 * 区别是超时单位 ms（-1 无限）且不跳过调用方设为非阻塞的 socket。 */
static int WSAAPI det_wsapoll(WSAPOLLFD *fdarray, ULONG nfds, INT timeout) {
    InterlockedIncrement(&g_hook_hits);
    if (!crn_in_procer()) return p_wsapoll(fdarray, nfds, timeout);
    if (timeout == 0) return p_wsapoll(fdarray, nfds, timeout);

    int64_t deadline = -1;
    if (timeout > 0) deadline = (int64_t)GetTickCount64() + timeout;

    for (;;) {
        int64_t fds[CRN_WIN_YFDS];
        int ytypes[CRN_WIN_YFDS];
        int n = 0;
        for (ULONG i = 0; i < nfds; i++) {
            SOCKET s = fdarray[i].fd;
            if (fdarray[i].events & POLLIN)
                n = ws_push_ev(fds, ytypes, n, s, YIELD_TYPE_READ);
            if (fdarray[i].events & POLLOUT)
                n = ws_push_ev(fds, ytypes, n, s, YIELD_TYPE_WRITE);
        }

        int64_t waitms = -1;
        if (deadline >= 0) {
            int64_t now = (int64_t)GetTickCount64();
            waitms = deadline > now ? deadline - now : 0;
        }
        if (n == 0 && waitms < 0)
            return p_wsapoll(fdarray, nfds, 0);
        if (waitms >= 0 && n < CRN_WIN_YFDS) {
            fds[n] = waitms > 0 ? waitms : 1;
            ytypes[n] = YIELD_TYPE_MSLEEP;
            n++;
        } else if (n >= CRN_WIN_YFDS) {
            fds[0] = 1;
            ytypes[0] = YIELD_TYPE_MSLEEP;
            n = 1;
        }

        crn_procer_yield_multi(YIELD_TYPE_POLL, n, fds, ytypes);
        netpoller_cancelfiber(crn_fiber_getcur());

        int rv = p_wsapoll(fdarray, nfds, 0);
        if (rv != 0) return rv;
        if (deadline >= 0 && (int64_t)GetTickCount64() >= deadline) return 0;
    }
}

/* --------------------------------------------------------- kernel32 detours */
/* 不经过 detour 的原始 Sleep：GC/调度内部（crn_sleepms_nohook）用它，
 * 避免在不可 yield 的上下文被 hook 捕获。 */
void crn_win_raw_sleep(DWORD ms) {
    if (p_sleep != NULL) { p_sleep(ms); return; }
    Sleep(ms);
}

static void WINAPI det_sleep(DWORD ms) {
    InterlockedIncrement(&g_hook_hits);
    if (!crn_in_procer()) { p_sleep(ms); return; }

    /* Sleep(0) 只让出当前时间片；INFINITE 用超大 timer 等效永久挂起。 */
    if (ms == 0)
        crn_procer_yield(0, YIELD_TYPE_TICK_WAKE);
    else if (ms == INFINITE)
        crn_procer_yield((int64_t)INFINITE, YIELD_TYPE_MSLEEP);
    else
        crn_procer_yield((int64_t)ms, YIELD_TYPE_MSLEEP);
}

static DWORD WINAPI det_sleepex(DWORD ms, BOOL alertable) {
    InterlockedIncrement(&g_hook_hits);
    /* bAlertable=TRUE 带 APC/完成例程语义，原样透传。 */
    if (!crn_in_procer() || alertable) return p_sleepex(ms, alertable);

    if (ms == 0)
        crn_procer_yield(0, YIELD_TYPE_TICK_WAKE);
    else if (ms == INFINITE)
        crn_procer_yield((int64_t)INFINITE, YIELD_TYPE_MSLEEP);
    else
        crn_procer_yield((int64_t)ms, YIELD_TYPE_MSLEEP);
    return 0;
}

/* WSAEventSelect / WSAAsyncSelect 成功后会隐式把 socket 置非阻塞，
 * 记下 user_nb，之后 recv/send 等 detour 直接透传，不替调用方挂起。 */
static int WSAAPI det_wsaeventselect(SOCKET s, WSAEVENT hEvent, long lNetworkEvents) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    if (!crn_in_procer()) return p_wsaeventselect(s, hEvent, lNetworkEvents);
    ws_ensure(s);
    ws_set_user_nb(s, 1);
    return p_wsaeventselect(s, hEvent, lNetworkEvents);
}

static int WSAAPI det_wsaasyncselect(SOCKET s, HWND hWnd, u_int wMsg, long lEvent) {
    InterlockedIncrement(&g_hook_hits);
    s = ws_map_sock(s);
    if (!crn_in_procer()) return p_wsaasyncselect(s, hWnd, wMsg, lEvent);
    ws_ensure(s);
    ws_set_user_nb(s, 1);
    return p_wsaasyncselect(s, hWnd, wMsg, lEvent);
}

/* ------------------------------------------------------------- DNS detour */

/* getaddrinfo/freeaddrinfo：同步透传系统解析器，不投递 evdns/netpoller。
 * 结果由系统堆分配，调用方按原契约交给 freeaddrinfo；二者必须成对 hook，
 * 否则分配/释放会被拆散。getaddrinfo 同时作为下面 gethostbyname 的解析入口。 */
static int WSAAPI det_getaddrinfo(const char *node, const char *service,
                                  const struct addrinfo *hints,
                                  struct addrinfo **res) {
    InterlockedIncrement(&g_hook_hits);
    return p_getaddrinfo(node, service, hints, res);
}

static void WSAAPI det_freeaddrinfo(struct addrinfo *res) {
    InterlockedIncrement(&g_hook_hits);
    p_freeaddrinfo(res);
}

/* Windows 的 gethostbyname 把结果放在线程 TLS（每线程仅一份），同线程上
 * 交替运行的 fiber 会互相覆盖。这里改成每 fiber 私有 hostent：用上面的
 * getaddrinfo 同步解析，再填进 fiber 私有缓冲。与 iohook.c 的 gethostbyname
 * （真实解析器 + fiber 私有缓冲）同构。 */
typedef struct {
    struct hostent  he;
    char           *aliases[1];    /* 仅放结尾 NULL */
    char           *addr_list[9];  /* 最多 8 个地址 + NULL */
    struct in_addr  addrs[8];
    char            name[256];
} crn_hentbox;

static __thread int g_dns_key;

static struct hostent *WSAAPI det_gethostbyname(const char *name) {
    InterlockedIncrement(&g_hook_hits);
    /* NULL/空串的原语义是“本机主机名”，交给真实函数，别用 getaddrinfo 改写 */
    if (!crn_in_procer() || name == NULL || name[0] == '\0')
        return p_gethostbyname(name);

    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;      /* gethostbyname 只返回 IPv4 */
    hints.ai_socktype = SOCK_STREAM;  /* 每个地址取一条，避免按 socktype 重复 */
    hints.ai_flags    = AI_CANONNAME;

    int rv = det_getaddrinfo(name, NULL, &hints, &res);
    if (rv != 0 || res == NULL) {
        WSASetLastError(rv);          /* getaddrinfo 返回的即 WSA 错误码 */
        if (res) det_freeaddrinfo(res);
        return NULL;
    }

    crn_hentbox *box = crn_fiber_getspec(&g_dns_key);
    if (box == NULL) {
        box = crn_gc_malloc(sizeof(*box));
        if (box == NULL) { det_freeaddrinfo(res); return p_gethostbyname(name); }
        crn_fiber_setspec(&g_dns_key, box);
    }

    memset(box, 0, sizeof(*box));     /* 覆盖上一次结果，符合 gethostbyname 语义 */
    const char *canon = (res->ai_canonname != NULL && res->ai_canonname[0] != '\0')
                        ? res->ai_canonname : name;
    strncpy(box->name, canon, sizeof(box->name) - 1);
    box->he.h_name     = box->name;
    box->he.h_aliases  = box->aliases;          /* aliases[0] == NULL */
    box->he.h_addrtype = AF_INET;
    box->he.h_length   = (short)sizeof(struct in_addr);

    int n = 0;
    for (struct addrinfo *ai = res; ai != NULL && n < 8; ai = ai->ai_next) {
        if (ai->ai_family != AF_INET || ai->ai_addr == NULL) continue;
        /* 用 memcpy 从 sin_addr 的字节偏移读取：某些实现（如 wine）返回的
         * ai_addr 只有 2 字节对齐，直接按 struct sockaddr_in 成员访问会触发
         * 对齐检查。sin_addr 位于 family(2)+port(2)=4 字节处。 */
        memcpy(&box->addrs[n], (const char *)ai->ai_addr + 4, sizeof(struct in_addr));
        box->addr_list[n] = (char *)&box->addrs[n];
        n++;
    }
    det_freeaddrinfo(res);
    box->addr_list[n] = NULL;
    if (n == 0) { WSASetLastError(WSAHOST_NOT_FOUND); return NULL; }
    box->he.h_addr_list = box->addr_list;
    return &box->he;
}

/* gethostbyaddr 与 gethostbyname 共用同一份线程 TLS hostent（MSDN），
 * 同样落成每 fiber 私有缓冲。反向结果通常 1 条地址，但 AF_INET6 是 16
 * 字节，故地址按原始字节存（AF_INET=4 / AF_INET6=16），别名也一并拷贝。 */
typedef struct {
    struct hostent  he;
    char           *aliases[9];    /* 最多 8 个别名 + NULL */
    char           *addr_list[9];  /* 最多 8 个地址 + NULL */
    unsigned char   addrs[8][16];  /* 原始地址字节，兼容 AF_INET/AF_INET6 */
    char            name[256];
    char            aliasbuf[1024];
} crn_haddrbox;

static __thread int g_haddr_key;

static struct hostent *WSAAPI det_gethostbyaddr(const char *addr, int len, int type) {
    InterlockedIncrement(&g_hook_hits);
    struct hostent *h = p_gethostbyaddr(addr, len, type);
    if (!crn_in_procer() || h == NULL) return h;

    crn_haddrbox *box = crn_fiber_getspec(&g_haddr_key);
    if (box == NULL) {
        box = crn_gc_malloc(sizeof(*box));
        if (box == NULL) return h;  /* OOM 退化为线程 TLS（best-effort） */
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
            if (off + alen > sizeof(box->aliasbuf)) break;
            memcpy(box->aliasbuf + off, *pa, alen);
            box->aliases[na++] = box->aliasbuf + off;
            off += alen;
        }
    }
    box->aliases[na] = NULL;

    int n = 0;
    if (h->h_addr_list != NULL && h->h_length > 0) {
        size_t alen = (size_t)h->h_length;
        if (alen > sizeof(box->addrs[0])) alen = sizeof(box->addrs[0]);
        for (char **pa = h->h_addr_list; *pa != NULL && n < 8; pa++) {
            memcpy(box->addrs[n], *pa, alen);
            box->addr_list[n] = (char *)box->addrs[n];
            n++;
        }
    }
    box->addr_list[n] = NULL;

    box->he.h_name      = box->name;
    box->he.h_aliases   = box->aliases;
    box->he.h_addrtype  = h->h_addrtype;
    box->he.h_length    = h->h_length;
    box->he.h_addr_list = box->addr_list;
    return &box->he;
}

/* 下面几个都是“整调用透传”：它们的异步完成、句柄、释放契约都在系统侧
 * 闭环（GetAddrInfoW→FreeAddrInfoW、GetAddrInfoEx→overlapped/handle→
 * FreeAddrInfoEx、WSAAsyncGetHost*→window 消息 + WSACancelAsyncRequest），
 * 改写会破坏语义。这里只计数、原样调用真实函数。 */
static int WSAAPI det_GetAddrInfoW(PCWSTR node, PCWSTR service,
                                   const ADDRINFOW *hints, PADDRINFOW *res) {
    InterlockedIncrement(&g_hook_hits);
    return p_GetAddrInfoW(node, service, hints, res);
}

static int WSAAPI det_GetAddrInfoExA(PCSTR node, PCSTR service, DWORD namespace_,
                                     LPGUID nsp, const ADDRINFOEXA *hints,
                                     PADDRINFOEXA *res, PTIMEVAL timeout,
                                     LPOVERLAPPED ov,
                                     LPLOOKUPSERVICE_COMPLETION_ROUTINE cr,
                                     LPHANDLE handle) {
    InterlockedIncrement(&g_hook_hits);
    return p_GetAddrInfoExA(node, service, namespace_, nsp, hints, res,
                            timeout, ov, cr, handle);
}

static int WSAAPI det_GetAddrInfoExW(PCWSTR node, PCWSTR service, DWORD namespace_,
                                     LPGUID nsp, const ADDRINFOEXW *hints,
                                     PADDRINFOEXW *res, PTIMEVAL timeout,
                                     LPOVERLAPPED ov,
                                     LPLOOKUPSERVICE_COMPLETION_ROUTINE cr,
                                     LPHANDLE handle) {
    InterlockedIncrement(&g_hook_hits);
    return p_GetAddrInfoExW(node, service, namespace_, nsp, hints, res,
                            timeout, ov, cr, handle);
}

static HANDLE WSAAPI det_WSAAsyncGetHostByName(HWND hWnd, u_int wMsg,
                                               const char *name, char *buf, int buflen) {
    InterlockedIncrement(&g_hook_hits);
    return p_WSAAsyncGetHostByName(hWnd, wMsg, name, buf, buflen);
}

static HANDLE WSAAPI det_WSAAsyncGetHostByAddr(HWND hWnd, u_int wMsg,
                                               const char *addr, int len, int type,
                                               char *buf, int buflen) {
    InterlockedIncrement(&g_hook_hits);
    return p_WSAAsyncGetHostByAddr(hWnd, wMsg, addr, len, type, buf, buflen);
}

/* getnameinfo / GetNameInfoW：地址→名字格式化，结果写调用方缓冲，
 * 无共享 TLS 等跨 fiber 状态，与 Linux iohook.c 一致不做改写，纯透传只计数。 */
static int WSAAPI det_getnameinfo(const struct sockaddr *sa, socklen_t salen,
                                  char *host, DWORD hostlen,
                                  char *serv, DWORD servlen, int flags) {
    InterlockedIncrement(&g_hook_hits);
    return p_getnameinfo(sa, salen, host, hostlen, serv, servlen, flags);
}

static INT WSAAPI det_GetNameInfoW(const SOCKADDR *sa, socklen_t salen,
                                   PWCHAR node, DWORD nodelen,
                                   PWCHAR serv, DWORD servlen, INT flags) {
    InterlockedIncrement(&g_hook_hits);
    return p_GetNameInfoW(sa, salen, node, nodelen, serv, servlen, flags);
}

/* ------------------------------------------------------------- UCRT detours */

/* ------------------------------------------------------------------
 * CRT fd → SOCKET 映射：_open_osfhandle 出来的 fd 是 CRT 表里的序号，
 * 不再等于 SOCKET 低位；用它把 read/write/close 重新路由回 socket。
 * ------------------------------------------------------------------ */
typedef struct {
    int       fd;    /* -1 表示空槽 */
    uintptr_t sock;
} crn_fdent;

static crn_fdent g_crtfd[CRN_WS_MAX];
static volatile LONG g_fd_lock = 0;

static void fd_lock(void) {
    while (InterlockedCompareExchange(&g_fd_lock, 1, 0) != 0) { }
}
static void fd_unlock(void) {
    InterlockedExchange(&g_fd_lock, 0);
}

static void fdent_set(int fd, SOCKET s) {
    if (fd < 0 || s == INVALID_SOCKET) return;
    uintptr_t v = (uintptr_t)s;
    fd_lock();
    int empty = -1;
    for (int i = 0; i < CRN_WS_MAX; i++) {
        if (g_crtfd[i].fd == fd) { g_crtfd[i].sock = v; fd_unlock(); return; }
        if (g_crtfd[i].fd < 0 && empty < 0) empty = i;
    }
    if (empty >= 0) { g_crtfd[empty].fd = fd; g_crtfd[empty].sock = v; }
    fd_unlock();
}

static void fdent_clear(int fd) {
    fd_lock();
    for (int i = 0; i < CRN_WS_MAX; i++) {
        if (g_crtfd[i].fd == fd) { g_crtfd[i].fd = -1; g_crtfd[i].sock = 0; break; }
    }
    fd_unlock();
}

static SOCKET fdent_get(int fd) {
    SOCKET ret = INVALID_SOCKET;
    if (fd < 0) return ret;
    fd_lock();
    for (int i = 0; i < CRN_WS_MAX; i++) {
        if (g_crtfd[i].fd == fd) { ret = (SOCKET)g_crtfd[i].sock; break; }
    }
    fd_unlock();
    return ret;
}

static SOCKET ws_resolve_fd(int fd) {
    SOCKET s = fdent_get(fd);
    if (s == INVALID_SOCKET) s = ws_find_low((uint32_t)fd);
    return s;
}

static int __cdecl det__read(int fd, void *buf, unsigned int count) {
    InterlockedIncrement(&g_hook_hits);
    SOCKET s = ws_resolve_fd(fd);
    if (s != INVALID_SOCKET && p_recv) {
        int n = count > 0x7fffffffU ? 0x7fffffff : (int)count;
        return det_recv_impl(s, (char *)buf, n, 0);
    }
    return p__read(fd, buf, count);
}

static int __cdecl det__write(int fd, const void *buf, unsigned int count) {
    InterlockedIncrement(&g_hook_hits);
    SOCKET s = ws_resolve_fd(fd);
    if (s != INVALID_SOCKET && p_send) {
        int n = count > 0x7fffffffU ? 0x7fffffff : (int)count;
        return det_send_impl(s, (const char *)buf, n, 0);
    }
    return p__write(fd, buf, count);
}

static int __cdecl det__close(int fd) {
    InterlockedIncrement(&g_hook_hits);
    SOCKET s = fdent_get(fd);
    if (s != INVALID_SOCKET) {
        fdent_clear(fd);
        ws_remove(s);
        return p__close(fd);   /* CRT fd 拥有底层句柄，由 _close 回收槽位并关闭 */
    }
    s = ws_find_low((uint32_t)fd);
    if (s != INVALID_SOCKET && p_closesocket) { ws_remove(s); return p_closesocket(s); }
    return p__close(fd);
}

static int __cdecl det__open_osfhandle(intptr_t handle, int flags) {
    InterlockedIncrement(&g_hook_hits);
    int fd = p__open_osfhandle(handle, flags);
    if (fd < 0) return fd;
    SOCKET s = ws_find_low((uint32_t)(uintptr_t)handle);
    if (s != INVALID_SOCKET) fdent_set(fd, s);
    return fd;
}

static int __cdecl det__dup(int fd) {
    InterlockedIncrement(&g_hook_hits);
    int nfd = p__dup(fd);
    if (nfd < 0) return nfd;
    SOCKET s = ws_resolve_fd(fd);
    if (s != INVALID_SOCKET) fdent_set(nfd, s);
    return nfd;
}

static int __cdecl det__dup2(int fd, int fd2) {
    InterlockedIncrement(&g_hook_hits);
    SOCKET s = ws_resolve_fd(fd);
    SOCKET old2 = fdent_get(fd2);
    int rv = p__dup2(fd, fd2);
    if (rv < 0) return rv;
    if (old2 != INVALID_SOCKET && old2 != s) ws_remove(old2);
    fdent_clear(fd2);
    if (s != INVALID_SOCKET) fdent_set(fd2, s);
    return rv;
}

/* ---------------------------------------------------------------- 安装 hook */
static void crn_try_hook(const wchar_t *mod, const char *name, void *det, void **orig) {
    if (MH_CreateHookApi(mod, name, det, orig) == MH_OK)
        g_hooked_fncnt++;
    else
        g_hook_errs++;
}

static void crn_try_hook_crt(const char *name, void *det, void **orig) {
    MH_STATUS st = MH_CreateHookApi(L"ucrtbase.dll", name, det, orig);
    if (st != MH_OK) {
        if (GetModuleHandleW(L"msvcrt.dll") == NULL) LoadLibraryW(L"msvcrt.dll");
        st = MH_CreateHookApi(L"msvcrt.dll", name, det, orig);
    }
    if (st == MH_OK) g_hooked_fncnt++; else g_hook_errs++;
}

/* 显式安装入口：本次只编译，不在主流程调用。 */
void crn_win_hook_install(void) {
    if (InterlockedCompareExchange(&g_init_done, 1, 0) != 0) return;

    if (GetModuleHandleW(L"ws2_32.dll") == NULL) LoadLibraryW(L"ws2_32.dll");

    for (int i = 0; i < CRN_WS_MAX; i++) g_crtfd[i].fd = -1;

    if (MH_Initialize() != MH_OK) { g_hook_errs++; return; }

    crn_try_hook(L"ws2_32.dll", "socket",      (void *)det_socket,      (void **)&p_socket);
    crn_try_hook(L"ws2_32.dll", "connect",     (void *)det_connect,     (void **)&p_connect);
    crn_try_hook(L"ws2_32.dll", "accept",      (void *)det_accept,      (void **)&p_accept);
    crn_try_hook(L"ws2_32.dll", "WSAConnect",  (void *)det_wsaconnect,  (void **)&p_wsaconnect);
    crn_try_hook(L"ws2_32.dll", "WSAAccept",   (void *)det_wsaaccept,   (void **)&p_wsaaccept);
    crn_try_hook(L"ws2_32.dll", "recv",        (void *)det_recv,        (void **)&p_recv);
    crn_try_hook(L"ws2_32.dll", "send",        (void *)det_send,        (void **)&p_send);
    crn_try_hook(L"ws2_32.dll", "recvfrom",    (void *)det_recvfrom,    (void **)&p_recvfrom);
    crn_try_hook(L"ws2_32.dll", "sendto",      (void *)det_sendto,      (void **)&p_sendto);
    crn_try_hook(L"ws2_32.dll", "shutdown",    (void *)det_shutdown,    (void **)&p_shutdown);
    crn_try_hook(L"ws2_32.dll", "closesocket", (void *)det_closesocket, (void **)&p_closesocket);
    crn_try_hook(L"ws2_32.dll", "ioctlsocket", (void *)det_ioctlsocket, (void **)&p_ioctlsocket);
    crn_try_hook(L"ws2_32.dll", "select",      (void *)det_select,      (void **)&p_select);
    crn_try_hook(L"ws2_32.dll", "WSAPoll",     (void *)det_wsapoll,     (void **)&p_wsapoll);
    crn_try_hook(L"ws2_32.dll", "WSASocketA",  (void *)det_wsasocketa,  (void **)&p_wsasocketa);
    crn_try_hook(L"ws2_32.dll", "WSASocketW",  (void *)det_wsasocketw,  (void **)&p_wsasocketw);
    crn_try_hook(L"ws2_32.dll", "WSARecv",     (void *)det_wsarecv,     (void **)&p_wsarecv);
    crn_try_hook(L"ws2_32.dll", "WSASend",     (void *)det_wsasend,     (void **)&p_wsasend);
    crn_try_hook(L"ws2_32.dll", "WSARecvFrom", (void *)det_wsarecvfrom, (void **)&p_wsarecvfrom);
    crn_try_hook(L"ws2_32.dll", "WSASendTo",   (void *)det_wsasendto,   (void **)&p_wsasendto);
    crn_try_hook(L"ws2_32.dll", "WSASendMsg",  (void *)det_wsasendmsg,  (void **)&p_wsasendmsg);
    crn_try_hook(L"ws2_32.dll", "WSAEventSelect", (void *)det_wsaeventselect, (void **)&p_wsaeventselect);
    crn_try_hook(L"ws2_32.dll", "WSAAsyncSelect", (void *)det_wsaasyncselect, (void **)&p_wsaasyncselect);
    crn_try_hook(L"ws2_32.dll", "getaddrinfo",  (void *)det_getaddrinfo,  (void **)&p_getaddrinfo);
    crn_try_hook(L"ws2_32.dll", "freeaddrinfo", (void *)det_freeaddrinfo, (void **)&p_freeaddrinfo);
    crn_try_hook(L"ws2_32.dll", "gethostbyname", (void *)det_gethostbyname, (void **)&p_gethostbyname);
    crn_try_hook(L"ws2_32.dll", "gethostbyaddr", (void *)det_gethostbyaddr, (void **)&p_gethostbyaddr);
    crn_try_hook(L"ws2_32.dll", "GetAddrInfoW",  (void *)det_GetAddrInfoW,  (void **)&p_GetAddrInfoW);
    /* GetAddrInfoExA 并非所有 ws2_32 实现都按名导出（wine 只导出 W 版）。
     * 缺失时调用方本身也无法按名调用它，故“找不到”不算安装失败；真 Windows 有导出。 */
    if (GetProcAddress(GetModuleHandleW(L"ws2_32.dll"), "GetAddrInfoExA") != NULL)
        crn_try_hook(L"ws2_32.dll", "GetAddrInfoExA",(void *)det_GetAddrInfoExA,(void **)&p_GetAddrInfoExA);
    crn_try_hook(L"ws2_32.dll", "GetAddrInfoExW",(void *)det_GetAddrInfoExW,(void **)&p_GetAddrInfoExW);
    crn_try_hook(L"ws2_32.dll", "WSAAsyncGetHostByName", (void *)det_WSAAsyncGetHostByName, (void **)&p_WSAAsyncGetHostByName);
    crn_try_hook(L"ws2_32.dll", "WSAAsyncGetHostByAddr", (void *)det_WSAAsyncGetHostByAddr, (void **)&p_WSAAsyncGetHostByAddr);
    crn_try_hook(L"ws2_32.dll", "getnameinfo",  (void *)det_getnameinfo,  (void **)&p_getnameinfo);
    crn_try_hook(L"ws2_32.dll", "GetNameInfoW", (void *)det_GetNameInfoW, (void **)&p_GetNameInfoW);
    /* WSARecvMsg 不是 ws2_32 的导出：需 WSAIoctl(SIO_GET_EXTENSION_FUNCTION_POINTER,
     * WSAID_WSARECVMSG) 取函数指针，无法用 MH_CreateHookApi 安装，跳过。 */

    crn_try_hook(L"kernel32.dll", "Sleep",   (void *)det_sleep,   (void **)&p_sleep);
    crn_try_hook(L"kernel32.dll", "SleepEx", (void *)det_sleepex, (void **)&p_sleepex);

    crn_try_hook_crt("_read",  (void *)det__read,  (void **)&p__read);
    crn_try_hook_crt("_write", (void *)det__write, (void **)&p__write);
    crn_try_hook_crt("_close", (void *)det__close, (void **)&p__close);
    crn_try_hook_crt("_open_osfhandle", (void *)det__open_osfhandle, (void **)&p__open_osfhandle);
    crn_try_hook_crt("_dup",  (void *)det__dup,  (void **)&p__dup);
    crn_try_hook_crt("_dup2", (void *)det__dup2, (void **)&p__dup2);

    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) g_hook_errs++;
}

int crn_win_hook_ready(void) { return g_hooked_fncnt; }
int crn_win_hook_errs(void)  { return g_hook_errs; }
long crn_win_hook_hits(void) { return (long)InterlockedCompareExchange(&g_hook_hits, 0, 0); }

int crn_hooked_fncnt(void) { return g_hooked_fncnt; }
