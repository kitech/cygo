//! winprobe.zig — Windows 栈 grow/shrink/GC/溢出 探针（W1）。
//!
//! 独立于 main2.c / tests，用 `zig build -Dtarget=...-windows-gnu winprobe`
//! 交叉编译后由 wine 运行；不并入 Linux 测试链路。
//!
//! 用例由环境变量 WINPROBE_CASE 选择：
//!   grow      深层递归触发 guard grow，断言峰值栈 > 初始可用栈
//!   shrink    先 grow、浅层 park、再由另一个 fiber 触发 GC stop-world shrink；
//!             方向由 C 侧 stderr 的 "crn stack shrink" 日志佐证（runner grep），
//!             本进程只校验恢复后 canary/栈仍可用（最终结果）
//!   gc        park 的 fiber 栈上指针是唯一引用，GC_gcollect 后对象仍存活
//!   echo      fiber 内用 POSIX 名字 socket/connect/accept/read/write/close 做回环 echo
//!   multifd   fiber 内用 select / WSAPoll 同时等两个 socket（可读+可写），验证多 fd
//!   wsa       fiber 内用 WSASocketA/W + WSAConnect/WSAAccept + WSASend/WSARecv/WSASendTo/WSARecvFrom/WSASendMsg 回环
//!   sleep     fiber 内 usleep 期间进入 waiting，证明 Sleep 被 hook 成交替让出
//!   evselect  WSAEventSelect 隐式非阻塞后，同步 recv 立即返回 WSAEWOULDBLOCK
//!   crtfd     fiber 内 _open_osfhandle/_dup/_dup2 包装 socket，read/write/close 透明回环
//!   dns       gethostbyname 返回 fiber 私有 hostent（经同步 getaddrinfo）；getaddrinfo/freeaddrinfo 成对透传
//!   dnsrev    GetAddrInfoW/getnameinfo/GetNameInfoW 数字往返（透传）；gethostbyaddr 反向解析非 NULL 时校验 fiber 私有副本
//!   batchj    WSAConnectByNameA/W（旁路线程 yield）+ WSARecvEx/WSARecvMsg 收包 yield
//!   blockio   匿名管道 ReadFile/WriteFile/PeekNamedPipe/FlushFileBuffers + FindFirstFile
//!   overflow  越过最大栈，期望进程以 70 退出（Windows VEH -> ExitProcess(70)）
//!   缺省/all   依次跑 grow、shrink、gc，最后跑 overflow（成功即退出 70）
//!
//! 设计约束：不依赖 grow/shrink 次数；只看方向（grow 峰值 / shrink 日志）
//! 与最终结果（canary、GC 对象、退出码）。探针不打印 stub 假数据：任何
//! 校验失败都会让进程以非 0（非 70）退出。

const std = @import("std");
const builtin = @import("builtin");

comptime {
    if (builtin.os.tag != .windows)
        @compileError("winprobe.zig 是 Windows-only 探针；请用 -Dtarget=*-windows-gnu 构建");
}

// ===========================================================================
// opaque 句柄别名：风格对齐 zigsrc/corona_zig.zig 的 voidptr/coidptr，
// 并按 C 头里的 opaque typedef 一一对应。
// ===========================================================================
const voidptr = ?*anyopaque; // C: void*
const coidptr = ?*const anyopaque; // C: const void*

// corona.h: typedef struct corona corona;
const Corona = opaque {};
// hchan.h: typedef struct crn_scase crn_scase;
const CrnScase = opaque {};

// crn_fiber_info 是具体结构体（探针要读字段），必须保持 extern struct，
// 精确对齐 crnpub.h 的布局；不能做 opaque。
const FiberInfo = extern struct {
    version: c_int,
    id: c_int,
    mcid: c_int,
    state: c_int,
    pkreason: c_int,
    stksz: usize,
    used_stksz: usize,
};

// ===========================================================================
// C ABI：corona-c（与 crnpub.h / corona.h / t00_common.h 对齐）
// ===========================================================================
extern fn initHook() void;
extern fn crn_new() ?*Corona;
extern fn crn_init(nr: ?*Corona) void;
extern fn crn_wait_init_done(nr: ?*Corona) void;
extern fn crn_goid() c_int;
extern fn crn_post(cb: *const fn (voidptr) callconv(.c) void, arg: voidptr) c_int;
extern fn crn_post_sized(cb: *const fn (voidptr) callconv(.c) void, arg: voidptr, stksz: usize) c_int;
extern fn crn_get_fibers(out: ?[*]FiberInfo, cap: c_int) c_int;

// hchan API 在 t00_common.h 里由测试自行 extern；探针同样手写声明。
// crn_hchan 是具体结构体，这里只当不透明指针传递。
extern fn crn_hchan_new(cap: c_int) voidptr;
extern fn crn_hchan_send(hc: voidptr, data: voidptr) c_int;
extern fn crn_hchan_recv(hc: voidptr, pdata: *voidptr) c_int;
extern fn crn_hchan_close(hc: voidptr) c_int;

// BDWGC
extern fn GC_gcollect() void;
extern fn GC_malloc(n: usize) voidptr;

// kernel32（Windows-only；std 0.17 未暴露 Sleep/GetTickCount64）
extern "kernel32" fn Sleep(ms: u32) callconv(.winapi) void;
extern "kernel32" fn GetTickCount64() callconv(.winapi) u64;

// ws2_32（echo 用例）：SOCKET 用 usize，x86/x64 通用
extern "ws2_32" fn socket(af: c_int, typ: c_int, protocol: c_int) callconv(.winapi) usize;
extern "ws2_32" fn bind(s: usize, name: *const SockAddrIn, namelen: c_int) callconv(.winapi) c_int;
extern "ws2_32" fn listen(s: usize, backlog: c_int) callconv(.winapi) c_int;
extern "ws2_32" fn getsockname(s: usize, name: *SockAddrIn, namelen: *c_int) callconv(.winapi) c_int;
extern "ws2_32" fn connect(s: usize, name: *const SockAddrIn, namelen: c_int) callconv(.winapi) c_int;
extern "ws2_32" fn accept(s: usize, name: ?*SockAddrIn, namelen: ?*c_int) callconv(.winapi) usize;
extern "ws2_32" fn sendto(s: usize, buf: ?*const anyopaque, len: c_int, flags: c_int,
    to: *const SockAddrIn, tolen: c_int) callconv(.winapi) c_int;
extern "ws2_32" fn recvfrom(s: usize, buf: ?*anyopaque, len: c_int, flags: c_int,
    from: ?*SockAddrIn, fromlen: ?*c_int) callconv(.winapi) c_int;
extern "ws2_32" fn closesocket(s: usize) callconv(.winapi) c_int;
// select / WSAPoll 多 fd（multifd 用例）
extern "ws2_32" fn select(nfds: c_int, readfds: ?*FdSet, writefds: ?*FdSet,
    exceptfds: ?*FdSet, timeout: ?*const TimeVal) callconv(.winapi) c_int;
extern "ws2_32" fn WSAPoll(fds: [*]WSAPollFd, nfds: c_ulong, timeout: c_int) callconv(.winapi) c_int;

// WSA 同步收发 / WSAConnect / WSAAccept（wsa 用例）
extern "ws2_32" fn WSASocketA(af: c_int, typ: c_int, protocol: c_int,
    lpProtocolInfo: ?*anyopaque, g: c_uint, flags: c_ulong) callconv(.winapi) usize;
extern "ws2_32" fn WSASocketW(af: c_int, typ: c_int, protocol: c_int,
    lpProtocolInfo: ?*anyopaque, g: c_uint, flags: c_ulong) callconv(.winapi) usize;
extern "ws2_32" fn WSAConnect(s: usize, name: *const SockAddrIn, namelen: c_int,
    callerData: ?*anyopaque, calleeData: ?*anyopaque, sqos: ?*anyopaque, gqos: ?*anyopaque) callconv(.winapi) c_int;
extern "ws2_32" fn WSAAccept(s: usize, addr: ?*SockAddrIn, addrlen: ?*c_int,
    lpfnCondition: ?*anyopaque, dwCallbackData: usize) callconv(.winapi) usize;
extern "ws2_32" fn WSARecv(s: usize, bufs: [*]WSABUF, nbufs: c_ulong,
    nread: *c_ulong, flags: *c_ulong, ov: ?*anyopaque,
    cr: ?*anyopaque) callconv(.winapi) c_int;
extern "ws2_32" fn WSASend(s: usize, bufs: [*]WSABUF, nbufs: c_ulong,
    nsent: *c_ulong, flags: c_ulong, ov: ?*anyopaque,
    cr: ?*anyopaque) callconv(.winapi) c_int;
extern "ws2_32" fn WSARecvFrom(s: usize, bufs: [*]WSABUF, nbufs: c_ulong,
    nread: *c_ulong, flags: *c_ulong, from: ?*SockAddrIn, fromlen: *c_int,
    ov: ?*anyopaque, cr: ?*anyopaque) callconv(.winapi) c_int;
extern "ws2_32" fn WSASendTo(s: usize, bufs: [*]WSABUF, nbufs: c_ulong,
    nsent: *c_ulong, flags: c_ulong, to: *const SockAddrIn, tolen: c_int,
    ov: ?*anyopaque, cr: ?*anyopaque) callconv(.winapi) c_int;
extern "ws2_32" fn WSASendMsg(s: usize, msg: *WSAMSG, flags: c_ulong,
    nsent: *c_ulong, ov: ?*anyopaque, cr: ?*anyopaque) callconv(.winapi) c_int;

// Batch J：ByName/ByList + WSARecvEx + WSAIoctl 取 WSARecvMsg
extern "ws2_32" fn WSAConnectByNameA(s: usize, node: [*:0]const u8, svc: [*:0]const u8,
    llen: *c_ulong, laddr: ?*SockAddrIn, rlen: *c_ulong, raddr: ?*SockAddrIn,
    tv: ?*const TimeVal, reserved: ?*anyopaque) callconv(.winapi) c_int;
extern "ws2_32" fn WSAConnectByNameW(s: usize, node: [*:0]const u16, svc: [*:0]const u16,
    llen: *c_ulong, laddr: ?*SockAddrIn, rlen: *c_ulong, raddr: ?*SockAddrIn,
    tv: ?*const TimeVal, reserved: ?*anyopaque) callconv(.winapi) c_int;
extern "ws2_32" fn WSAIoctl(s: usize, code: c_ulong, inbuf: ?*const anyopaque, inlen: c_ulong,
    outbuf: ?*anyopaque, outlen: c_ulong, bytes: ?*c_ulong,
    ov: ?*anyopaque, cr: ?*anyopaque) callconv(.winapi) c_int;
extern "mswsock" fn WSARecvEx(s: usize, buf: ?*anyopaque, len: c_int, flags: *c_int) callconv(.winapi) c_int;
extern "ws2_32" fn send(s: usize, buf: ?*const anyopaque, len: c_int, flags: c_int) callconv(.winapi) c_int;
extern "ws2_32" fn ioctlsocket(s: usize, cmd: c_long, argp: *c_ulong) callconv(.winapi) c_int;
extern "kernel32" fn GetModuleHandleW(name: [*:0]const u16) callconv(.winapi) ?*anyopaque;
extern "kernel32" fn GetProcAddress(h: ?*anyopaque, name: [*:0]const u8) callconv(.winapi) ?*anyopaque;

// Win32 阻塞句柄（blockio 用例）
extern "kernel32" fn CreatePipe(read: *usize, write: *usize, sa: ?*anyopaque, size: u32) callconv(.winapi) c_int;
extern "kernel32" fn ReadFile(h: usize, buf: ?*anyopaque, n: u32, done: ?*u32, ov: ?*anyopaque) callconv(.winapi) c_int;
extern "kernel32" fn WriteFile(h: usize, buf: ?*const anyopaque, n: u32, done: ?*u32, ov: ?*anyopaque) callconv(.winapi) c_int;
extern "kernel32" fn PeekNamedPipe(h: usize, buf: ?*anyopaque, n: u32, read: ?*u32,
    avail: ?*u32, left: ?*u32) callconv(.winapi) c_int;
extern "kernel32" fn FlushFileBuffers(h: usize) callconv(.winapi) c_int;
extern "kernel32" fn CreateFileA(name: [*:0]const u8, access: u32, share: u32, sa: ?*anyopaque,
    disp: u32, flags: u32, tmpl: ?*anyopaque) callconv(.winapi) usize;
extern "kernel32" fn DeleteFileA(name: [*:0]const u8) callconv(.winapi) c_int;
extern "kernel32" fn CloseHandle(h: usize) callconv(.winapi) c_int;
extern "kernel32" fn FindFirstFileA(pattern: [*:0]const u8, data: *FindData) callconv(.winapi) usize;
extern "kernel32" fn FindClose(h: usize) callconv(.winapi) c_int;

// Sleep 让出（sleep 用例）/ WSAEventSelect（evselect 用例）
extern "c" fn usleep(us: c_uint) c_int;
extern "ws2_32" fn recv(s: usize, buf: ?*anyopaque, len: c_int, flags: c_int) callconv(.winapi) c_int;
extern "ws2_32" fn WSAGetLastError() callconv(.winapi) c_int;
extern "ws2_32" fn WSAEventSelect(s: usize, hEvent: ?*anyopaque, events: c_long) callconv(.winapi) c_int;
extern "ws2_32" fn WSACreateEvent() callconv(.winapi) ?*anyopaque;
extern "ws2_32" fn WSACloseEvent(hEvent: ?*anyopaque) callconv(.winapi) c_int;

// DNS（dns 用例）：三个入口均被 iohook_win.c hook；
// getaddrinfo/freeaddrinfo 同步透传（系统分配、系统释放）
extern "ws2_32" fn gethostbyname(name: [*:0]const u8) callconv(.winapi) ?*HostEnt;
extern "ws2_32" fn getaddrinfo(node: ?[*:0]const u8, service: ?[*:0]const u8,
    hints: ?*const AddrInfo, res: *?*AddrInfo) callconv(.winapi) c_int;
extern "ws2_32" fn freeaddrinfo(res: ?*AddrInfo) callconv(.winapi) void;

// DNS 反向/宽字符（dnsrev 用例）
extern "ws2_32" fn gethostbyaddr(addr: [*]const u8, len: c_int, typ: c_int) callconv(.winapi) ?*HostEnt;
extern "ws2_32" fn GetAddrInfoW(node: ?[*:0]const u16, service: ?[*:0]const u16,
    hints: ?*const AddrInfoW, res: *?*AddrInfoW) callconv(.winapi) c_int;
extern "ws2_32" fn FreeAddrInfoW(res: ?*AddrInfoW) callconv(.winapi) void;

// getnameinfo / GetNameInfoW（dnsrev 用例）：纯透传，结果写调用方缓冲
extern "ws2_32" fn getnameinfo(sa: *const SockAddrIn, salen: c_int,
    host: ?[*]u8, hostlen: c_ulong, serv: ?[*]u8, servlen: c_ulong, flags: c_int) callconv(.winapi) c_int;
extern "ws2_32" fn GetNameInfoW(sa: *const SockAddrIn, salen: c_int,
    node: ?[*]u16, nodelen: c_ulong, serv: ?[*]u16, servlen: c_ulong, flags: c_int) callconv(.winapi) c_int;

// POSIX 名字：mingw 里 read/write/close 链接到 UCRT 的 _read/_write/_close，
// 由 iohook_win.c 的进程内 hook 截获。
extern "c" fn read(fd: c_int, buf: ?*anyopaque, count: c_uint) c_int;
extern "c" fn write(fd: c_int, buf: ?*const anyopaque, count: c_uint) c_int;
extern "c" fn close(fd: c_int) c_int;
extern "c" fn _open_osfhandle(handle: isize, flags: c_int) c_int;
extern "c" fn _dup(fd: c_int) c_int;
extern "c" fn _dup2(fd: c_int, fd2: c_int) c_int;

extern fn crn_win_hook_ready() c_int;
extern fn crn_win_hook_errs() c_int;
extern fn crn_win_hook_hits() c_long;

// ===========================================================================
// 常量 / 全局同步
// ===========================================================================
const GROW_STK: usize = 64 * 1024; // grow/shrink 用例的初始可用栈
const OVF_STK: usize = 64 * 1024; // overflow 用例的初始可用栈
const GROW_DEPTH: u32 = 320; // 约 350K 帧，足以从 64K 触发多次 grow
const CANARY_LEN: usize = 64;

const STAGE_IDLE: u32 = 0;
const STAGE_READY: u32 = 1;
const STAGE_DONE: u32 = 2;

// fiber state: 0 nostack / 1 runnable / 2 executing / 3 waiting / 4 finished
const STATE_WAITING: c_int = 3;

const E_RESULT: u32 = 1;
const E_CANARY: u32 = 2;
const E_GC: u32 = 3;
const E_ECHO: u32 = 4;
const E_MULTIFD: u32 = 5;
const E_WSA: u32 = 6;
const E_SLEEP: u32 = 7;
const E_EVSELECT: u32 = 8;
const E_CRTFD: u32 = 9;
const E_DNS: u32 = 10;
const E_DNSREV: u32 = 11;
const E_BATCHJ: u32 = 12;
const E_BLOCKIO: u32 = 13;

const SNAP_CAP: usize = 64;

// echo 用例：winsock 常量 + sockaddr_in（Windows 16 字节）
const AF_INET: c_int = 2;
const SOCK_STREAM: c_int = 1;
const SOCK_DGRAM: c_int = 2;
const IPPROTO_TCP: c_int = 6;
const IPPROTO_UDP: c_int = 17;
const WSAEWOULDBLOCK: c_int = 10035;
const FD_READ: c_long = 0x01;
const INVALID_SOCKET: usize = ~@as(usize, 0);
const AI_NUMERICHOST: c_int = 0x0004;
const NI_MAXHOST: usize = 1025;
const NI_NUMERICHOST: c_int = 0x02;
const WSA_FLAG_OVERLAPPED: c_ulong = 0x01;
const FIONBIO: c_long = @bitCast(@as(u32, 0x8004667e));
const SIO_GET_EXTENSION_FUNCTION_POINTER: c_ulong = 0xC0000000 | 0x08000000 | 6;
const INVALID_HANDLE_VALUE: usize = ~@as(usize, 0);
const GENERIC_WRITE: u32 = 0x40000000;
const CREATE_ALWAYS: u32 = 2;
const FILE_ATTRIBUTE_NORMAL: u32 = 0x80;

// UCRT _open_osfhandle flags（<fcntl.h>）
const O_RDWR: c_int = 0x0002;
const O_BINARY: c_int = 0x8000;

const SockAddrIn = extern struct {
    family: u16,
    port: u16,
    addr: u32,
    zero: [8]u8,
};

const HostEnt = extern struct {
    h_name: ?[*:0]u8,
    h_aliases: ?[*]?[*:0]u8,
    h_addrtype: c_short,
    h_length: c_short,
    h_addr_list: ?[*]?[*]u8,
};

const AddrInfo = extern struct {
    ai_flags: c_int,
    ai_family: c_int,
    ai_socktype: c_int,
    ai_protocol: c_int,
    ai_addrlen: usize,
    ai_canonname: ?[*:0]u8,
    ai_addr: ?*anyopaque,
    ai_next: ?*AddrInfo,
};

const AddrInfoW = extern struct {
    ai_flags: c_int,
    ai_family: c_int,
    ai_socktype: c_int,
    ai_protocol: c_int,
    ai_addrlen: usize,
    ai_canonname: ?[*:0]u16,
    ai_addr: ?*anyopaque,
    ai_next: ?*AddrInfoW,
};

const Guid = extern struct {
    data1: u32,
    data2: u16,
    data3: u16,
    data4: [8]u8,
};
const WSAID_WSARECVMSG = Guid{
    .data1 = 0xf689d7c8,
    .data2 = 0x6f1f,
    .data3 = 0x436b,
    .data4 = [8]u8{ 0x8a, 0x53, 0xe5, 0x4f, 0xe3, 0x51, 0xc3, 0x22 },
};
const SocketAddress = extern struct {
    lpSockaddr: ?*anyopaque,
    iSockaddrLength: c_int,
};
const SocketAddressList = extern struct {
    iAddressCount: c_int,
    Address: [1]SocketAddress,
};
const WSARecvMsgFn = *const fn (usize, *WSAMSG, *c_ulong, ?*anyopaque, ?*anyopaque) callconv(.winapi) c_int;

const FindData = extern struct {
    dwFileAttributes: u32,
    ftCreationTime: [2]u32,
    ftLastAccessTime: [2]u32,
    ftLastWriteTime: [2]u32,
    nFileSizeHigh: u32,
    nFileSizeLow: u32,
    dwReserved0: u32,
    dwReserved1: u32,
    cFileName: [260]u8,
    cAlternateFileName: [14]u8,
};

const SA_LEN: c_int = @intCast(@sizeOf(SockAddrIn));

fn sockToFd(s: usize) c_int {
    return @bitCast(@as(u32, @truncate(s)));
}

// Windows fd_set / timeval / WSAPOLLFD（FD_SETSIZE=64，SOCKET=UINT_PTR）
const FD_SETSIZE = 64;
const FdSet = extern struct {
    fd_count: c_uint,
    fd_array: [FD_SETSIZE]usize,
};
const TimeVal = extern struct {
    sec: c_long,
    usec: c_long,
};
const WSAPollFd = extern struct {
    fd: usize,
    events: c_short,
    revents: c_short,
};
const POLLIN: c_short = 0x0100;
const POLLOUT: c_short = 0x0010;

// WSABUF / WSAMSG（WSA 同步收发）
const WSABUF = extern struct {
    len: c_ulong,
    buf: ?[*]u8,
};
const WSAMSG = extern struct {
    name: ?*SockAddrIn,
    namelen: c_int,
    lpBuffers: [*]WSABUF,
    dwBufferCount: c_ulong,
    Control: WSABUF,
    dwFlags: c_ulong,
};

var g_stage = std.atomic.Value(u32).init(STAGE_IDLE);
var g_gc_done = std.atomic.Value(u32).init(0);
var g_status = std.atomic.Value(u32).init(0);
var g_release: voidptr = null;
var g_sleep_done = std.atomic.Value(u32).init(0);
var g_delay_sock: usize = INVALID_SOCKET;
var g_delay_ms: u32 = 0;
var g_delay_done = std.atomic.Value(u32).init(0);
var g_pipe_wr: usize = 0;
var g_bj_step = std.atomic.Value(u32).init(0);

fn delayedSend(_: voidptr) callconv(.c) void {
    Sleep(g_delay_ms);
    var msg: [5]u8 = .{ 'd', 'e', 'l', 'a', 'y' };
    _ = send(g_delay_sock, @ptrCast(&msg), 5, 0);
    g_delay_done.store(1, .release);
}

fn pipeWriter(_: voidptr) callconv(.c) void {
    Sleep(g_delay_ms);
    var msg: [5]u8 = .{ 'p', 'i', 'p', 'e', '!' };
    var n: u32 = 0;
    _ = WriteFile(g_pipe_wr, @ptrCast(&msg), 5, &n, null);
}

// ===========================================================================
// 小工具（只在 main 线程调用）
// ===========================================================================
fn nowMs() u64 {
    return GetTickCount64();
}

fn die(comptime fmt: []const u8, args: anytype) noreturn {
    std.debug.print("WINPROBE FAIL: " ++ fmt ++ "\n", args);
    std.process.exit(1);
}

fn spinUntil(flag: *std.atomic.Value(u32), want: u32, timeout_ms: u64) bool {
    const start = nowMs();
    var spins: u32 = 0;
    while (true) {
        if (flag.load(.acquire) == want) return true;
        if (nowMs() -% start > timeout_ms) return false;
        spins +%= 1;
        if ((spins & 0xFFF) == 0) {
            Sleep(1); // 让出 CPU，别把 machine 线程饿死
        } else {
            std.atomic.spinLoopHint();
        }
    }
}

// ===========================================================================
// fiber 侧：只写原子量/通道，不打印（避免在 fiber 上下文里阻塞 io 锁）
// ===========================================================================
fn setStatus(code: u32) void {
    _ = g_status.fetchAdd(code, .acq_rel);
}

fn fillCanary(buf: *[CANARY_LEN]u8, seed: u8) void {
    var i: usize = 0;
    while (i < buf.len) : (i += 1) {
        buf[i] = seed ^ @as(u8, @truncate(i *% 37));
    }
}

fn canaryOk(buf: *const [CANARY_LEN]u8, seed: u8) bool {
    var i: usize = 0;
    while (i < buf.len) : (i += 1) {
        if (buf[i] != (seed ^ @as(u8, @truncate(i *% 37)))) return false;
    }
    return true;
}

// 每帧 1KB；用栈地址派生内容，避免被优化掉，确保真的消耗栈。
noinline fn deep(n: u32, seed: u64) u64 {
    var buf: [1024]u8 = undefined;
    const a: u64 = @intCast(@intFromPtr(&buf));
    var i: usize = 0;
    while (i < buf.len) : (i += 1) {
        const iv: u64 = @intCast(i);
        buf[i] = @truncate(a ^ seed ^ (@as(u64, n) *% 131) ^ iv);
    }
    std.mem.doNotOptimizeAway(&buf);
    if (n == 0) {
        var s: u64 = seed;
        for (buf) |b| s = s *% 131 +% b;
        return s;
    }
    const child = @call(.never_tail, deep, .{ n - 1, seed *% 6364136223846793005 +% 1 });
    var s: u64 = child ^ a;
    for (buf) |b| s = s *% 131 +% b;
    return s;
}

fn park() void {
    // 先置 READY，再阻塞到通道；main 会等 state==waiting 才继续，
    // 所以不会在 fiber 尚未真正 park 时触发 shrink GC。
    g_stage.store(STAGE_READY, .release);
    var v: voidptr = null;
    _ = crn_hchan_recv(g_release, &v);
}

fn workerGrow(_: voidptr) callconv(.c) void {
    var canary: [CANARY_LEN]u8 = undefined;
    fillCanary(&canary, 0x3c);
    const r = deep(GROW_DEPTH, 0xA5A5_1234);
    std.mem.doNotOptimizeAway(r);
    park();
    if (!canaryOk(&canary, 0x3c)) setStatus(E_CANARY);
    g_stage.store(STAGE_DONE, .release);
}

fn workerShrink(_: voidptr) callconv(.c) void {
    var canary: [CANARY_LEN]u8 = undefined;
    fillCanary(&canary, 0x77);
    const r = deep(GROW_DEPTH, 0x1357_9BDF);
    std.mem.doNotOptimizeAway(r);

    // deep 已返回：此刻是本 fiber 的浅层帧；GC stop-world 会据此 shrink。
    park();

    if (!canaryOk(&canary, 0x77)) setStatus(E_CANARY);
    // shrink 之后栈仍应可用：再做一次较浅的递归，canary 保持完好。
    const r2 = deep(32, 0x2468_ACE0);
    std.mem.doNotOptimizeAway(r2);
    if (!canaryOk(&canary, 0x77)) setStatus(E_CANARY);
    g_stage.store(STAGE_DONE, .release);
}

fn workerGc(_: voidptr) callconv(.c) void {
    // 指针只放在本 fiber 栈上的 address-taken volatile slot 里；
    // 不落任何全局/静态根，否则测不到“parked fiber 栈是否被扫描”。
    var slot: voidptr = null;
    const vp: *volatile voidptr = &slot;

    const raw = GC_malloc(64);
    if (raw == null) {
        setStatus(E_GC);
        park();
        g_stage.store(STAGE_DONE, .release);
        return;
    }
    vp.* = raw;
    const p: [*]u8 = @ptrCast(raw.?);
    var i: usize = 0;
    while (i < 64) : (i += 1) p[i] = 0xA5;
    std.mem.doNotOptimizeAway(&slot);

    park();

    const cur = vp.*;
    if (cur == null) {
        setStatus(E_GC);
    } else {
        const q: [*]const u8 = @ptrCast(cur.?);
        if (q[0] != 0xA5 or q[63] != 0xA5) setStatus(E_GC);
    }
    g_stage.store(STAGE_DONE, .release);
}

noinline fn overflowRec(n: u64) void {
    var buf: [1024]u8 = undefined;
    buf[0] = @truncate(n);
    std.mem.doNotOptimizeAway(&buf);
    @call(.never_tail, overflowRec, .{n +% 1});
}

fn workerOverflow(_: voidptr) callconv(.c) void {
    overflowRec(0); // 正常永远不返回：VEH 判定真溢出 -> ExitProcess(70)
    // 若能返回，说明溢出没被识别；让 main 以非 70 失败。
    g_stage.store(STAGE_DONE, .release);
}

fn workerEcho(_: voidptr) callconv(.c) void {
    var rc: u32 = 0;
    defer {
        if (rc != 0) setStatus(rc);
        g_stage.store(STAGE_DONE, .release);
    }

    const listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) { rc = E_ECHO; return; }
    defer _ = closesocket(listener);

    var sa: SockAddrIn = std.mem.zeroes(SockAddrIn);
    sa.family = @intCast(AF_INET);
    sa.addr = 0x0100007F; // 127.0.0.1
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_ECHO; return; }
    if (listen(listener, 1) != 0) { rc = E_ECHO; return; }

    var slen: c_int = SA_LEN;
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_ECHO; return; }

    const client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET) { rc = E_ECHO; return; }
    defer _ = close(sockToFd(client));

    if (connect(client, &sa, SA_LEN) != 0) { rc = E_ECHO; return; }

    const accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_ECHO; return; }
    defer _ = close(sockToFd(accepted));

    var out: [5]u8 = .{ 'h', 'e', 'l', 'l', 'o' };
    if (write(sockToFd(client), @ptrCast(&out), 5) != 5) { rc = E_ECHO; return; }

    var buf: [5]u8 = undefined;
    var got: usize = 0;
    while (got < 5) {
        const p: *anyopaque = @ptrCast(&buf[got]);
        const r = read(sockToFd(accepted), p, @intCast(5 - got));
        if (r <= 0) { rc = E_ECHO; return; }
        got += @intCast(r);
    }
    if (!std.mem.eql(u8, buf[0..], out[0..])) { rc = E_ECHO; return; }

    // UDP：sendto/recvfrom 走同一套 SOCKET 集合
    const usrv = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (usrv == INVALID_SOCKET) { rc = E_ECHO; return; }
    defer _ = closesocket(usrv);
    var usa: SockAddrIn = std.mem.zeroes(SockAddrIn);
    usa.family = @intCast(AF_INET);
    usa.addr = 0x0100007F;
    if (bind(usrv, &usa, SA_LEN) != 0) { rc = E_ECHO; return; }
    var ulen: c_int = SA_LEN;
    if (getsockname(usrv, &usa, &ulen) != 0) { rc = E_ECHO; return; }
    const ucli = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (ucli == INVALID_SOCKET) { rc = E_ECHO; return; }
    defer _ = closesocket(ucli);
    var udp_out: [5]u8 = .{ 'w', 'o', 'r', 'l', 'd' };
    if (sendto(ucli, @ptrCast(&udp_out), 5, 0, &usa, SA_LEN) != 5) { rc = E_ECHO; return; }
    var udp_buf: [5]u8 = undefined;
    var from: SockAddrIn = undefined;
    var flen: c_int = SA_LEN;
    if (recvfrom(usrv, @ptrCast(&udp_buf), 5, 0, &from, &flen) != 5) { rc = E_ECHO; return; }
    if (!std.mem.eql(u8, udp_buf[0..], udp_out[0..])) { rc = E_ECHO; return; }
}

fn workerMultiFd(_: voidptr) callconv(.c) void {
    var rc: u32 = 0;
    defer {
        if (rc != 0) setStatus(rc);
        g_stage.store(STAGE_DONE, .release);
    }

    const listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) { rc = E_MULTIFD; return; }
    defer _ = closesocket(listener);
    var sa: SockAddrIn = std.mem.zeroes(SockAddrIn);
    sa.family = @intCast(AF_INET);
    sa.addr = 0x0100007F;
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_MULTIFD; return; }
    if (listen(listener, 1) != 0) { rc = E_MULTIFD; return; }
    var slen: c_int = SA_LEN;
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_MULTIFD; return; }

    const client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET) { rc = E_MULTIFD; return; }
    defer _ = close(sockToFd(client));
    if (connect(client, &sa, SA_LEN) != 0) { rc = E_MULTIFD; return; }
    const accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_MULTIFD; return; }
    defer _ = close(sockToFd(accepted));

    // (1) 空 accepted 上 select 150ms：应真正挂起等超时，返回 0。
    var rfds: FdSet = std.mem.zeroes(FdSet);
    rfds.fd_count = 1;
    rfds.fd_array[0] = accepted;
    var tv: TimeVal = .{ .sec = 0, .usec = 150000 };
    const t0 = nowMs();
    const n0 = select(0, &rfds, null, null, &tv);
    const dt = nowMs() -% t0;
    if (n0 != 0) { rc = E_MULTIFD; return; }
    if (dt < 100 or dt > 5000) { rc = E_MULTIFD; return; }

    // (2) 写 hello 后，一次 select 同时等 accepted 可读 + client 可写 → 返回 2。
    var out: [5]u8 = .{ 'h', 'e', 'l', 'l', 'o' };
    if (write(sockToFd(client), @ptrCast(&out), 5) != 5) { rc = E_MULTIFD; return; }
    var r2: FdSet = std.mem.zeroes(FdSet);
    r2.fd_count = 1;
    r2.fd_array[0] = accepted;
    var w2: FdSet = std.mem.zeroes(FdSet);
    w2.fd_count = 1;
    w2.fd_array[0] = client;
    var tv2: TimeVal = .{ .sec = 5, .usec = 0 };
    const n1 = select(0, &r2, &w2, null, &tv2);
    if (n1 != 2) { rc = E_MULTIFD; return; }

    // (3) WSAPoll 两个 fd：accepted POLLIN + client POLLOUT → 返回 2。
    var pf: [2]WSAPollFd = .{
        .{ .fd = accepted, .events = POLLIN, .revents = 0 },
        .{ .fd = client, .events = POLLOUT, .revents = 0 },
    };
    if (WSAPoll(&pf, 2, 5000) != 2) { rc = E_MULTIFD; return; }

    // (4) 读回 hello（数据到这一步仍未被消费）。
    var buf: [5]u8 = undefined;
    var got: usize = 0;
    while (got < 5) {
        const p: *anyopaque = @ptrCast(&buf[got]);
        const r = read(sockToFd(accepted), p, @intCast(5 - got));
        if (r <= 0) { rc = E_MULTIFD; return; }
        got += @intCast(r);
    }
    if (!std.mem.eql(u8, buf[0..], out[0..])) { rc = E_MULTIFD; return; }
}

fn workerWsa(_: voidptr) callconv(.c) void {
    var rc: u32 = 0;
    defer {
        if (rc != 0) setStatus(rc);
        g_stage.store(STAGE_DONE, .release);
    }

    // TCP：监听用 WSASocketA，客户端用 WSASocketW（两者都应登记进 SOCKET 集合）。
    const listener = WSASocketA(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, 0);
    if (listener == INVALID_SOCKET) { rc = E_WSA; return; }
    defer _ = closesocket(listener);
    var sa: SockAddrIn = std.mem.zeroes(SockAddrIn);
    sa.family = @intCast(AF_INET);
    sa.addr = 0x0100007F;
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_WSA; return; }
    if (listen(listener, 1) != 0) { rc = E_WSA; return; }
    var slen: c_int = SA_LEN;
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_WSA; return; }

    const client = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, 0);
    if (client == INVALID_SOCKET) { rc = E_WSA; return; }
    defer _ = closesocket(client);
    if (connect(client, &sa, SA_LEN) != 0) { rc = E_WSA; return; }
    const accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_WSA; return; }
    defer _ = closesocket(accepted);

    // WSASend / WSARecv（同步、非 overlapped）
    var out: [5]u8 = .{ 'h', 'e', 'l', 'l', 'o' };
    var sbuf = [1]WSABUF{.{ .len = 5, .buf = @ptrCast(&out) }};
    var nsent: c_ulong = 0;
    if (WSASend(client, &sbuf, 1, &nsent, 0, null, null) != 0) { rc = E_WSA; return; }
    if (nsent != 5) { rc = E_WSA; return; }

    var in: [5]u8 = undefined;
    var got: usize = 0;
    while (got < 5) {
        var rbuf = [1]WSABUF{.{ .len = @intCast(5 - got), .buf = @ptrCast(&in[got]) }};
        var nread: c_ulong = 0;
        var rflags: c_ulong = 0;
        if (WSARecv(accepted, &rbuf, 1, &nread, &rflags, null, null) != 0) { rc = E_WSA; return; }
        if (nread == 0) { rc = E_WSA; return; }
        got += @intCast(nread);
    }
    if (!std.mem.eql(u8, in[0..], out[0..])) { rc = E_WSA; return; }

    // WSAConnect / WSAAccept（同步；QoS 与条件回调全空）
    const client2 = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, 0);
    if (client2 == INVALID_SOCKET) { rc = E_WSA; return; }
    defer _ = closesocket(client2);
    if (WSAConnect(client2, &sa, SA_LEN, null, null, null, null) != 0) { rc = E_WSA; return; }
    const accepted2 = WSAAccept(listener, null, null, null, 0);
    if (accepted2 == INVALID_SOCKET) { rc = E_WSA; return; }
    defer _ = closesocket(accepted2);

    var out2: [5]u8 = .{ 'w', 's', 'a', 'c', 'p' };
    var sbuf2 = [1]WSABUF{.{ .len = 5, .buf = @ptrCast(&out2) }};
    var nsent2: c_ulong = 0;
    if (WSASend(client2, &sbuf2, 1, &nsent2, 0, null, null) != 0) { rc = E_WSA; return; }
    if (nsent2 != 5) { rc = E_WSA; return; }

    var in2: [5]u8 = undefined;
    var got2: usize = 0;
    while (got2 < 5) {
        var rbuf2 = [1]WSABUF{.{ .len = @intCast(5 - got2), .buf = @ptrCast(&in2[got2]) }};
        var nread2: c_ulong = 0;
        var rflags2: c_ulong = 0;
        if (WSARecv(accepted2, &rbuf2, 1, &nread2, &rflags2, null, null) != 0) { rc = E_WSA; return; }
        if (nread2 == 0) { rc = E_WSA; return; }
        got2 += @intCast(nread2);
    }
    if (!std.mem.eql(u8, in2[0..], out2[0..])) { rc = E_WSA; return; }

    // UDP：WSASendTo / WSARecvFrom
    const usrv = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (usrv == INVALID_SOCKET) { rc = E_WSA; return; }
    defer _ = closesocket(usrv);
    var usa: SockAddrIn = std.mem.zeroes(SockAddrIn);
    usa.family = @intCast(AF_INET);
    usa.addr = 0x0100007F;
    if (bind(usrv, &usa, SA_LEN) != 0) { rc = E_WSA; return; }
    var ulen: c_int = SA_LEN;
    if (getsockname(usrv, &usa, &ulen) != 0) { rc = E_WSA; return; }

    const ucli = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, null, 0, 0);
    if (ucli == INVALID_SOCKET) { rc = E_WSA; return; }
    defer _ = closesocket(ucli);
    var udp_out: [5]u8 = .{ 'w', 'o', 'r', 'l', 'd' };
    var usbuf = [1]WSABUF{.{ .len = 5, .buf = @ptrCast(&udp_out) }};
    var usent: c_ulong = 0;
    if (WSASendTo(ucli, &usbuf, 1, &usent, 0, &usa, SA_LEN, null, null) != 0) { rc = E_WSA; return; }
    if (usent != 5) { rc = E_WSA; return; }

    var udp_in: [5]u8 = undefined;
    var urbuf = [1]WSABUF{.{ .len = 5, .buf = @ptrCast(&udp_in) }};
    var uren: c_ulong = 0;
    var urflags: c_ulong = 0;
    var from: SockAddrIn = undefined;
    var flen: c_int = SA_LEN;
    if (WSARecvFrom(usrv, &urbuf, 1, &uren, &urflags, &from, &flen, null, null) != 0) { rc = E_WSA; return; }
    if (uren != 5) { rc = E_WSA; return; }
    if (!std.mem.eql(u8, udp_in[0..], udp_out[0..])) { rc = E_WSA; return; }

    // WSASendMsg（UDP，同步）
    var msg_out: [5]u8 = .{ 'm', 's', 'g', '!', '!' };
    var mbuf = [1]WSABUF{.{ .len = 5, .buf = @ptrCast(&msg_out) }};
    var msg = WSAMSG{
        .name = &usa,
        .namelen = SA_LEN,
        .lpBuffers = &mbuf,
        .dwBufferCount = 1,
        .Control = .{ .len = 0, .buf = null },
        .dwFlags = 0,
    };
    var msent: c_ulong = 0;
    if (WSASendMsg(ucli, &msg, 0, &msent, null, null) != 0) { rc = E_WSA; return; }
    if (msent != 5) { rc = E_WSA; return; }

    var msg_in: [5]u8 = undefined;
    var mflen: c_int = SA_LEN;
    if (recvfrom(usrv, @ptrCast(&msg_in), 5, 0, &from, &mflen) != 5) { rc = E_WSA; return; }
    if (!std.mem.eql(u8, msg_in[0..], msg_out[0..])) { rc = E_WSA; return; }
}

fn workerSleep(_: voidptr) callconv(.c) void {
    var rc: u32 = 0;
    defer {
        if (rc != 0) setStatus(rc);
        g_stage.store(STAGE_DONE, .release);
    }

    // 通过 POSIX 名字 usleep 进入：mingw 内部转调 Sleep，验证 hook 后是让出
    // fiber 而不是阻塞 machine 线程。时长留够 main 侧观察到 waiting。
    const t0 = nowMs();
    _ = usleep(1_000_000);
    const dt = nowMs() -% t0;
    if (dt < 900) { rc = E_SLEEP; return; }
    g_sleep_done.store(1, .release);
}

fn workerEvSelect(_: voidptr) callconv(.c) void {
    var rc: u32 = 0;
    defer {
        if (rc != 0) setStatus(rc);
        g_stage.store(STAGE_DONE, .release);
    }

    const listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) { rc = E_EVSELECT; return; }
    defer _ = closesocket(listener);
    var sa: SockAddrIn = std.mem.zeroes(SockAddrIn);
    sa.family = @intCast(AF_INET);
    sa.addr = 0x0100007F;
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_EVSELECT; return; }
    if (listen(listener, 1) != 0) { rc = E_EVSELECT; return; }
    var slen: c_int = SA_LEN;
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_EVSELECT; return; }

    const client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET) { rc = E_EVSELECT; return; }
    defer _ = closesocket(client);
    if (connect(client, &sa, SA_LEN) != 0) { rc = E_EVSELECT; return; }
    const accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_EVSELECT; return; }
    defer _ = closesocket(accepted);

    const ev = WSACreateEvent();
    if (ev == null) { rc = E_EVSELECT; return; }
    defer _ = WSACloseEvent(ev);
    if (WSAEventSelect(accepted, ev, FD_READ) != 0) { rc = E_EVSELECT; return; }

    // WSAEventSelect 隐式把 socket 置非阻塞：无数据时 recv 必须立即
    // WSAEWOULDBLOCK，而不是被 detour 挂起等数据。
    var b: [1]u8 = undefined;
    const bp: *anyopaque = @ptrCast(&b);
    const t0 = nowMs();
    const rv = recv(accepted, bp, 1, 0);
    const dt = nowMs() -% t0;
    if (rv != -1) { rc = E_EVSELECT; return; }
    if (WSAGetLastError() != WSAEWOULDBLOCK) { rc = E_EVSELECT; return; }
    if (dt > 500) { rc = E_EVSELECT; return; }
}

// 收集器 fiber：在已注册 GC 的 fiber 线程上跑 stop-world GC。
// want_noise!=null 时，GC 之后用同尺寸块覆盖可能被回收的 64B 槽位，
// 若对象真的被回收，worker 的悬垂指针会读到 0x5A 而不是 0xA5。
fn collector(arg: voidptr) callconv(.c) void {
    GC_gcollect();
    if (arg != null) {
        var i: usize = 0;
        while (i < 2048) : (i += 1) {
            const q = GC_malloc(64) orelse break;
            const b: [*]u8 = @ptrCast(q);
            var j: usize = 0;
            while (j < 64) : (j += 1) b[j] = 0x5A;
        }
    }
    g_gc_done.store(1, .release);
}

fn releaser(_: voidptr) callconv(.c) void {
    const dummy: *anyopaque = @ptrFromInt(0x1000);
    _ = crn_hchan_send(g_release, dummy);
}

// ===========================================================================
// main 侧：编排 / 校验 / 打印
// ===========================================================================
fn postWorker(cb: *const fn (voidptr) callconv(.c) void, stksz: usize) c_int {
    g_stage.store(STAGE_IDLE, .release);
    g_status.store(0, .release);
    const id = if (stksz == 0)
        crn_post(cb, null)
    else
        crn_post_sized(cb, null, stksz);
    if (id <= 0) die("crn_post 返回 {d}", .{id});
    return id;
}

// 等到目标 fiber 进入 waiting 且从快照拿到它的字段。
fn waitForParked(id: c_int, timeout_ms: u64) ?FiberInfo {
    const start = nowMs();
    var buf: [SNAP_CAP]FiberInfo = undefined;
    var spins: u32 = 0;
    while (nowMs() -% start <= timeout_ms) {
        const n = crn_get_fibers(buf[0..].ptr, SNAP_CAP);
        if (n > 0) {
            const lim: usize = @intCast(@min(n, SNAP_CAP));
            var i: usize = 0;
            while (i < lim) : (i += 1) {
                if (buf[i].id == id and buf[i].state == STATE_WAITING) {
                    return buf[i];
                }
            }
        }
        spins +%= 1;
        if ((spins & 0xFFF) == 0) {
            Sleep(1);
        } else {
            std.atomic.spinLoopHint();
        }
    }
    return null;
}

fn runCollector(want_noise: bool) void {
    g_gc_done.store(0, .release);
    const arg: voidptr = if (want_noise) @as(*anyopaque, @ptrFromInt(0x1000)) else null;
    const id = crn_post(collector, arg);
    if (id <= 0) die("post collector 返回 {d}", .{id});
    if (!spinUntil(&g_gc_done, 1, 120000)) die("GC 未完成", .{});
}

fn releaseAndWait() void {
    const rid = crn_post(releaser, null);
    if (rid <= 0) die("post releaser 返回 {d}", .{rid});
    if (!spinUntil(&g_stage, STAGE_DONE, 120000)) die("worker 未在超时内结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("worker 校验失败 code={d}", .{st});
}

fn caseGrow() void {
    const id = postWorker(workerGrow, GROW_STK);
    const fi = waitForParked(id, 60000) orelse die("grow worker 未 park", .{});
    std.debug.print(
        "WINPROBE grow: id={d} stksz={d} peak={d} initial={d}\n",
        .{ id, fi.stksz, fi.used_stksz, GROW_STK },
    );
    // 方向：grow 后峰值必须超过初始可用栈。
    if (fi.used_stksz <= GROW_STK + 4096) {
        die("未见 grow：peak={d} 未超过 initial={d}", .{ fi.used_stksz, GROW_STK });
    }
    releaseAndWait();
    std.debug.print("WINPROBE grow: PASS (peak>{d}, canary ok)\n", .{GROW_STK});
}

fn caseShrink() void {
    const id = postWorker(workerShrink, GROW_STK);
    const fi = waitForParked(id, 60000) orelse die("shrink worker 未 park", .{});
    std.debug.print(
        "WINPROBE shrink: id={d} stksz={d} peak={d} initial={d}\n",
        .{ id, fi.stksz, fi.used_stksz, GROW_STK },
    );
    std.debug.print(
        "WINPROBE shrink: note=方向以 stderr 'crn stack shrink' 日志为准（runner grep）\n",
        .{},
    );
    runCollector(false); // GC stop-world 里对 parked fiber 做 shrink
    releaseAndWait();
    std.debug.print("WINPROBE shrink: PASS (resumed, canary ok, stack still usable)\n", .{});
}

fn caseGc() void {
    const id = postWorker(workerGc, 0);
    _ = waitForParked(id, 60000) orelse die("gc worker 未 park", .{});
    runCollector(true);
    releaseAndWait();
    std.debug.print("WINPROBE gc: PASS (parked-fiber 根在 GC 后仍存活)\n", .{});
}

fn caseEcho() void {
    const ready = crn_win_hook_ready();
    const errs = crn_win_hook_errs();
    if (ready <= 0) die("未安装任何 hook (ready={d})", .{ready});
    if (errs != 0) die("hook 安装失败 errs={d}", .{errs});
    _ = postWorker(workerEcho, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("echo worker 未结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("echo 校验失败 code={d}", .{st});
    const hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0", .{});
    std.debug.print("WINPROBE echo: PASS (hooks={d}, hits={d})\n", .{ ready, hits });
}

fn caseMultiFd() void {
    const ready = crn_win_hook_ready();
    const errs = crn_win_hook_errs();
    if (ready < 15) die("select/WSAPoll 未装上 (hooks={d})", .{ready});
    if (errs != 0) die("hook 安装失败 errs={d}", .{errs});
    _ = postWorker(workerMultiFd, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("multifd worker 未结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("multifd 校验失败 code={d}", .{st});
    const hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0", .{});
    std.debug.print("WINPROBE multifd: PASS (hooks={d}, hits={d})\n", .{ ready, hits });
}

fn caseWsa() void {
    const ready = crn_win_hook_ready();
    const errs = crn_win_hook_errs();
    if (ready < 28) die("WSAConnect/WSAAccept hook 未装齐 (hooks={d})", .{ready});
    if (errs != 0) die("hook 安装失败 errs={d}", .{errs});
    _ = postWorker(workerWsa, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("wsa worker 未结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("wsa 校验失败 code={d}", .{st});
    const hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0", .{});
    std.debug.print("WINPROBE wsa: PASS (hooks={d}, hits={d})\n", .{ ready, hits });
}

fn caseSleep() void {
    const ready = crn_win_hook_ready();
    const errs = crn_win_hook_errs();
    if (ready < 26) die("Sleep hook 未装齐 (hooks={d})", .{ready});
    if (errs != 0) die("hook 安装失败 errs={d}", .{errs});
    g_sleep_done.store(0, .release);
    const id = postWorker(workerSleep, 0);
    _ = waitForParked(id, 700) orelse die("Sleep 期间 fiber 未进入 waiting", .{});
    if (g_sleep_done.load(.acquire) != 0) die("Sleep 提前结束，未观察到挂起", .{});
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("sleep worker 未结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("sleep 校验失败 code={d}", .{st});
    if (g_sleep_done.load(.acquire) == 0) die("Sleep 未完成", .{});
    const hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0", .{});
    std.debug.print("WINPROBE sleep: PASS (hooks={d}, hits={d})\n", .{ ready, hits });
}

fn caseEvSelect() void {
    const ready = crn_win_hook_ready();
    const errs = crn_win_hook_errs();
    if (ready < 26) die("WSAEventSelect hook 未装齐 (hooks={d})", .{ready});
    if (errs != 0) die("hook 安装失败 errs={d}", .{errs});
    _ = postWorker(workerEvSelect, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("evselect worker 未结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("evselect 校验失败 code={d}", .{st});
    const hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0", .{});
    std.debug.print("WINPROBE evselect: PASS (hooks={d}, hits={d})\n", .{ ready, hits });
}

fn workerCrtFd(_: voidptr) callconv(.c) void {
    var rc: u32 = 0;
    defer {
        if (rc != 0) setStatus(rc);
        g_stage.store(STAGE_DONE, .release);
    }

    // 建一对已连接的 TCP socket。
    const listener = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, 0);
    if (listener == INVALID_SOCKET) { rc = E_CRTFD; return; }
    defer _ = closesocket(listener);
    var sa: SockAddrIn = std.mem.zeroes(SockAddrIn);
    sa.family = @intCast(AF_INET);
    sa.addr = 0x0100007F;
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_CRTFD; return; }
    if (listen(listener, 1) != 0) { rc = E_CRTFD; return; }
    var slen: c_int = SA_LEN;
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_CRTFD; return; }

    const client = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, 0);
    if (client == INVALID_SOCKET) { rc = E_CRTFD; return; }
    if (connect(client, &sa, SA_LEN) != 0) { rc = E_CRTFD; return; }
    const accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_CRTFD; return; }

    // 句柄所有权转给 CRT fd，由 close(cfd)/close(d2) 回收，故此处不再 closesocket。
    const cfd = _open_osfhandle(@as(isize, @bitCast(client)), O_RDWR | O_BINARY);
    if (cfd < 0) { rc = E_CRTFD; return; }
    const afd = _open_osfhandle(@as(isize, @bitCast(accepted)), O_RDWR | O_BINARY);
    if (afd < 0) { _ = close(cfd); rc = E_CRTFD; return; }

    // write(cfd) -> read(afd)
    const out: [5]u8 = .{ 'c', 'r', 't', 'f', 'd' };
    if (write(cfd, @ptrCast(&out), 5) != 5) { rc = E_CRTFD; return; }
    var in: [5]u8 = undefined;
    var got: usize = 0;
    while (got < 5) {
        const p: *anyopaque = @ptrCast(&in[got]);
        const r = read(afd, p, @intCast(5 - got));
        if (r <= 0) { rc = E_CRTFD; return; }
        got += @intCast(r);
    }
    if (!std.mem.eql(u8, in[0..], out[0..])) { rc = E_CRTFD; return; }

    // _dup：新 fd 仍指向 client
    const d = _dup(cfd);
    if (d < 0) { rc = E_CRTFD; return; }
    const out2: [5]u8 = .{ 'd', 'u', 'p', 'f', 'd' };
    if (write(d, @ptrCast(&out2), 5) != 5) { rc = E_CRTFD; return; }
    var in2: [5]u8 = undefined;
    var got2: usize = 0;
    while (got2 < 5) {
        const p: *anyopaque = @ptrCast(&in2[got2]);
        const r = read(afd, p, @intCast(5 - got2));
        if (r <= 0) { rc = E_CRTFD; return; }
        got2 += @intCast(r);
    }
    if (!std.mem.eql(u8, in2[0..], out2[0..])) { rc = E_CRTFD; return; }

    // _dup2：把 afd 复制到 d2 后再从 d2 读
    const d2 = _dup(afd);
    if (d2 < 0) { rc = E_CRTFD; return; }
    if (_dup2(afd, d2) < 0) { rc = E_CRTFD; return; }
    const out3: [5]u8 = .{ 'd', 'u', 'p', '2', 'x' };
    if (write(cfd, @ptrCast(&out3), 5) != 5) { rc = E_CRTFD; return; }
    var in3: [5]u8 = undefined;
    var got3: usize = 0;
    while (got3 < 5) {
        const p: *anyopaque = @ptrCast(&in3[got3]);
        const r = read(d2, p, @intCast(5 - got3));
        if (r <= 0) { rc = E_CRTFD; return; }
        got3 += @intCast(r);
    }
    if (!std.mem.eql(u8, in3[0..], out3[0..])) { rc = E_CRTFD; return; }

    // 每个底层 socket 只 close 一个 fd（CRT dup 共享同一 HANDLE，避免二次关闭）
    _ = close(d2);
    _ = close(cfd);
}

fn caseCrtFd() void {
    const ready = crn_win_hook_ready();
    const errs = crn_win_hook_errs();
    if (ready < 31) die("CRT fd hook 未装齐 (hooks={d})", .{ready});
    if (errs != 0) die("hook 安装失败 errs={d}", .{errs});
    _ = postWorker(workerCrtFd, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("crtfd worker 未结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("crtfd 校验失败 code={d}", .{st});
    const hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0", .{});
    std.debug.print("WINPROBE crtfd: PASS (hooks={d}, hits={d})\n", .{ ready, hits });
}

fn workerDns(_: voidptr) callconv(.c) void {
    var rc: u32 = 0;
    defer {
        if (rc != 0) setStatus(rc);
        g_stage.store(STAGE_DONE, .release);
    }

    // 1) getaddrinfo/freeaddrinfo 同步透传：系统分配、系统释放，成对回收
    var res: ?*AddrInfo = null;
    var hints: AddrInfo = std.mem.zeroes(AddrInfo);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST;
    if (getaddrinfo("127.0.0.1", null, &hints, &res) != 0) { rc = E_DNS; return; }
    const ai = res orelse { rc = E_DNS; return; };
    if (ai.ai_family != AF_INET or ai.ai_addr == null) { freeaddrinfo(ai); rc = E_DNS; return; }
    // ai_addr 只保证指向 sockaddr_in，不保证 4 字节对齐（wine 下可能是 2 字节）；
    // 按字节读取 sin_addr（偏移 4 = family 2 + port 2），避免对齐敏感的结构体访问。
    const sa_bytes = @as([*]const u8, @ptrCast(ai.ai_addr.?));
    if (sa_bytes[4] != 0x7F or sa_bytes[5] != 0x00 or
        sa_bytes[6] != 0x00 or sa_bytes[7] != 0x01)
    {
        freeaddrinfo(ai);
        rc = E_DNS;
        return;
    }
    freeaddrinfo(ai);

    // 2) gethostbyname：fiber 内用 det_getaddrinfo 解析后填 fiber 私有 hostent
    const he = gethostbyname("127.0.0.1") orelse { rc = E_DNS; return; };
    if (he.h_addrtype != AF_INET) { rc = E_DNS; return; }
    if (he.h_length != 4) { rc = E_DNS; return; }
    const list = he.h_addr_list orelse { rc = E_DNS; return; };
    const a0 = list[0] orelse { rc = E_DNS; return; };
    if (a0[0] != 0x7F or a0[1] != 0x00 or a0[2] != 0x00 or a0[3] != 0x01) { rc = E_DNS; return; }
    if (he.h_name == null or he.h_name.?[0] == 0) { rc = E_DNS; return; }
}

fn caseDns() void {
    const ready = crn_win_hook_ready();
    const errs = crn_win_hook_errs();
    if (ready < 34) die("DNS hook 未装齐 (hooks={d})", .{ready});
    if (errs != 0) die("hook 安装失败 errs={d}", .{errs});
    _ = postWorker(workerDns, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("dns worker 未结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("dns 校验失败 code={d}", .{st});
    const hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0", .{});
    std.debug.print("WINPROBE dns: PASS (hooks={d}, hits={d})\n", .{ ready, hits });
}

fn workerDnsRev(_: voidptr) callconv(.c) void {
    var rc: u32 = 0;
    defer {
        if (rc != 0) setStatus(rc);
        g_stage.store(STAGE_DONE, .release);
    }

    // 1) GetAddrInfoW 纯透传：数字地址 + AI_NUMERICHOST 同步完成，FreeAddrInfoW 回收
    var resw: ?*AddrInfoW = null;
    var hw: AddrInfoW = std.mem.zeroes(AddrInfoW);
    hw.ai_family = AF_INET;
    hw.ai_socktype = SOCK_STREAM;
    hw.ai_flags = AI_NUMERICHOST;
    const node_w = std.unicode.utf8ToUtf16LeStringLiteral("127.0.0.1");
    if (GetAddrInfoW(node_w, null, &hw, &resw) != 0) { rc = E_DNSREV; return; }
    const aw = resw orelse { rc = E_DNSREV; return; };
    if (aw.ai_family != AF_INET or aw.ai_addr == null) { FreeAddrInfoW(aw); rc = E_DNSREV; return; }
    const wb = @as([*]const u8, @ptrCast(aw.ai_addr.?));
    if (wb[4] != 0x7F or wb[5] != 0x00 or wb[6] != 0x00 or wb[7] != 0x01) {
        FreeAddrInfoW(aw);
        rc = E_DNSREV;
        return;
    }
    FreeAddrInfoW(aw);

    // 2) gethostbyaddr：离线 wine 下反向解析可能失败；非 NULL 时校验 fiber 私有副本结构
    const ip4 = [4]u8{ 0x7F, 0x00, 0x00, 0x01 };
    if (gethostbyaddr(&ip4, 4, AF_INET)) |h| {
        if (h.h_addrtype != AF_INET) { rc = E_DNSREV; return; }
        if (h.h_length != 4) { rc = E_DNSREV; return; }
        const hl = h.h_addr_list orelse { rc = E_DNSREV; return; };
        const a0 = hl[0] orelse { rc = E_DNSREV; return; };
        if (a0[0] != 0x7F or a0[1] != 0x00 or a0[2] != 0x00 or a0[3] != 0x01) { rc = E_DNSREV; return; }
        if (h.h_name == null) { rc = E_DNSREV; return; }
    }

    // 3) getnameinfo 纯透传：NI_NUMERICHOST 离线可算，校验写回调用方缓冲
    var sa: SockAddrIn = std.mem.zeroes(SockAddrIn);
    sa.family = AF_INET;
    sa.addr = 0x0100007F; // 127.0.0.1
    var nbuf: [NI_MAXHOST]u8 = std.mem.zeroes([NI_MAXHOST]u8);
    if (getnameinfo(&sa, SA_LEN, &nbuf, @intCast(nbuf.len), null, 0, NI_NUMERICHOST) != 0) { rc = E_DNSREV; return; }
    if (!std.mem.startsWith(u8, nbuf[0..], "127.0.0.1")) { rc = E_DNSREV; return; }

    // 4) GetNameInfoW 纯透传：同上，宽字符缓冲
    var wbuf: [NI_MAXHOST]u16 = std.mem.zeroes([NI_MAXHOST]u16);
    if (GetNameInfoW(&sa, SA_LEN, &wbuf, @intCast(wbuf.len), null, 0, NI_NUMERICHOST) != 0) { rc = E_DNSREV; return; }
    const wwant = std.unicode.utf8ToUtf16LeStringLiteral("127.0.0.1");
    var wi: usize = 0;
    while (wi < wwant.len) : (wi += 1) {
        if (wbuf[wi] != wwant[wi]) { rc = E_DNSREV; return; }
    }
}

fn caseDnsRev() void {
    const ready = crn_win_hook_ready();
    const errs = crn_win_hook_errs();
    // wine 的 ws2_32 只导出 GetAddrInfoExW（无 A 版），因此最低 41 个；
    // 真 Windows 会多装 GetAddrInfoExA，达到 42。
    if (ready < 41) die("DNS rev hook 未装齐 (hooks={d})", .{ready});
    if (errs != 0) die("hook 安装失败 errs={d}", .{errs});
    _ = postWorker(workerDnsRev, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("dnsrev worker 未结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("dnsrev 校验失败 code={d}", .{st});
    const hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0", .{});
    std.debug.print("WINPROBE dnsrev: PASS (hooks={d}, hits={d})\n", .{ ready, hits });
}

fn setBlocking(s: usize) void {
    var zero: c_ulong = 0;
    _ = ioctlsocket(s, FIONBIO, &zero);
}

fn workerBatchJ(_: voidptr) callconv(.c) void {
    var rc: u32 = 0;
    defer {
        if (rc != 0) setStatus(rc);
        g_stage.store(STAGE_DONE, .release);
    }

    // 监听 socket 用 WSA_FLAG_OVERLAPPED，accept 出来的 socket 才能取 WSARecvMsg。
    g_bj_step.store(1, .release);
    const listener = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, WSA_FLAG_OVERLAPPED);
    if (listener == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer _ = closesocket(listener);
    var sa: SockAddrIn = std.mem.zeroes(SockAddrIn);
    sa.family = @intCast(AF_INET);
    sa.addr = 0x0100007F;
    g_bj_step.store(2, .release);
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_BATCHJ; return; }
    g_bj_step.store(3, .release);
    if (listen(listener, 1) != 0) { rc = E_BATCHJ; return; }
    var slen: c_int = SA_LEN;
    g_bj_step.store(4, .release);
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_BATCHJ; return; }
    const port_host: u16 = @byteSwap(sa.port);
    var pbuf: [8]u8 = std.mem.zeroes([8]u8);
    var plen: usize = 0;
    var pv: u16 = port_host;
    if (pv == 0) {
        pbuf[0] = '0';
        plen = 1;
    } else {
        var tmp: [8]u8 = undefined;
        var tn: usize = 0;
        while (pv > 0) : (pv /= 10) {
            tmp[tn] = @intCast('0' + pv % 10);
            tn += 1;
        }
        while (plen < tn) : (plen += 1) pbuf[plen] = tmp[tn - 1 - plen];
    }
    pbuf[plen] = 0;
    const portstr: [*:0]const u8 = @ptrCast(&pbuf);

    // WSAConnectByNameA（A 版）
    g_bj_step.store(5, .release);
    const client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer _ = closesocket(client);
    setBlocking(client); // ByName 官方要求阻塞语义
    var llen: c_ulong = @sizeOf(SockAddrIn);
    var rlen: c_ulong = @sizeOf(SockAddrIn);
    var laddr: SockAddrIn = std.mem.zeroes(SockAddrIn);
    var raddr: SockAddrIn = std.mem.zeroes(SockAddrIn);
    g_bj_step.store(6, .release);
    if (WSAConnectByNameA(client, "127.0.0.1", portstr,
        &llen, &laddr, &rlen, &raddr, null, null) == 0) { rc = E_BATCHJ; return; }
    g_bj_step.store(7, .release);
    if (rlen < @sizeOf(SockAddrIn)) { rc = E_BATCHJ; return; }
    g_bj_step.store(8, .release);
    if (raddr.family != AF_INET or raddr.addr != 0x0100007F) { rc = E_BATCHJ; return; }

    g_bj_step.store(9, .release);
    const accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer _ = closesocket(accepted);

    // WSARecvEx：另一 fiber 延迟 200ms 再发；若收包占住 machine 线程就会卡死。
    g_delay_sock = client;
    g_delay_ms = 200;
    g_delay_done.store(0, .release);
    if (crn_post(delayedSend, null) <= 0) { rc = E_BATCHJ; return; }
    var exbuf: [5]u8 = undefined;
    var exflags: c_int = 0;
    g_bj_step.store(10, .release);
    const t0 = nowMs();
    const exrv = WSARecvEx(accepted, @ptrCast(&exbuf), 5, &exflags);
    const exerr = WSAGetLastError();
    const dt = nowMs() -% t0;
    if (exrv == 5) {
        if (dt < 150) { g_bj_step.store(102, .release); rc = E_BATCHJ; return; }
        g_bj_step.store(11, .release);
        if (!std.mem.eql(u8, exbuf[0..], "delay")) { rc = E_BATCHJ; return; }
    } else if (exrv == -1 and exerr == 0) {
        // wine 的 mswsock!WSARecvEx 是未实现 stub：固定返回 -1 且不设错误。
        std.debug.print("WINPROBE batchj: WSARecvEx stub(-1,err=0)，跳过（wine 平台差异）\n", .{});
    } else {
        g_bj_step.store(101, .release); rc = E_BATCHJ; return;
    }
    // 等延迟发送完成，避免复用 g_delay_* 时把数据发到下一对 socket。
    if (!spinUntil(&g_delay_done, 1, 5000)) { g_bj_step.store(104, .release); rc = E_BATCHJ; return; }

    // 第二对 socket 专用于 WSARecvMsg（避免 WSARecvEx stub 遗留的数据）。
    g_bj_step.store(12, .release);
    const l2 = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, WSA_FLAG_OVERLAPPED);
    if (l2 == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer _ = closesocket(l2);
    var sa2: SockAddrIn = std.mem.zeroes(SockAddrIn);
    sa2.family = @intCast(AF_INET);
    sa2.addr = 0x0100007F;
    if (bind(l2, &sa2, SA_LEN) != 0) { rc = E_BATCHJ; return; }
    if (listen(l2, 1) != 0) { rc = E_BATCHJ; return; }
    var sl2: c_int = SA_LEN;
    if (getsockname(l2, &sa2, &sl2) != 0) { rc = E_BATCHJ; return; }
    const c2 = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c2 == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer _ = closesocket(c2);
    if (connect(c2, &sa2, SA_LEN) != 0) { rc = E_BATCHJ; return; }
    const a2 = accept(l2, null, null);
    if (a2 == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer _ = closesocket(a2);

    // WSARecvMsg：经 WSAIoctl 取址（detour 应换成本进程的可挂起版本）。
    var msgfn_raw: ?*anyopaque = null;
    var got: c_ulong = 0;
    const wsaid = WSAID_WSARECVMSG;
    g_bj_step.store(13, .release);
    if (WSAIoctl(a2, SIO_GET_EXTENSION_FUNCTION_POINTER,
        @ptrCast(&wsaid), @sizeOf(Guid),
        @ptrCast(&msgfn_raw), @sizeOf(?*anyopaque), &got, null, null) == 0 and msgfn_raw != null)
    {
        const msgfn: WSARecvMsgFn = @ptrCast(@alignCast(msgfn_raw.?));
        g_delay_sock = c2;
        g_delay_ms = 200;
        g_delay_done.store(0, .release);
        if (crn_post(delayedSend, null) <= 0) { rc = E_BATCHJ; return; }
        var mb: [5]u8 = undefined;
        var mbuf = [1]WSABUF{.{ .len = 5, .buf = @ptrCast(&mb) }};
        var msg = WSAMSG{
            .name = null, .namelen = 0, .lpBuffers = &mbuf, .dwBufferCount = 1,
            .Control = .{ .len = 0, .buf = null }, .dwFlags = 0,
        };
        var nread: c_ulong = 0;
        g_bj_step.store(14, .release);
        const t1 = nowMs();
        const rv = msgfn(a2, &msg, &nread, null, null);
        const dt1 = nowMs() -% t1;
        if (rv != 0 or nread != 5 or dt1 < 150) { rc = E_BATCHJ; return; }
        g_bj_step.store(20, .release);
        if (!std.mem.eql(u8, mb[0..], "delay")) { rc = E_BATCHJ; return; }
    } else {
        std.debug.print("WINPROBE batchj: WSARecvMsg 扩展不可用，跳过（平台差异）\n", .{});
    }
    if (!spinUntil(&g_delay_done, 1, 5000)) { g_bj_step.store(105, .release); rc = E_BATCHJ; return; }

    // WSAConnectByNameW（W 版）
    g_bj_step.store(15, .release);
    const clientw = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (clientw == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer _ = closesocket(clientw);
    setBlocking(clientw);
    var wport: [8]u16 = std.mem.zeroes([8]u16);
    var wi: usize = 0;
    for (pbuf[0..plen]) |ch| { wport[wi] = ch; wi += 1; }
    wport[wi] = 0;
    const wnode = std.unicode.utf8ToUtf16LeStringLiteral("127.0.0.1");
    var llen2: c_ulong = @sizeOf(SockAddrIn);
    var rlen2: c_ulong = @sizeOf(SockAddrIn);
    var laddr2: SockAddrIn = std.mem.zeroes(SockAddrIn);
    var raddr2: SockAddrIn = std.mem.zeroes(SockAddrIn);
    g_bj_step.store(16, .release);
    if (WSAConnectByNameW(clientw, wnode, @ptrCast(&wport),
        &llen2, &laddr2, &rlen2, &raddr2, null, null) == 0) { rc = E_BATCHJ; return; }
    g_bj_step.store(17, .release);
    if (raddr2.family != AF_INET or raddr2.addr != 0x0100007F) { rc = E_BATCHJ; return; }
    g_bj_step.store(18, .release);
    const accepted2 = accept(listener, null, null);
    if (accepted2 == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    _ = closesocket(accepted2);

    // WSAConnectByList：wine 无此导出，动态解析；缺失时跳过（真 Windows 会测到）。
    const ws2dll = std.unicode.utf8ToUtf16LeStringLiteral("ws2_32.dll");
    if (GetModuleHandleW(ws2dll)) |hm| {
        if (GetProcAddress(hm, "WSAConnectByList")) |p| {
            const listfn: *const fn (usize, *SocketAddressList, *c_ulong, ?*SockAddrIn,
                *c_ulong, ?*SockAddrIn, ?*const TimeVal, ?*anyopaque) callconv(.winapi) c_int =
                @ptrCast(@alignCast(p));
            const clientl = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (clientl == INVALID_SOCKET) { rc = E_BATCHJ; return; }
            defer _ = closesocket(clientl);
            setBlocking(clientl);
            var sa_remote = sa;
            var sal = SocketAddressList{
                .iAddressCount = 1,
                .Address = [_]SocketAddress{.{
                    .lpSockaddr = @ptrCast(&sa_remote),
                    .iSockaddrLength = SA_LEN,
                }},
            };
            var llen3: c_ulong = @sizeOf(SockAddrIn);
            var rlen3: c_ulong = @sizeOf(SockAddrIn);
            var laddr3: SockAddrIn = std.mem.zeroes(SockAddrIn);
            var raddr3: SockAddrIn = std.mem.zeroes(SockAddrIn);
            g_bj_step.store(19, .release);
            if (listfn(clientl, &sal, &llen3, &laddr3, &rlen3, &raddr3, null, null) == 0) {
                rc = E_BATCHJ;
                return;
            }
            g_bj_step.store(20, .release);
            const accepted3 = accept(listener, null, null);
            if (accepted3 == INVALID_SOCKET) { rc = E_BATCHJ; return; }
            _ = closesocket(accepted3);
        } else {
            std.debug.print("WINPROBE batchj: WSAConnectByList 不可用，跳过（平台差异）\n", .{});
        }
    }
}

fn caseBatchJ() void {
    const ready = crn_win_hook_ready();
    const errs = crn_win_hook_errs();
    // wine：ByNameA/W + WSAIoctl + WSARecvEx = 45；真 Windows 多 ByList = 46。
    if (ready < 45) die("Batch J hook 未装齐 (hooks={d})", .{ready});
    if (errs != 0) die("hook 安装失败 errs={d}", .{errs});
    _ = postWorker(workerBatchJ, 64 * 1024);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("batchj worker 未结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("batchj 校验失败 code={d} step={d}", .{ st, g_bj_step.load(.acquire) });
    const hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0", .{});
    std.debug.print("WINPROBE batchj: PASS (hooks={d}, hits={d})\n", .{ ready, hits });
}

fn workerBlockIo(_: voidptr) callconv(.c) void {
    var rc: u32 = 0;
    defer {
        if (rc != 0) setStatus(rc);
        g_stage.store(STAGE_DONE, .release);
    }

    var rd: usize = 0;
    var wr: usize = 0;
    if (CreatePipe(&rd, &wr, null, 0) == 0) { rc = E_BLOCKIO; return; }
    defer _ = CloseHandle(rd);
    defer _ = CloseHandle(wr);

    g_pipe_wr = wr;
    g_delay_ms = 200;
    if (crn_post(pipeWriter, null) <= 0) { rc = E_BLOCKIO; return; }

    var pb: [5]u8 = undefined;
    var pn: u32 = 0;
    const t0 = nowMs();
    if (ReadFile(rd, @ptrCast(&pb), 5, &pn, null) == 0) { rc = E_BLOCKIO; return; }
    const dt = nowMs() -% t0;
    if (pn != 5 or dt < 150) { rc = E_BLOCKIO; return; }
    if (!std.mem.eql(u8, pb[0..], "pipe!")) { rc = E_BLOCKIO; return; }

    var avail: u32 = 0;
    if (PeekNamedPipe(rd, null, 0, null, &avail, null) == 0) { rc = E_BLOCKIO; return; }
    if (FlushFileBuffers(wr) == 0) { rc = E_BLOCKIO; return; }

    const tmp = "crnwinprobe.tmp";
    const fh = CreateFileA(tmp, GENERIC_WRITE, 0, null, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, null);
    if (fh == INVALID_HANDLE_VALUE) { rc = E_BLOCKIO; return; }
    _ = CloseHandle(fh);
    defer _ = DeleteFileA(tmp);
    var fd: FindData = std.mem.zeroes(FindData);
    const ffind = FindFirstFileA(tmp, &fd);
    if (ffind == INVALID_HANDLE_VALUE) { rc = E_BLOCKIO; return; }
    _ = FindClose(ffind);
}

fn caseBlockIo() void {
    const ready = crn_win_hook_ready();
    const errs = crn_win_hook_errs();
    // wine：45（Batch J）+ 22（kernel32）+ 3（ws2_32 命名空间）= 70
    if (ready < 70) die("非 socket hook 未装齐 (hooks={d})", .{ready});
    if (errs != 0) die("hook 安装失败 errs={d}", .{errs});
    _ = postWorker(workerBlockIo, 64 * 1024);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("blockio worker 未结束", .{});
    const st = g_status.load(.acquire);
    if (st != 0) die("blockio 校验失败 code={d}", .{st});
    const hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0", .{});
    std.debug.print("WINPROBE blockio: PASS (hooks={d}, hits={d})\n", .{ ready, hits });
}

fn caseOverflow() noreturn {
    std.debug.print("WINPROBE overflow: 期望进程退出码 70\n", .{});
    _ = postWorker(workerOverflow, OVF_STK);
    if (spinUntil(&g_stage, STAGE_DONE, 30000)) {
        die("overflow fiber 返回而非 ExitProcess(70)", .{});
    }
    die("overflow 超时，未观察到退出码 70", .{});
}

fn caseName() []const u8 {
    const p = std.c.getenv("WINPROBE_CASE") orelse return "all";
    return std.mem.span(p);
}

fn boot() void {
    initHook();
    const nr = crn_new() orelse die("crn_new 失败", .{});
    crn_init(nr);
    crn_wait_init_done(nr);
    g_release = crn_hchan_new(0);
    if (g_release == null) die("crn_hchan_new 失败", .{});
    std.debug.print("WINPROBE: runtime up (goid={d})\n", .{crn_goid()});
}

pub fn main() void {
    boot();
    const name = caseName();
    std.debug.print("WINPROBE: case={s}\n", .{name});

    if (std.mem.eql(u8, name, "grow")) {
        caseGrow();
    } else if (std.mem.eql(u8, name, "shrink")) {
        caseShrink();
    } else if (std.mem.eql(u8, name, "gc")) {
        caseGc();
    } else if (std.mem.eql(u8, name, "echo")) {
        caseEcho();
    } else if (std.mem.eql(u8, name, "multifd")) {
        caseMultiFd();
    } else if (std.mem.eql(u8, name, "wsa")) {
        caseWsa();
    } else if (std.mem.eql(u8, name, "sleep")) {
        caseSleep();
    } else if (std.mem.eql(u8, name, "evselect")) {
        caseEvSelect();
    } else if (std.mem.eql(u8, name, "crtfd")) {
        caseCrtFd();
    } else if (std.mem.eql(u8, name, "dns")) {
        caseDns();
    } else if (std.mem.eql(u8, name, "dnsrev")) {
        caseDnsRev();
    } else if (std.mem.eql(u8, name, "batchj")) {
        caseBatchJ();
    } else if (std.mem.eql(u8, name, "blockio")) {
        caseBlockIo();
    } else if (std.mem.eql(u8, name, "overflow")) {
        caseOverflow();
    } else if (std.mem.eql(u8, name, "all")) {
        caseGrow();
        caseShrink();
        caseGc();
        std.debug.print("WINPROBE: grow/shrink/gc PASS；开始 overflow\n", .{});
        caseOverflow();
    } else {
        die("未知 WINPROBE_CASE='{s}'（用 grow|shrink|gc|echo|multifd|wsa|sleep|evselect|crtfd|dns|dnsrev|batchj|blockio|overflow|all）", .{name});
    }

    std.debug.print("WINPROBE: PASS ({s})\n", .{name});
    std.process.exit(0);
}
