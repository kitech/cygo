// winprobe.c3 — Windows 栈 grow/shrink/GC/溢出 探针（W1）的 C3 移植。
//
// 与 winprobe.zig 1:1 对齐。C3 0.8.6 在 Windows 上只出 COFF 静态库，
// 最终由 zig cc -target x86_64-windows-gnu -municode 链接成 exe；
// 不使用 MSVC SDK / .lib / /LIBPATH:。C3 版只覆盖 x64，x86 仍由 Zig 版负责。
//
// 用例由环境变量 WINPROBE_CASE 选择：
//   grow      深层递归触发 guard grow，断言峰值栈 > 初始可用栈
//   shrink    先 grow、浅层 park、再由另一个 fiber 触发 GC stop-world shrink；
//             方向由 C 侧 stderr 的 "crn stack shrink" 日志佐证（runner grep），
//             本进程只校验恢复后 canary/栈仍可用（最终结果）
//   gc        park 的 fiber 栈上指针是唯一引用，GC_gcollect 后对象仍存活
//   echo      fiber 内用 POSIX 名字 socket/connect/accept/read/write/close 做回环 echo
//   multifd   fiber 内用 select / WSAPoll 同时等两个 socket（可读+可写），验证多 fd
//   wsa       fiber 内用 WSASocketA/W + WSAConnect/WSAAccept + WSASend/WSARecv/WSASendTo/WSARecvFrom/WSASendMsg 回环
//   sleep     fiber 内 usleep 期间进入 waiting，证明 Sleep 被 hook 成交替让出
//   evselect  WSAEventSelect 隐式非阻塞后，同步 recv 立即返回 WSAEWOULDBLOCK
//   crtfd     fiber 内 _open_osfhandle/_dup/_dup2 包装 socket，read/write/close 透明回环
//   dns       gethostbyname 返回 fiber 私有 hostent（经同步 getaddrinfo）；getaddrinfo/freeaddrinfo 成对透传
//   dnsrev    GetAddrInfoW/getnameinfo/GetNameInfoW 数字往返（透传）；gethostbyaddr 反向解析非 NULL 时校验 fiber 私有副本
//   batchj    WSAConnectByNameA/W（旁路线程 yield）+ WSARecvEx/WSARecvMsg 收包 yield
//   blockio   匿名管道 ReadFile/WriteFile/PeekNamedPipe/FlushFileBuffers + FindFirstFile
//   overflow  越过最大栈，期望进程以 70 退出（Windows VEH -> ExitProcess(70)）
//   缺省/all   依次跑 grow、shrink、gc，最后跑 overflow（成功即退出 70）
//
// 设计约束：不依赖 grow/shrink 次数；只看方向（grow 峰值 / shrink 日志）
// 与最终结果（canary、GC 对象、退出码）。探针不打印 stub 假数据：任何
// 校验失败都会让进程以非 0（非 70）退出。

module winprobe;
import libc;
import std::io;
import std::os;
import std::atomic;

// ===========================================================================
// opaque 句柄别名：风格对齐 zigsrc/corona_zig.zig 的 VoidPtr/CoidPtr，
// 并按 C 头里的 opaque typedef 一一对应。
// ===========================================================================
alias VoidPtr = void*;   // C: void*
alias CoidPtr = void*;   // C: const void*（C3 不区分 const，仅作可读别名）

// corona.h: typedef struct corona corona;
alias Corona = void;
// hchan.h: typedef struct crn_scase crn_scase;
alias CrnScase = void;

// crn_fiber_info 是具体结构体（探针要读字段），字段顺序/宽度必须对齐 crnpub.h。
struct FiberInfo
{
    CInt version;
    CInt id;
    CInt mcid;
    CInt state;
    CInt pkreason;
    usz stksz;
    usz used_stksz;
}

// ===========================================================================
// C ABI：corona-c（与 crnpub.h / corona.h / t00_common.h 对齐）
// ===========================================================================
alias WorkerFn = fn void(void*);

extern fn void initHook();
extern fn Corona* crn_new();
extern fn void crn_init(Corona* nr);
extern fn void crn_wait_init_done(Corona* nr);
extern fn CInt crn_goid();
extern fn CInt crn_post(WorkerFn cb, void* arg);
extern fn CInt crn_post_sized(WorkerFn cb, void* arg, usz stksz);
extern fn CInt crn_get_fibers(FiberInfo* out, CInt cap);

// hchan API 在 t00_common.h 里由测试自行 extern；探针同样手写声明。
// crn_hchan 是具体结构体，这里只当不透明指针传递。
extern fn void* crn_hchan_new(CInt cap);
extern fn CInt crn_hchan_send(void* hc, void* data);
extern fn CInt crn_hchan_recv(void* hc, void** pdata);
extern fn CInt crn_hchan_close(void* hc);

// BDWGC
extern fn void gcCollect() @cname("GC_gcollect");
extern fn void* gcMalloc(usz n) @cname("GC_malloc");

// kernel32（Windows-only；std 0.17 未暴露 Sleep/GetTickCount64）
extern fn void winSleep(uint ms) @cname("Sleep");
extern fn ulong getTickCount64() @cname("GetTickCount64");

// ws2_32（echo 用例）：SOCKET 用 usz，x64 通用
extern fn usz socket(CInt af, CInt typ, CInt protocol);
extern fn CInt bind(usz s, SockAddrIn* name, CInt namelen);
extern fn CInt listen(usz s, CInt backlog);
extern fn CInt getsockname(usz s, SockAddrIn* name, CInt* namelen);
extern fn CInt connect(usz s, SockAddrIn* name, CInt namelen);
extern fn usz accept(usz s, SockAddrIn* name, CInt* namelen);
extern fn CInt sendto(usz s, void* buf, CInt len, CInt flags,
    SockAddrIn* to, CInt tolen);
extern fn CInt recvfrom(usz s, void* buf, CInt len, CInt flags,
    SockAddrIn* from, CInt* fromlen);
extern fn CInt closesocket(usz s);
// select / WSAPoll 多 fd（multifd 用例）
extern fn CInt select(CInt nfds, FdSet* readfds, FdSet* writefds,
    FdSet* exceptfds, TimeVal* timeout);
extern fn CInt wsaPoll(WSAPollFd* fds, CULong nfds, CInt timeout) @cname("WSAPoll");

// WSA 同步收发 / wsaConnect / wsaAccept（wsa 用例）
extern fn usz wsaSocketA(CInt af, CInt typ, CInt protocol,
    void* lpProtocolInfo, CUInt g, CULong flags) @cname("WSASocketA");
extern fn usz wsaSocketW(CInt af, CInt typ, CInt protocol,
    void* lpProtocolInfo, CUInt g, CULong flags) @cname("WSASocketW");
extern fn CInt wsaConnect(usz s, SockAddrIn* name, CInt namelen,
    void* callerData, void* calleeData, void* sqos, void* gqos) @cname("WSAConnect");
extern fn usz wsaAccept(usz s, SockAddrIn* addr, CInt* addrlen,
    void* lpfnCondition, usz dwCallbackData) @cname("WSAAccept");
extern fn CInt wsaRecv(usz s, WsaBuf* bufs, CULong nbufs,
    CULong* nread, CULong* flags, void* ov, void* cr) @cname("WSARecv");
extern fn CInt wsaSend(usz s, WsaBuf* bufs, CULong nbufs,
    CULong* nsent, CULong flags, void* ov, void* cr) @cname("WSASend");
extern fn CInt wsaRecvFrom(usz s, WsaBuf* bufs, CULong nbufs,
    CULong* nread, CULong* flags, SockAddrIn* from, CInt* fromlen,
    void* ov, void* cr) @cname("WSARecvFrom");
extern fn CInt wsaSendTo(usz s, WsaBuf* bufs, CULong nbufs,
    CULong* nsent, CULong flags, SockAddrIn* to, CInt tolen,
    void* ov, void* cr) @cname("WSASendTo");
extern fn CInt wsaSendMsg(usz s, WsaMsg* msg, CULong flags,
    CULong* nsent, void* ov, void* cr) @cname("WSASendMsg");

// Batch J：ByName/ByList + WSARecvEx + WSAIoctl 取 WSARecvMsg
extern fn CInt wsaConnectByNameA(usz s, char* node, char* svc,
    CULong* llen, SockAddrIn* laddr, CULong* rlen, SockAddrIn* raddr,
    TimeVal* tv, void* reserved) @cname("WSAConnectByNameA");
extern fn CInt wsaConnectByNameW(usz s, Char16* node, Char16* svc,
    CULong* llen, SockAddrIn* laddr, CULong* rlen, SockAddrIn* raddr,
    TimeVal* tv, void* reserved) @cname("WSAConnectByNameW");
extern fn CInt wsaIoctl(usz s, CULong code, void* inbuf, CULong inlen,
    void* outbuf, CULong outlen, CULong* bytes, void* ov, void* cr) @cname("WSAIoctl");
extern fn CInt wsaRecvEx(usz s, void* buf, CInt len, CInt* flags) @cname("WSARecvEx");
extern fn CInt send(usz s, void* buf, CInt len, CInt flags);
extern fn CInt ioctlsocket(usz s, CLong cmd, CULong* argp);
extern fn void* getModuleHandleW(Char16* name) @cname("GetModuleHandleW");
extern fn void* getProcAddress(void* h, char* name) @cname("GetProcAddress");

// Win32 阻塞句柄（blockio 用例）
extern fn CInt createPipe(usz* read, usz* write, void* sa, uint size) @cname("CreatePipe");
extern fn CInt readFile(usz h, void* buf, uint n, uint* done, void* ov) @cname("ReadFile");
extern fn CInt writeFile(usz h, void* buf, uint n, uint* done, void* ov) @cname("WriteFile");
extern fn CInt peekNamedPipe(usz h, void* buf, uint n, uint* read,
    uint* avail, uint* left) @cname("PeekNamedPipe");
extern fn CInt flushFileBuffers(usz h) @cname("FlushFileBuffers");
extern fn usz createFileA(char* name, uint access, uint share, void* sa,
    uint disp, uint flags, void* tmpl) @cname("CreateFileA");
extern fn CInt deleteFileA(char* name) @cname("DeleteFileA");
extern fn CInt closeHandle(usz h) @cname("CloseHandle");
extern fn usz findFirstFileA(char* pattern, FindData* data) @cname("FindFirstFileA");
extern fn CInt findClose(usz h) @cname("FindClose");

// Sleep 让出（sleep 用例）/ WSAEventSelect（evselect 用例）
extern fn CInt usleep(CUInt us);
extern fn CInt recv(usz s, void* buf, CInt len, CInt flags);
extern fn CInt wsaGetLastError() @cname("WSAGetLastError");
extern fn CInt wsaEventSelect(usz s, void* hEvent, CLong events) @cname("WSAEventSelect");
extern fn void* wsaCreateEvent() @cname("WSACreateEvent");
extern fn CInt wsaCloseEvent(void* hEvent) @cname("WSACloseEvent");

// DNS（dns 用例）：三个入口均被 iohook_win.c hook；
// getaddrinfo/freeaddrinfo 同步透传（系统分配、系统释放）
extern fn HostEnt* gethostbyname(char* name);
extern fn CInt getaddrinfo(char* node, char* service,
    AddrInfo* hints, AddrInfo** res);
extern fn void freeaddrinfo(AddrInfo* res);

// DNS 反向/宽字符（dnsrev 用例）
extern fn HostEnt* gethostbyaddr(char* addr, CInt len, CInt typ);
extern fn CInt getAddrInfoW(Char16* node, Char16* service,
    AddrInfoW* hints, AddrInfoW** res) @cname("GetAddrInfoW");
extern fn void freeAddrInfoW(AddrInfoW* res) @cname("FreeAddrInfoW");

// getnameinfo / GetNameInfoW（dnsrev 用例）：纯透传，结果写调用方缓冲
extern fn CInt getnameinfo(SockAddrIn* sa, CInt salen,
    char* host, CULong hostlen, char* serv, CULong servlen, CInt flags);
extern fn CInt getNameInfoW(SockAddrIn* sa, CInt salen,
    Char16* node, CULong nodelen, Char16* serv, CULong servlen, CInt flags) @cname("GetNameInfoW");

// POSIX 名字：mingw 里 read/write/close 链接到 UCRT 的 _read/_write/_close，
// 由 iohook_win.c 的进程内 hook 截获。
extern fn CInt read(CInt fd, void* buf, CUInt count);
extern fn CInt write(CInt fd, void* buf, CUInt count);
extern fn CInt close(CInt fd);
extern fn CInt _open_osfhandle(iptr handle, CInt flags);
extern fn CInt _dup(CInt fd);
extern fn CInt _dup2(CInt fd, CInt fd2);

extern fn CInt crn_win_hook_ready();
extern fn CInt crn_win_hook_errs();
extern fn CLong crn_win_hook_hits();

// ===========================================================================
// 常量 / 全局同步
// ===========================================================================
const usz GROW_STK = 64 * 1024; // grow/shrink 用例的初始可用栈
const usz OVF_STK = 64 * 1024; // overflow 用例的初始可用栈
const uint GROW_DEPTH = 320; // 约 350K 帧，足以从 64K 触发多次 grow
const usz CANARY_LEN = 64;

const uint STAGE_IDLE = 0;
const uint STAGE_READY = 1;
const uint STAGE_DONE = 2;

// fiber state: 0 nostack / 1 runnable / 2 executing / 3 waiting / 4 finished
const CInt STATE_WAITING = 3;

const uint E_RESULT = 1;
const uint E_CANARY = 2;
const uint E_GC = 3;
const uint E_ECHO = 4;
const uint E_MULTIFD = 5;
const uint E_WSA = 6;
const uint E_SLEEP = 7;
const uint E_EVSELECT = 8;
const uint E_CRTFD = 9;
const uint E_DNS = 10;
const uint E_DNSREV = 11;
const uint E_BATCHJ = 12;
const uint E_BLOCKIO = 13;

const usz SNAP_CAP = 64;

// echo 用例：winsock 常量 + sockaddr_in（Windows 16 字节）
const CInt AF_INET = 2;
const CInt SOCK_STREAM = 1;
const CInt SOCK_DGRAM = 2;
const CInt IPPROTO_TCP = 6;
const CInt IPPROTO_UDP = 17;
const CInt WSAEWOULDBLOCK = 10035;
const CLong FD_READ = 0x01;
const usz INVALID_SOCKET = usz::max;
const CInt AI_NUMERICHOST = 0x0004;
const usz NI_MAXHOST = 1025;
const CInt NI_NUMERICHOST = 0x02;
const CULong WSA_FLAG_OVERLAPPED = 0x01;
const CLong FIONBIO = -2147195266; // (CLong)@bitCast(u32 0x8004667e)
const CULong SIO_GET_EXTENSION_FUNCTION_POINTER = 0xC0000000 | 0x08000000 | 6;
const usz INVALID_HANDLE_VALUE = usz::max;
const uint GENERIC_WRITE = 0x40000000;
const uint CREATE_ALWAYS = 2;
const uint FILE_ATTRIBUTE_NORMAL = 0x80;

// UCRT _open_osfhandle flags（<fcntl.h>）
const CInt O_RDWR = 0x0002;
const CInt O_BINARY = 0x8000;

struct SockAddrIn
{
    ushort family;
    ushort port;
    uint addr;
    char[8] zero;
}

struct HostEnt
{
    char* h_name;
    char** h_aliases;
    CShort h_addrtype;
    CShort h_length;
    char** h_addr_list;
}

struct AddrInfo
{
    CInt ai_flags;
    CInt ai_family;
    CInt ai_socktype;
    CInt ai_protocol;
    usz ai_addrlen;
    char* ai_canonname;
    void* ai_addr;
    AddrInfo* ai_next;
}

struct AddrInfoW
{
    CInt ai_flags;
    CInt ai_family;
    CInt ai_socktype;
    CInt ai_protocol;
    usz ai_addrlen;
    Char16* ai_canonname;
    void* ai_addr;
    AddrInfoW* ai_next;
}

struct Guid
{
    uint data1;
    ushort data2;
    ushort data3;
    char[8] data4;
}

const Guid WSAID_WSARECVMSG = {
    .data1 = 0xf689d7c8,
    .data2 = 0x6f1f,
    .data3 = 0x436b,
    .data4 = { 0x8a, 0x53, 0xe5, 0x4f, 0xe3, 0x51, 0xc3, 0x22 },
};

struct SocketAddress
{
    void* lpSockaddr;
    CInt iSockaddrLength;
}

struct SocketAddressList
{
    CInt iAddressCount;
    SocketAddress[1] address;
}

alias WSARecvMsgFn = fn CInt(usz, WsaMsg*, CULong*, void*, void*);
alias ConnectByListFn = fn CInt(usz, SocketAddressList*, CULong*, SockAddrIn*,
    CULong*, SockAddrIn*, TimeVal*, void*);

struct FindData
{
    uint dwFileAttributes;
    uint[2] ftCreationTime;
    uint[2] ftLastAccessTime;
    uint[2] ftLastWriteTime;
    uint nFileSizeHigh;
    uint nFileSizeLow;
    uint dwReserved0;
    uint dwReserved1;
    char[260] cFileName;
    char[14] cAlternateFileName;
}

// Windows sockaddr_in 固定 16 字节：family(2)+port(2)+addr(4)+zero(8)
const CInt SA_LEN = 16;

fn CInt sockToFd(usz s)
{
    return (CInt)(uint)s;
}

// Windows fd_set / timeval / WSAPOLLFD（FD_SETSIZE=64，SOCKET=UINT_PTR）
const usz FD_SETSIZE = 64;
struct FdSet
{
    CUInt fd_count;
    usz[FD_SETSIZE] fd_array;
}

struct TimeVal
{
    CLong sec;
    CLong usec;
}

struct WSAPollFd
{
    usz fd;
    CShort events;
    CShort revents;
}

const CShort POLLIN = 0x0100;
const CShort POLLOUT = 0x0010;

// WsaBuf / WsaMsg（WSA 同步收发）
struct WsaBuf
{
    CULong len;
    char* buf;
}

struct WsaMsg
{
    SockAddrIn* name;
    CInt namelen;
    WsaBuf* lpBuffers;
    CULong dwBufferCount;
    WsaBuf control;
    CULong dwFlags;
}

uint g_stage = STAGE_IDLE;
uint g_gc_done = 0;
uint g_status = 0;
VoidPtr g_release = null;
uint g_sleep_done = 0;
usz g_delay_sock = INVALID_SOCKET;
uint g_delay_ms = 0;
uint g_delay_done = 0;
usz g_pipe_wr = 0;
uint g_bj_step = 0;

fn void delayedSend(void* arg)
{
    winSleep(g_delay_ms);
    char[5] msg = { 'd', 'e', 'l', 'a', 'y' };
    send(g_delay_sock, (void*)&msg[0], 5, 0);
    @atomic_store(g_delay_done, (uint)1, RELEASE);
}

fn void pipeWriter(void* arg)
{
    winSleep(g_delay_ms);
    char[5] msg = { 'p', 'i', 'p', 'e', '!' };
    uint n = 0;
    writeFile(g_pipe_wr, (void*)&msg[0], 5, &n, null);
}

// ===========================================================================
// 小工具（只在 main 线程调用）
// ===========================================================================
fn ulong nowMs()
{
    return getTickCount64();
}

fn void die(String fmt, args...) @format(0) @noreturn
{
    io::eprintf("WINPROBE FAIL: ");
    io::eprintfn(fmt, ...args);
    os::exit(1);
}

fn bool spinUntil(uint* flag, uint want, ulong timeout_ms)
{
    ulong start = nowMs();
    uint spins = 0;
    while (true)
    {
        if (@atomic_load(*flag, ACQUIRE) == want) return true;
        if (nowMs() - start > timeout_ms) return false;
        spins++;
        if ((spins & 0xFFF) == 0)
        {
            winSleep(1); // 让出 CPU，别把 machine 线程饿死
        }
    }
}

// ===========================================================================
// fiber 侧：只写原子量/通道，不打印（避免在 fiber 上下文里阻塞 io 锁）
// ===========================================================================
fn void setStatus(uint code)
{
    atomic::fetch_add(&g_status, code, ACQUIRE_RELEASE);
}

fn void fillCanary(char* buf, char seed)
{
    for (usz i = 0; i < CANARY_LEN; i++)
    {
        buf[i] = (char)(seed ^ (char)(i * 37));
    }
}

fn bool canaryOk(char* buf, char seed)
{
    for (usz i = 0; i < CANARY_LEN; i++)
    {
        if (buf[i] != (char)(seed ^ (char)(i * 37))) return false;
    }
    return true;
}

// 每帧 1KB；用栈地址派生内容，避免被优化掉，确保真的消耗栈。
fn ulong deep(uint n, ulong seed) @noinline
{
    char[1024] buf;
    ulong a = (ulong)(uptr)&buf[0];
    for (usz i = 0; i < 1024; i++)
    {
        ulong iv = (ulong)i;
        buf[i] = (char)(a ^ seed ^ ((ulong)n * 131) ^ iv);
    }
    if (n == 0)
    {
        ulong s = seed;
        for (usz i = 0; i < 1024; i++) s = s * 131 + (ulong)buf[i];
        return s;
    }
    ulong child = deep(n - 1, seed * 6364136223846793005 + 1);
    ulong s = child ^ a;
    for (usz i = 0; i < 1024; i++) s = s * 131 + (ulong)buf[i];
    return s;
}

fn void park()
{
    // 先置 READY，再阻塞到通道；main 会等 state==waiting 才继续，
    // 所以不会在 fiber 尚未真正 park 时触发 shrink GC。
    @atomic_store(g_stage, STAGE_READY, RELEASE);
    VoidPtr v = null;
    crn_hchan_recv(g_release, &v);
}

fn void workerGrow(void* arg)
{
    char[CANARY_LEN] canary;
    fillCanary(&canary[0], 0x3c);
    ulong r = deep(GROW_DEPTH, 0xA5A51234);
    park();
    if (!canaryOk(&canary[0], 0x3c)) setStatus(E_CANARY);
    @atomic_store(g_stage, STAGE_DONE, RELEASE);
}

fn void workerShrink(void* arg)
{
    char[CANARY_LEN] canary;
    fillCanary(&canary[0], 0x77);
    ulong r = deep(GROW_DEPTH, 0x13579BDF);

    // deep 已返回：此刻是本 fiber 的浅层帧；GC stop-world 会据此 shrink。
    park();

    if (!canaryOk(&canary[0], 0x77)) setStatus(E_CANARY);
    // shrink 之后栈仍应可用：再做一次较浅的递归，canary 保持完好。
    ulong r2 = deep(32, 0x2468ACE0);
    if (!canaryOk(&canary[0], 0x77)) setStatus(E_CANARY);
    @atomic_store(g_stage, STAGE_DONE, RELEASE);
}

fn void workerGc(void* arg)
{
    // 指针只放在本 fiber 栈上的 volatile slot 里；
    // 不落任何全局/静态根，否则测不到“parked fiber 栈是否被扫描”。
    VoidPtr slot = null;

    VoidPtr raw = gcMalloc(64);
    if (!raw)
    {
        setStatus(E_GC);
        park();
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
        return;
    }
    @volatile_store(slot, raw);
    char* p = (char*)raw;
    for (usz i = 0; i < 64; i++) p[i] = (char)0xA5;

    park();

    VoidPtr cur = @volatile_load(slot);
    if (!cur)
    {
        setStatus(E_GC);
    }
    else
    {
        char* q = (char*)cur;
        if (q[0] != (char)0xA5 || q[63] != (char)0xA5) setStatus(E_GC);
    }
    @atomic_store(g_stage, STAGE_DONE, RELEASE);
}

fn void overflowRec(ulong n) @noinline
{
    char[1024] buf;
    buf[0] = (char)n;
    overflowRec(n + 1);
    @volatile_store(buf[0], buf[0]); // 递归后仍用 buf：等价 Zig 的 .never_tail
}

fn void workerOverflow(void* arg)
{
    overflowRec(0); // 正常永远不返回：VEH 判定真溢出 -> ExitProcess(70)
    // 若能返回，说明溢出没被识别；让 main 以非 70 失败。
    @atomic_store(g_stage, STAGE_DONE, RELEASE);
}

fn void workerEcho(void* arg)
{
    uint rc = 0;
    defer
    {
        if (rc != 0) setStatus(rc);
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
    }

    usz listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) { rc = E_ECHO; return; }
    defer closesocket(listener);

    SockAddrIn sa = {};
    sa.family = (ushort)AF_INET;
    sa.addr = 0x0100007F; // 127.0.0.1
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_ECHO; return; }
    if (listen(listener, 1) != 0) { rc = E_ECHO; return; }

    CInt slen = SA_LEN;
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_ECHO; return; }

    usz client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET) { rc = E_ECHO; return; }
    defer close(sockToFd(client));

    if (connect(client, &sa, SA_LEN) != 0) { rc = E_ECHO; return; }

    usz accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_ECHO; return; }
    defer close(sockToFd(accepted));

    char[5] out = { 'h', 'e', 'l', 'l', 'o' };
    if (write(sockToFd(client), (void*)&out[0], 5) != 5) { rc = E_ECHO; return; }

    char[5] buf;
    usz got = 0;
    while (got < 5)
    {
        CInt r = read(sockToFd(accepted), (void*)&buf[got], (CUInt)(5 - got));
        if (r <= 0) { rc = E_ECHO; return; }
        got += (usz)r;
    }
    if (!mem::equals(&buf[0], &out[0], 5)) { rc = E_ECHO; return; }

    // UDP：sendto/recvfrom 走同一套 SOCKET 集合
    usz usrv = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (usrv == INVALID_SOCKET) { rc = E_ECHO; return; }
    defer closesocket(usrv);
    SockAddrIn usa = {};
    usa.family = (ushort)AF_INET;
    usa.addr = 0x0100007F;
    if (bind(usrv, &usa, SA_LEN) != 0) { rc = E_ECHO; return; }
    CInt ulen = SA_LEN;
    if (getsockname(usrv, &usa, &ulen) != 0) { rc = E_ECHO; return; }
    usz ucli = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (ucli == INVALID_SOCKET) { rc = E_ECHO; return; }
    defer closesocket(ucli);
    char[5] udp_out = { 'w', 'o', 'r', 'l', 'd' };
    if (sendto(ucli, (void*)&udp_out[0], 5, 0, &usa, SA_LEN) != 5) { rc = E_ECHO; return; }
    char[5] udp_buf;
    SockAddrIn from;
    CInt flen = SA_LEN;
    if (recvfrom(usrv, (void*)&udp_buf[0], 5, 0, &from, &flen) != 5) { rc = E_ECHO; return; }
    if (!mem::equals(&udp_buf[0], &udp_out[0], 5)) { rc = E_ECHO; return; }
}

fn void workerMultiFd(void* arg)
{
    uint rc = 0;
    defer
    {
        if (rc != 0) setStatus(rc);
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
    }

    usz listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) { rc = E_MULTIFD; return; }
    defer closesocket(listener);
    SockAddrIn sa = {};
    sa.family = (ushort)AF_INET;
    sa.addr = 0x0100007F;
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_MULTIFD; return; }
    if (listen(listener, 1) != 0) { rc = E_MULTIFD; return; }
    CInt slen = SA_LEN;
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_MULTIFD; return; }

    usz client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET) { rc = E_MULTIFD; return; }
    defer close(sockToFd(client));
    if (connect(client, &sa, SA_LEN) != 0) { rc = E_MULTIFD; return; }
    usz accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_MULTIFD; return; }
    defer close(sockToFd(accepted));

    // (1) 空 accepted 上 select 150ms：应真正挂起等超时，返回 0。
    FdSet rfds = {};
    rfds.fd_count = 1;
    rfds.fd_array[0] = accepted;
    TimeVal tv = { .sec = 0, .usec = 150000 };
    ulong t0 = nowMs();
    CInt n0 = select(0, &rfds, null, null, &tv);
    ulong dt = nowMs() - t0;
    if (n0 != 0) { rc = E_MULTIFD; return; }
    if (dt < 100 || dt > 5000) { rc = E_MULTIFD; return; }

    // (2) 写 hello 后，一次 select 同时等 accepted 可读 + client 可写 → 返回 2。
    char[5] out = { 'h', 'e', 'l', 'l', 'o' };
    if (write(sockToFd(client), (void*)&out[0], 5) != 5) { rc = E_MULTIFD; return; }
    FdSet r2 = {};
    r2.fd_count = 1;
    r2.fd_array[0] = accepted;
    FdSet w2 = {};
    w2.fd_count = 1;
    w2.fd_array[0] = client;
    TimeVal tv2 = { .sec = 5, .usec = 0 };
    CInt n1 = select(0, &r2, &w2, null, &tv2);
    if (n1 != 2) { rc = E_MULTIFD; return; }

    // (3) WSAPoll 两个 fd：accepted POLLIN + client POLLOUT → 返回 2。
    WSAPollFd[2] pf;
    pf[0].fd = accepted;
    pf[0].events = POLLIN;
    pf[0].revents = 0;
    pf[1].fd = client;
    pf[1].events = POLLOUT;
    pf[1].revents = 0;
    if (wsaPoll(&pf[0], 2, 5000) != 2) { rc = E_MULTIFD; return; }

    // (4) 读回 hello（数据到这一步仍未被消费）。
    char[5] buf;
    usz got = 0;
    while (got < 5)
    {
        CInt r = read(sockToFd(accepted), (void*)&buf[got], (CUInt)(5 - got));
        if (r <= 0) { rc = E_MULTIFD; return; }
        got += (usz)r;
    }
    if (!mem::equals(&buf[0], &out[0], 5)) { rc = E_MULTIFD; return; }
}

fn void workerWsa(void* arg)
{
    uint rc = 0;
    defer
    {
        if (rc != 0) setStatus(rc);
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
    }

    // TCP：监听用 WSASocketA，客户端用 WSASocketW（两者都应登记进 SOCKET 集合）。
    usz listener = wsaSocketA(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, 0);
    if (listener == INVALID_SOCKET) { rc = E_WSA; return; }
    defer closesocket(listener);
    SockAddrIn sa = {};
    sa.family = (ushort)AF_INET;
    sa.addr = 0x0100007F;
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_WSA; return; }
    if (listen(listener, 1) != 0) { rc = E_WSA; return; }
    CInt slen = SA_LEN;
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_WSA; return; }

    usz client = wsaSocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, 0);
    if (client == INVALID_SOCKET) { rc = E_WSA; return; }
    defer closesocket(client);
    if (connect(client, &sa, SA_LEN) != 0) { rc = E_WSA; return; }
    usz accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_WSA; return; }
    defer closesocket(accepted);

    // WSASend / WSARecv（同步、非 overlapped）
    char[5] out = { 'h', 'e', 'l', 'l', 'o' };
    WsaBuf[1] sbuf;
    sbuf[0].len = 5;
    sbuf[0].buf = &out[0];
    CULong nsent = 0;
    if (wsaSend(client, &sbuf[0], 1, &nsent, 0, null, null) != 0) { rc = E_WSA; return; }
    if (nsent != 5) { rc = E_WSA; return; }

    char[5] in;
    usz got = 0;
    while (got < 5)
    {
        WsaBuf[1] rbuf;
        rbuf[0].len = (CULong)(5 - got);
        rbuf[0].buf = &in[got];
        CULong nread = 0;
        CULong rflags = 0;
        if (wsaRecv(accepted, &rbuf[0], 1, &nread, &rflags, null, null) != 0) { rc = E_WSA; return; }
        if (nread == 0) { rc = E_WSA; return; }
        got += (usz)nread;
    }
    if (!mem::equals(&in[0], &out[0], 5)) { rc = E_WSA; return; }

    // WSAConnect / WSAAccept（同步；QoS 与条件回调全空）
    usz client2 = wsaSocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, 0);
    if (client2 == INVALID_SOCKET) { rc = E_WSA; return; }
    defer closesocket(client2);
    if (wsaConnect(client2, &sa, SA_LEN, null, null, null, null) != 0) { rc = E_WSA; return; }
    usz accepted2 = wsaAccept(listener, null, null, null, 0);
    if (accepted2 == INVALID_SOCKET) { rc = E_WSA; return; }
    defer closesocket(accepted2);

    char[5] out2 = { 'w', 's', 'a', 'c', 'p' };
    WsaBuf[1] sbuf2;
    sbuf2[0].len = 5;
    sbuf2[0].buf = &out2[0];
    CULong nsent2 = 0;
    if (wsaSend(client2, &sbuf2[0], 1, &nsent2, 0, null, null) != 0) { rc = E_WSA; return; }
    if (nsent2 != 5) { rc = E_WSA; return; }

    char[5] in2;
    usz got2 = 0;
    while (got2 < 5)
    {
        WsaBuf[1] rbuf2;
        rbuf2[0].len = (CULong)(5 - got2);
        rbuf2[0].buf = &in2[got2];
        CULong nread2 = 0;
        CULong rflags2 = 0;
        if (wsaRecv(accepted2, &rbuf2[0], 1, &nread2, &rflags2, null, null) != 0) { rc = E_WSA; return; }
        if (nread2 == 0) { rc = E_WSA; return; }
        got2 += (usz)nread2;
    }
    if (!mem::equals(&in2[0], &out2[0], 5)) { rc = E_WSA; return; }

    // UDP：WSASendTo / WSARecvFrom
    usz usrv = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (usrv == INVALID_SOCKET) { rc = E_WSA; return; }
    defer closesocket(usrv);
    SockAddrIn usa = {};
    usa.family = (ushort)AF_INET;
    usa.addr = 0x0100007F;
    if (bind(usrv, &usa, SA_LEN) != 0) { rc = E_WSA; return; }
    CInt ulen = SA_LEN;
    if (getsockname(usrv, &usa, &ulen) != 0) { rc = E_WSA; return; }

    usz ucli = wsaSocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, null, 0, 0);
    if (ucli == INVALID_SOCKET) { rc = E_WSA; return; }
    defer closesocket(ucli);
    char[5] udp_out = { 'w', 'o', 'r', 'l', 'd' };
    WsaBuf[1] usbuf;
    usbuf[0].len = 5;
    usbuf[0].buf = &udp_out[0];
    CULong usent = 0;
    if (wsaSendTo(ucli, &usbuf[0], 1, &usent, 0, &usa, SA_LEN, null, null) != 0) { rc = E_WSA; return; }
    if (usent != 5) { rc = E_WSA; return; }

    char[5] udp_in;
    WsaBuf[1] urbuf;
    urbuf[0].len = 5;
    urbuf[0].buf = &udp_in[0];
    CULong uren = 0;
    CULong urflags = 0;
    SockAddrIn from;
    CInt flen = SA_LEN;
    if (wsaRecvFrom(usrv, &urbuf[0], 1, &uren, &urflags, &from, &flen, null, null) != 0) { rc = E_WSA; return; }
    if (uren != 5) { rc = E_WSA; return; }
    if (!mem::equals(&udp_in[0], &udp_out[0], 5)) { rc = E_WSA; return; }

    // WSASendMsg（UDP，同步）
    char[5] msg_out = { 'm', 's', 'g', '!', '!' };
    WsaBuf[1] mbuf;
    mbuf[0].len = 5;
    mbuf[0].buf = &msg_out[0];
    WsaMsg msg;
    msg.name = &usa;
    msg.namelen = SA_LEN;
    msg.lpBuffers = &mbuf[0];
    msg.dwBufferCount = 1;
    msg.control.len = 0;
    msg.control.buf = null;
    msg.dwFlags = 0;
    CULong msent = 0;
    if (wsaSendMsg(ucli, &msg, 0, &msent, null, null) != 0) { rc = E_WSA; return; }
    if (msent != 5) { rc = E_WSA; return; }

    char[5] msg_in;
    CInt mflen = SA_LEN;
    if (recvfrom(usrv, (void*)&msg_in[0], 5, 0, &from, &mflen) != 5) { rc = E_WSA; return; }
    if (!mem::equals(&msg_in[0], &msg_out[0], 5)) { rc = E_WSA; return; }
}

fn void workerSleep(void* arg)
{
    uint rc = 0;
    defer
    {
        if (rc != 0) setStatus(rc);
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
    }

    // 通过 POSIX 名字 usleep 进入：mingw 内部转调 Sleep，验证 hook 后是让出
    // fiber 而不是阻塞 machine 线程。时长留够 main 侧观察到 waiting。
    ulong t0 = nowMs();
    usleep(1000000);
    ulong dt = nowMs() - t0;
    if (dt < 900) { rc = E_SLEEP; return; }
    @atomic_store(g_sleep_done, (uint)1, RELEASE);
}

fn void workerEvSelect(void* arg)
{
    uint rc = 0;
    defer
    {
        if (rc != 0) setStatus(rc);
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
    }

    usz listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) { rc = E_EVSELECT; return; }
    defer closesocket(listener);
    SockAddrIn sa = {};
    sa.family = (ushort)AF_INET;
    sa.addr = 0x0100007F;
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_EVSELECT; return; }
    if (listen(listener, 1) != 0) { rc = E_EVSELECT; return; }
    CInt slen = SA_LEN;
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_EVSELECT; return; }

    usz client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET) { rc = E_EVSELECT; return; }
    defer closesocket(client);
    if (connect(client, &sa, SA_LEN) != 0) { rc = E_EVSELECT; return; }
    usz accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_EVSELECT; return; }
    defer closesocket(accepted);

    void* ev = wsaCreateEvent();
    if (!ev) { rc = E_EVSELECT; return; }
    defer wsaCloseEvent(ev);
    if (wsaEventSelect(accepted, ev, FD_READ) != 0) { rc = E_EVSELECT; return; }

    // WSAEventSelect 隐式把 socket 置非阻塞：无数据时 recv 必须立即
    // WSAEWOULDBLOCK，而不是被 detour 挂起等数据。
    char[1] b;
    ulong t0 = nowMs();
    CInt rv = recv(accepted, (void*)&b[0], 1, 0);
    ulong dt = nowMs() - t0;
    if (rv != -1) { rc = E_EVSELECT; return; }
    if (wsaGetLastError() != WSAEWOULDBLOCK) { rc = E_EVSELECT; return; }
    if (dt > 500) { rc = E_EVSELECT; return; }
}

// 收集器 fiber：在已注册 GC 的 fiber 线程上跑 stop-world GC。
// arg!=null 时，GC 之后用同尺寸块覆盖可能被回收的 64B 槽位，
// 若对象真的被回收，worker 的悬垂指针会读到 0x5A 而不是 0xA5。
fn void collector(void* arg)
{
    gcCollect();
    if (arg)
    {
        for (usz i = 0; i < 2048; i++)
        {
            VoidPtr q = gcMalloc(64);
            if (!q) break;
            char* b = (char*)q;
            for (usz j = 0; j < 64; j++) b[j] = (char)0x5A;
        }
    }
    @atomic_store(g_gc_done, (uint)1, RELEASE);
}

fn void releaser(void* arg)
{
    VoidPtr dummy = (VoidPtr)0x1000;
    crn_hchan_send(g_release, dummy);
}

// ===========================================================================
// main 侧：编排 / 校验 / 打印
// ===========================================================================
fn CInt postWorker(WorkerFn cb, usz stksz)
{
    @atomic_store(g_stage, STAGE_IDLE, RELEASE);
    @atomic_store(g_status, (uint)0, RELEASE);
    CInt id = stksz == 0
        ? crn_post(cb, null)
        : crn_post_sized(cb, null, stksz);
    if (id <= 0) die("crn_post 返回 %d", id);
    return id;
}

// 等到目标 fiber 进入 waiting 且从快照拿到它的字段。
fn bool waitForParked(CInt id, ulong timeout_ms, FiberInfo* out)
{
    ulong start = nowMs();
    FiberInfo[SNAP_CAP] buf;
    uint spins = 0;
    while (nowMs() - start <= timeout_ms)
    {
        CInt n = crn_get_fibers(&buf[0], (CInt)SNAP_CAP);
        if (n > 0)
        {
            usz lim = (usz)n;
            if (lim > SNAP_CAP) lim = SNAP_CAP;
            for (usz i = 0; i < lim; i++)
            {
                if (buf[i].id == id && buf[i].state == STATE_WAITING)
                {
                    *out = buf[i];
                    return true;
                }
            }
        }
        spins++;
        if ((spins & 0xFFF) == 0)
        {
            winSleep(1);
        }
    }
    return false;
}

fn void runCollector(bool want_noise)
{
    @atomic_store(g_gc_done, (uint)0, RELEASE);
    VoidPtr arg = want_noise ? (VoidPtr)0x1000 : null;
    CInt id = crn_post(&collector, arg);
    if (id <= 0) die("post collector 返回 %d", id);
    if (!spinUntil(&g_gc_done, 1, 120000)) die("GC 未完成");
}

fn void releaseAndWait()
{
    CInt rid = crn_post(&releaser, null);
    if (rid <= 0) die("post releaser 返回 %d", rid);
    if (!spinUntil(&g_stage, STAGE_DONE, 120000)) die("worker 未在超时内结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("worker 校验失败 code=%d", st);
}

fn void caseGrow()
{
    CInt id = postWorker(&workerGrow, GROW_STK);
    FiberInfo fi;
    if (!waitForParked(id, 60000, &fi)) die("grow worker 未 park");
    io::eprintfn(
        "WINPROBE grow: id=%d stksz=%d peak=%d initial=%d",
        id, fi.stksz, fi.used_stksz, GROW_STK);
    // 方向：grow 后峰值必须超过初始可用栈。
    if (fi.used_stksz <= GROW_STK + 4096)
    {
        die("未见 grow：peak=%d 未超过 initial=%d", fi.used_stksz, GROW_STK);
    }
    releaseAndWait();
    io::eprintfn("WINPROBE grow: PASS (peak>%d, canary ok)", GROW_STK);
}

fn void caseShrink()
{
    CInt id = postWorker(&workerShrink, GROW_STK);
    FiberInfo fi;
    if (!waitForParked(id, 60000, &fi)) die("shrink worker 未 park");
    io::eprintfn(
        "WINPROBE shrink: id=%d stksz=%d peak=%d initial=%d",
        id, fi.stksz, fi.used_stksz, GROW_STK);
    io::eprintfn(
        "WINPROBE shrink: note=方向以 stderr 'crn stack shrink' 日志为准（runner grep）");
    runCollector(false); // GC stop-world 里对 parked fiber 做 shrink
    releaseAndWait();
    io::eprintfn("WINPROBE shrink: PASS (resumed, canary ok, stack still usable)");
}

fn void caseGc()
{
    CInt id = postWorker(&workerGc, 0);
    FiberInfo fi;
    if (!waitForParked(id, 60000, &fi)) die("gc worker 未 park");
    runCollector(true);
    releaseAndWait();
    io::eprintfn("WINPROBE gc: PASS (parked-fiber 根在 GC 后仍存活)");
}

fn void caseEcho()
{
    CInt ready = crn_win_hook_ready();
    CInt errs = crn_win_hook_errs();
    if (ready <= 0) die("未安装任何 hook (ready=%d)", ready);
    if (errs != 0) die("hook 安装失败 errs=%d", errs);
    postWorker(&workerEcho, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("echo worker 未结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("echo 校验失败 code=%d", st);
    CLong hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0");
    io::eprintfn("WINPROBE echo: PASS (hooks=%d, hits=%d)", ready, hits);
}

fn void caseMultiFd()
{
    CInt ready = crn_win_hook_ready();
    CInt errs = crn_win_hook_errs();
    if (ready < 15) die("select/WSAPoll 未装上 (hooks=%d)", ready);
    if (errs != 0) die("hook 安装失败 errs=%d", errs);
    postWorker(&workerMultiFd, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("multifd worker 未结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("multifd 校验失败 code=%d", st);
    CLong hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0");
    io::eprintfn("WINPROBE multifd: PASS (hooks=%d, hits=%d)", ready, hits);
}

fn void caseWsa()
{
    CInt ready = crn_win_hook_ready();
    CInt errs = crn_win_hook_errs();
    if (ready < 28) die("WSAConnect/WSAAccept hook 未装齐 (hooks=%d)", ready);
    if (errs != 0) die("hook 安装失败 errs=%d", errs);
    postWorker(&workerWsa, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("wsa worker 未结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("wsa 校验失败 code=%d", st);
    CLong hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0");
    io::eprintfn("WINPROBE wsa: PASS (hooks=%d, hits=%d)", ready, hits);
}

fn void caseSleep()
{
    CInt ready = crn_win_hook_ready();
    CInt errs = crn_win_hook_errs();
    if (ready < 26) die("Sleep hook 未装齐 (hooks=%d)", ready);
    if (errs != 0) die("hook 安装失败 errs=%d", errs);
    @atomic_store(g_sleep_done, (uint)0, RELEASE);
    CInt id = postWorker(&workerSleep, 0);
    FiberInfo fi;
    if (!waitForParked(id, 700, &fi)) die("Sleep 期间 fiber 未进入 waiting");
    if (@atomic_load(g_sleep_done, ACQUIRE) != 0) die("Sleep 提前结束，未观察到挂起");
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("sleep worker 未结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("sleep 校验失败 code=%d", st);
    if (@atomic_load(g_sleep_done, ACQUIRE) == 0) die("Sleep 未完成");
    CLong hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0");
    io::eprintfn("WINPROBE sleep: PASS (hooks=%d, hits=%d)", ready, hits);
}

fn void caseEvSelect()
{
    CInt ready = crn_win_hook_ready();
    CInt errs = crn_win_hook_errs();
    if (ready < 26) die("WSAEventSelect hook 未装齐 (hooks=%d)", ready);
    if (errs != 0) die("hook 安装失败 errs=%d", errs);
    postWorker(&workerEvSelect, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("evselect worker 未结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("evselect 校验失败 code=%d", st);
    CLong hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0");
    io::eprintfn("WINPROBE evselect: PASS (hooks=%d, hits=%d)", ready, hits);
}

fn void workerCrtFd(void* arg)
{
    uint rc = 0;
    defer
    {
        if (rc != 0) setStatus(rc);
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
    }

    // 建一对已连接的 TCP socket。
    usz listener = wsaSocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, 0);
    if (listener == INVALID_SOCKET) { rc = E_CRTFD; return; }
    defer closesocket(listener);
    SockAddrIn sa = {};
    sa.family = (ushort)AF_INET;
    sa.addr = 0x0100007F;
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_CRTFD; return; }
    if (listen(listener, 1) != 0) { rc = E_CRTFD; return; }
    CInt slen = SA_LEN;
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_CRTFD; return; }

    usz client = wsaSocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, 0);
    if (client == INVALID_SOCKET) { rc = E_CRTFD; return; }
    if (connect(client, &sa, SA_LEN) != 0) { rc = E_CRTFD; return; }
    usz accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_CRTFD; return; }

    // 句柄所有权转给 CRT fd，由 close(cfd)/close(d2) 回收，故此处不再 closesocket。
    CInt cfd = _open_osfhandle((iptr)client, O_RDWR | O_BINARY);
    if (cfd < 0) { rc = E_CRTFD; return; }
    CInt afd = _open_osfhandle((iptr)accepted, O_RDWR | O_BINARY);
    if (afd < 0) { close(cfd); rc = E_CRTFD; return; }

    // write(cfd) -> read(afd)
    char[5] out = { 'c', 'r', 't', 'f', 'd' };
    if (write(cfd, (void*)&out[0], 5) != 5) { rc = E_CRTFD; return; }
    char[5] in;
    usz got = 0;
    while (got < 5)
    {
        CInt r = read(afd, (void*)&in[got], (CUInt)(5 - got));
        if (r <= 0) { rc = E_CRTFD; return; }
        got += (usz)r;
    }
    if (!mem::equals(&in[0], &out[0], 5)) { rc = E_CRTFD; return; }

    // _dup：新 fd 仍指向 client
    CInt d = _dup(cfd);
    if (d < 0) { rc = E_CRTFD; return; }
    char[5] out2 = { 'd', 'u', 'p', 'f', 'd' };
    if (write(d, (void*)&out2[0], 5) != 5) { rc = E_CRTFD; return; }
    char[5] in2;
    usz got2 = 0;
    while (got2 < 5)
    {
        CInt r = read(afd, (void*)&in2[got2], (CUInt)(5 - got2));
        if (r <= 0) { rc = E_CRTFD; return; }
        got2 += (usz)r;
    }
    if (!mem::equals(&in2[0], &out2[0], 5)) { rc = E_CRTFD; return; }

    // _dup2：把 afd 复制到 d2 后再从 d2 读
    CInt d2 = _dup(afd);
    if (d2 < 0) { rc = E_CRTFD; return; }
    if (_dup2(afd, d2) < 0) { rc = E_CRTFD; return; }
    char[5] out3 = { 'd', 'u', 'p', '2', 'x' };
    if (write(cfd, (void*)&out3[0], 5) != 5) { rc = E_CRTFD; return; }
    char[5] in3;
    usz got3 = 0;
    while (got3 < 5)
    {
        CInt r = read(d2, (void*)&in3[got3], (CUInt)(5 - got3));
        if (r <= 0) { rc = E_CRTFD; return; }
        got3 += (usz)r;
    }
    if (!mem::equals(&in3[0], &out3[0], 5)) { rc = E_CRTFD; return; }

    // 每个底层 socket 只 close 一个 fd（CRT dup 共享同一 HANDLE，避免二次关闭）
    close(d2);
    close(cfd);
}

fn void caseCrtFd()
{
    CInt ready = crn_win_hook_ready();
    CInt errs = crn_win_hook_errs();
    if (ready < 31) die("CRT fd hook 未装齐 (hooks=%d)", ready);
    if (errs != 0) die("hook 安装失败 errs=%d", errs);
    postWorker(&workerCrtFd, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("crtfd worker 未结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("crtfd 校验失败 code=%d", st);
    CLong hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0");
    io::eprintfn("WINPROBE crtfd: PASS (hooks=%d, hits=%d)", ready, hits);
}

fn void workerDns(void* arg)
{
    uint rc = 0;
    defer
    {
        if (rc != 0) setStatus(rc);
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
    }

    // 1) getaddrinfo/freeaddrinfo 同步透传：系统分配、系统释放，成对回收
    AddrInfo* res = null;
    AddrInfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST;
    if (getaddrinfo("127.0.0.1", null, &hints, &res) != 0) { rc = E_DNS; return; }
    AddrInfo* ai = res;
    if (!ai) { rc = E_DNS; return; }
    if (ai.ai_family != AF_INET || !ai.ai_addr) { freeaddrinfo(ai); rc = E_DNS; return; }
    // ai_addr 只保证指向 sockaddr_in，不保证 4 字节对齐（wine 下可能是 2 字节）；
    // 按字节读取 sin_addr（偏移 4 = family 2 + port 2），避免对齐敏感的结构体访问。
    char* sa_bytes = (char*)ai.ai_addr;
    if (sa_bytes[4] != 0x7F || sa_bytes[5] != 0x00 ||
        sa_bytes[6] != 0x00 || sa_bytes[7] != 0x01)
    {
        freeaddrinfo(ai);
        rc = E_DNS;
        return;
    }
    freeaddrinfo(ai);

    // 2) gethostbyname：fiber 内用 det_getaddrinfo 解析后填 fiber 私有 hostent
    HostEnt* he = gethostbyname("127.0.0.1");
    if (!he) { rc = E_DNS; return; }
    if (he.h_addrtype != AF_INET) { rc = E_DNS; return; }
    if (he.h_length != 4) { rc = E_DNS; return; }
    char** list = he.h_addr_list;
    if (!list) { rc = E_DNS; return; }
    char* a0 = list[0];
    if (!a0) { rc = E_DNS; return; }
    if (a0[0] != 0x7F || a0[1] != 0x00 || a0[2] != 0x00 || a0[3] != 0x01) { rc = E_DNS; return; }
    if (!he.h_name || he.h_name[0] == 0) { rc = E_DNS; return; }
}

fn void caseDns()
{
    CInt ready = crn_win_hook_ready();
    CInt errs = crn_win_hook_errs();
    if (ready < 34) die("DNS hook 未装齐 (hooks=%d)", ready);
    if (errs != 0) die("hook 安装失败 errs=%d", errs);
    postWorker(&workerDns, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("dns worker 未结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("dns 校验失败 code=%d", st);
    CLong hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0");
    io::eprintfn("WINPROBE dns: PASS (hooks=%d, hits=%d)", ready, hits);
}

fn void workerDnsRev(void* arg)
{
    uint rc = 0;
    defer
    {
        if (rc != 0) setStatus(rc);
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
    }

    // 1) GetAddrInfoW 纯透传：数字地址 + AI_NUMERICHOST 同步完成，FreeAddrInfoW 回收
    AddrInfoW* resw = null;
    AddrInfoW hw = {};
    hw.ai_family = AF_INET;
    hw.ai_socktype = SOCK_STREAM;
    hw.ai_flags = AI_NUMERICHOST;
    Char16* node_w = @wstring("127.0.0.1");
    if (getAddrInfoW(node_w, null, &hw, &resw) != 0) { rc = E_DNSREV; return; }
    AddrInfoW* aw = resw;
    if (!aw) { rc = E_DNSREV; return; }
    if (aw.ai_family != AF_INET || !aw.ai_addr) { freeAddrInfoW(aw); rc = E_DNSREV; return; }
    char* wb = (char*)aw.ai_addr;
    if (wb[4] != 0x7F || wb[5] != 0x00 || wb[6] != 0x00 || wb[7] != 0x01)
    {
        freeAddrInfoW(aw);
        rc = E_DNSREV;
        return;
    }
    freeAddrInfoW(aw);

    // 2) gethostbyaddr：离线 wine 下反向解析可能失败；非 NULL 时校验 fiber 私有副本结构
    char[4] ip4 = { 0x7F, 0x00, 0x00, 0x01 };
    HostEnt* h = gethostbyaddr(&ip4[0], 4, AF_INET);
    if (h)
    {
        if (h.h_addrtype != AF_INET) { rc = E_DNSREV; return; }
        if (h.h_length != 4) { rc = E_DNSREV; return; }
        char** hl = h.h_addr_list;
        if (!hl) { rc = E_DNSREV; return; }
        char* a0 = hl[0];
        if (!a0) { rc = E_DNSREV; return; }
        if (a0[0] != 0x7F || a0[1] != 0x00 || a0[2] != 0x00 || a0[3] != 0x01) { rc = E_DNSREV; return; }
        if (!h.h_name) { rc = E_DNSREV; return; }
    }

    // 3) getnameinfo 纯透传：NI_NUMERICHOST 离线可算，校验写回调用方缓冲
    SockAddrIn sa = {};
    sa.family = AF_INET;
    sa.addr = 0x0100007F; // 127.0.0.1
    char[NI_MAXHOST] nbuf = {};
    if (getnameinfo(&sa, SA_LEN, &nbuf[0], (CULong)NI_MAXHOST, null, 0, NI_NUMERICHOST) != 0) { rc = E_DNSREV; return; }
    if (nbuf[0:9] != "127.0.0.1") { rc = E_DNSREV; return; }

    // 4) GetNameInfoW 纯透传：同上，宽字符缓冲
    Char16[NI_MAXHOST] wbuf = {};
    if (getNameInfoW(&sa, SA_LEN, &wbuf[0], (CULong)NI_MAXHOST, null, 0, NI_NUMERICHOST) != 0) { rc = E_DNSREV; return; }
    Char16[] wwant = @char16("127.0.0.1");
    for (usz wi = 0; wi < wwant.len; wi++)
    {
        if (wbuf[wi] != wwant[wi]) { rc = E_DNSREV; return; }
    }
}

fn void caseDnsRev()
{
    CInt ready = crn_win_hook_ready();
    CInt errs = crn_win_hook_errs();
    // wine 的 ws2_32 只导出 GetAddrInfoExW（无 A 版），因此最低 41 个；
    // 真 Windows 会多装 GetAddrInfoExA，达到 42。
    if (ready < 41) die("DNS rev hook 未装齐 (hooks=%d)", ready);
    if (errs != 0) die("hook 安装失败 errs=%d", errs);
    postWorker(&workerDnsRev, 0);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("dnsrev worker 未结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("dnsrev 校验失败 code=%d", st);
    CLong hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0");
    io::eprintfn("WINPROBE dnsrev: PASS (hooks=%d, hits=%d)", ready, hits);
}

fn void setBlocking(usz s)
{
    CULong zero = 0;
    ioctlsocket(s, FIONBIO, &zero);
}

fn void workerBatchJ(void* arg)
{
    uint rc = 0;
    defer
    {
        if (rc != 0) setStatus(rc);
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
    }

    // 监听 socket 用 WSA_FLAG_OVERLAPPED，accept 出来的 socket 才能取 WSARecvMsg。
    @atomic_store(g_bj_step, (uint)1, RELEASE);
    usz listener = wsaSocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, WSA_FLAG_OVERLAPPED);
    if (listener == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer closesocket(listener);
    SockAddrIn sa = {};
    sa.family = (ushort)AF_INET;
    sa.addr = 0x0100007F;
    @atomic_store(g_bj_step, (uint)2, RELEASE);
    if (bind(listener, &sa, SA_LEN) != 0) { rc = E_BATCHJ; return; }
    @atomic_store(g_bj_step, (uint)3, RELEASE);
    if (listen(listener, 1) != 0) { rc = E_BATCHJ; return; }
    CInt slen = SA_LEN;
    @atomic_store(g_bj_step, (uint)4, RELEASE);
    if (getsockname(listener, &sa, &slen) != 0) { rc = E_BATCHJ; return; }
    ushort port_host = (ushort)((sa.port << 8) | (sa.port >> 8));
    char[8] pbuf = {};
    usz plen = 0;
    ushort pv = port_host;
    if (pv == 0)
    {
        pbuf[0] = '0';
        plen = 1;
    }
    else
    {
        char[8] tmp;
        usz tn = 0;
        while (pv > 0)
        {
            tmp[tn] = (char)('0' + pv % 10);
            tn++;
            pv /= 10;
        }
        while (plen < tn)
        {
            pbuf[plen] = tmp[tn - 1 - plen];
            plen++;
        }
    }
    pbuf[plen] = 0;
    char* portstr = &pbuf[0];

    // WSAConnectByNameA（A 版）
    @atomic_store(g_bj_step, (uint)5, RELEASE);
    usz client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer closesocket(client);
    setBlocking(client); // ByName 官方要求阻塞语义
    CULong llen = SA_LEN;
    CULong rlen = SA_LEN;
    SockAddrIn laddr = {};
    SockAddrIn raddr = {};
    @atomic_store(g_bj_step, (uint)6, RELEASE);
    if (wsaConnectByNameA(client, "127.0.0.1", portstr,
        &llen, &laddr, &rlen, &raddr, null, null) == 0) { rc = E_BATCHJ; return; }
    @atomic_store(g_bj_step, (uint)7, RELEASE);
    if (rlen < SA_LEN) { rc = E_BATCHJ; return; }
    @atomic_store(g_bj_step, (uint)8, RELEASE);
    if (raddr.family != AF_INET || raddr.addr != 0x0100007F) { rc = E_BATCHJ; return; }

    @atomic_store(g_bj_step, (uint)9, RELEASE);
    usz accepted = accept(listener, null, null);
    if (accepted == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer closesocket(accepted);

    // WSARecvEx：另一 fiber 延迟 200ms 再发；若收包占住 machine 线程就会卡死。
    g_delay_sock = client;
    g_delay_ms = 200;
    @atomic_store(g_delay_done, (uint)0, RELEASE);
    if (crn_post(&delayedSend, null) <= 0) { rc = E_BATCHJ; return; }
    char[5] exbuf;
    CInt exflags = 0;
    @atomic_store(g_bj_step, (uint)10, RELEASE);
    ulong t0 = nowMs();
    CInt exrv = wsaRecvEx(accepted, &exbuf[0], 5, &exflags);
    CInt exerr = wsaGetLastError();
    ulong dt = nowMs() - t0;
    if (exrv == 5)
    {
        if (dt < 150) { @atomic_store(g_bj_step, (uint)102, RELEASE); rc = E_BATCHJ; return; }
        @atomic_store(g_bj_step, (uint)11, RELEASE);
        if (exbuf[0:5] != "delay") { rc = E_BATCHJ; return; }
    }
    else if (exrv == -1 && exerr == 0)
    {
        // wine 的 mswsock!WSARecvEx 是未实现 stub：固定返回 -1 且不设错误。
        io::eprintfn("WINPROBE batchj: WSARecvEx stub(-1,err=0)，跳过（wine 平台差异）");
    }
    else
    {
        @atomic_store(g_bj_step, (uint)101, RELEASE); rc = E_BATCHJ; return;
    }
    // 等延迟发送完成，避免复用 g_delay_* 时把数据发到下一对 socket。
    if (!spinUntil(&g_delay_done, 1, 5000)) { @atomic_store(g_bj_step, (uint)104, RELEASE); rc = E_BATCHJ; return; }

    // 第二对 socket 专用于 WSARecvMsg（避免 WSARecvEx stub 遗留的数据）。
    @atomic_store(g_bj_step, (uint)12, RELEASE);
    usz l2 = wsaSocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, null, 0, WSA_FLAG_OVERLAPPED);
    if (l2 == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer closesocket(l2);
    SockAddrIn sa2 = {};
    sa2.family = (ushort)AF_INET;
    sa2.addr = 0x0100007F;
    if (bind(l2, &sa2, SA_LEN) != 0) { rc = E_BATCHJ; return; }
    if (listen(l2, 1) != 0) { rc = E_BATCHJ; return; }
    CInt sl2 = SA_LEN;
    if (getsockname(l2, &sa2, &sl2) != 0) { rc = E_BATCHJ; return; }
    usz c2 = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c2 == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer closesocket(c2);
    if (connect(c2, &sa2, SA_LEN) != 0) { rc = E_BATCHJ; return; }
    usz a2 = accept(l2, null, null);
    if (a2 == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer closesocket(a2);

    // WSARecvMsg：经 WSAIoctl 取址（detour 应换成本进程的可挂起版本）。
    VoidPtr msgfn_raw = null;
    CULong got = 0;
    Guid wsaid = WSAID_WSARECVMSG;
    @atomic_store(g_bj_step, (uint)13, RELEASE);
    if (wsaIoctl(a2, SIO_GET_EXTENSION_FUNCTION_POINTER,
        &wsaid, (CULong)$Typeof(wsaid)::size,
        &msgfn_raw, (CULong)$Typeof(msgfn_raw)::size, &got, null, null) == 0 && msgfn_raw)
    {
        WSARecvMsgFn msgfn = (WSARecvMsgFn)msgfn_raw;
        g_delay_sock = c2;
        g_delay_ms = 200;
        @atomic_store(g_delay_done, (uint)0, RELEASE);
        if (crn_post(&delayedSend, null) <= 0) { rc = E_BATCHJ; return; }
        char[5] mb;
        WsaBuf[1] mbuf;
        mbuf[0].len = 5;
        mbuf[0].buf = &mb[0];
        WsaMsg msg;
        msg.name = null;
        msg.namelen = 0;
        msg.lpBuffers = &mbuf[0];
        msg.dwBufferCount = 1;
        msg.control.len = 0;
        msg.control.buf = null;
        msg.dwFlags = 0;
        CULong nread = 0;
        @atomic_store(g_bj_step, (uint)14, RELEASE);
        ulong t1 = nowMs();
        CInt rv = msgfn(a2, &msg, &nread, null, null);
        ulong dt1 = nowMs() - t1;
        if (rv != 0 || nread != 5 || dt1 < 150) { rc = E_BATCHJ; return; }
        @atomic_store(g_bj_step, (uint)20, RELEASE);
        if (mb[0:5] != "delay") { rc = E_BATCHJ; return; }
    }
    else
    {
        io::eprintfn("WINPROBE batchj: WSARecvMsg 扩展不可用，跳过（平台差异）");
    }
    if (!spinUntil(&g_delay_done, 1, 5000)) { @atomic_store(g_bj_step, (uint)105, RELEASE); rc = E_BATCHJ; return; }

    // WSAConnectByNameW（W 版）
    @atomic_store(g_bj_step, (uint)15, RELEASE);
    usz clientw = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (clientw == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    defer closesocket(clientw);
    setBlocking(clientw);
    Char16[8] wport = {};
    usz wi = 0;
    for (usz k = 0; k < plen; k++)
    {
        wport[wi] = (Char16)pbuf[k];
        wi++;
    }
    wport[wi] = 0;
    Char16* wnode = @wstring("127.0.0.1");
    CULong llen2 = SA_LEN;
    CULong rlen2 = SA_LEN;
    SockAddrIn laddr2 = {};
    SockAddrIn raddr2 = {};
    @atomic_store(g_bj_step, (uint)16, RELEASE);
    if (wsaConnectByNameW(clientw, wnode, &wport[0],
        &llen2, &laddr2, &rlen2, &raddr2, null, null) == 0) { rc = E_BATCHJ; return; }
    @atomic_store(g_bj_step, (uint)17, RELEASE);
    if (raddr2.family != AF_INET || raddr2.addr != 0x0100007F) { rc = E_BATCHJ; return; }
    @atomic_store(g_bj_step, (uint)18, RELEASE);
    usz accepted2 = accept(listener, null, null);
    if (accepted2 == INVALID_SOCKET) { rc = E_BATCHJ; return; }
    closesocket(accepted2);

    // WSAConnectByList：wine 无此导出，动态解析；缺失时跳过（真 Windows 会测到）。
    Char16* ws2dll = @wstring("ws2_32.dll");
    void* hm = getModuleHandleW(ws2dll);
    if (hm)
    {
        void* p = getProcAddress(hm, "WSAConnectByList");
        if (p)
        {
            ConnectByListFn listfn = (ConnectByListFn)p;
            usz clientl = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (clientl == INVALID_SOCKET) { rc = E_BATCHJ; return; }
            defer closesocket(clientl);
            setBlocking(clientl);
            SockAddrIn sa_remote = sa;
            SocketAddressList sal;
            sal.iAddressCount = 1;
            sal.address[0].lpSockaddr = &sa_remote;
            sal.address[0].iSockaddrLength = SA_LEN;
            CULong llen3 = SA_LEN;
            CULong rlen3 = SA_LEN;
            SockAddrIn laddr3 = {};
            SockAddrIn raddr3 = {};
            @atomic_store(g_bj_step, (uint)19, RELEASE);
            if (listfn(clientl, &sal, &llen3, &laddr3, &rlen3, &raddr3, null, null) == 0)
            {
                rc = E_BATCHJ;
                return;
            }
            @atomic_store(g_bj_step, (uint)20, RELEASE);
            usz accepted3 = accept(listener, null, null);
            if (accepted3 == INVALID_SOCKET) { rc = E_BATCHJ; return; }
            closesocket(accepted3);
        }
        else
        {
            io::eprintfn("WINPROBE batchj: WSAConnectByList 不可用，跳过（平台差异）");
        }
    }
}

fn void caseBatchJ()
{
    CInt ready = crn_win_hook_ready();
    CInt errs = crn_win_hook_errs();
    // wine：ByNameA/W + WSAIoctl + WSARecvEx = 45；真 Windows 多 ByList = 46。
    if (ready < 45) die("Batch J hook 未装齐 (hooks=%d)", ready);
    if (errs != 0) die("hook 安装失败 errs=%d", errs);
    postWorker(&workerBatchJ, 64 * 1024);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("batchj worker 未结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("batchj 校验失败 code=%d step=%d", st, @atomic_load(g_bj_step, ACQUIRE));
    CLong hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0");
    io::eprintfn("WINPROBE batchj: PASS (hooks=%d, hits=%d)", ready, hits);
}

fn void workerBlockIo(void* arg)
{
    uint rc = 0;
    defer
    {
        if (rc != 0) setStatus(rc);
        @atomic_store(g_stage, STAGE_DONE, RELEASE);
    }

    usz rd = 0;
    usz wr = 0;
    if (createPipe(&rd, &wr, null, 0) == 0) { rc = E_BLOCKIO; return; }
    defer closeHandle(rd);
    defer closeHandle(wr);

    g_pipe_wr = wr;
    g_delay_ms = 200;
    if (crn_post(&pipeWriter, null) <= 0) { rc = E_BLOCKIO; return; }

    char[5] pb;
    uint pn = 0;
    ulong t0 = nowMs();
    if (readFile(rd, &pb[0], 5, &pn, null) == 0) { rc = E_BLOCKIO; return; }
    ulong dt = nowMs() - t0;
    if (pn != 5 || dt < 150) { rc = E_BLOCKIO; return; }
    if (pb[0:5] != "pipe!") { rc = E_BLOCKIO; return; }

    uint avail = 0;
    if (peekNamedPipe(rd, null, 0, null, &avail, null) == 0) { rc = E_BLOCKIO; return; }
    if (flushFileBuffers(wr) == 0) { rc = E_BLOCKIO; return; }

    char* tmp = "crnwinprobe.tmp";
    usz fh = createFileA(tmp, GENERIC_WRITE, 0, null, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, null);
    if (fh == INVALID_HANDLE_VALUE) { rc = E_BLOCKIO; return; }
    closeHandle(fh);
    defer deleteFileA(tmp);
    FindData fd = {};
    usz ffind = findFirstFileA(tmp, &fd);
    if (ffind == INVALID_HANDLE_VALUE) { rc = E_BLOCKIO; return; }
    findClose(ffind);
}

fn void caseBlockIo()
{
    CInt ready = crn_win_hook_ready();
    CInt errs = crn_win_hook_errs();
    // wine：45（Batch J）+ 22（kernel32）+ 3（ws2_32 命名空间）= 70
    if (ready < 70) die("非 socket hook 未装齐 (hooks=%d)", ready);
    if (errs != 0) die("hook 安装失败 errs=%d", errs);
    postWorker(&workerBlockIo, 64 * 1024);
    if (!spinUntil(&g_stage, STAGE_DONE, 60000)) die("blockio worker 未结束");
    uint st = @atomic_load(g_status, ACQUIRE);
    if (st != 0) die("blockio 校验失败 code=%d", st);
    CLong hits = crn_win_hook_hits();
    if (hits <= 0) die("detour 命中次数为 0");
    io::eprintfn("WINPROBE blockio: PASS (hooks=%d, hits=%d)", ready, hits);
}

fn void caseOverflow() @noreturn
{
    io::eprintfn("WINPROBE overflow: 期望进程退出码 70");
    postWorker(&workerOverflow, OVF_STK);
    if (spinUntil(&g_stage, STAGE_DONE, 30000))
    {
        die("overflow fiber 返回而非 ExitProcess(70)");
    }
    die("overflow 超时，未观察到退出码 70");
}

fn String caseName()
{
    ZString p = libc::getenv("WINPROBE_CASE");
    if (!p) return "all";
    return p.str_view();
}

fn void boot()
{
    initHook();
    Corona* nr = crn_new();
    if (!nr) die("crn_new 失败");
    crn_init(nr);
    crn_wait_init_done(nr);
    g_release = crn_hchan_new(0);
    if (!g_release) die("crn_hchan_new 失败");
    io::eprintfn("WINPROBE: runtime up (goid=%d)", crn_goid());
}

fn void main()
{
    boot();
    String name = caseName();
    io::eprintfn("WINPROBE: case=%s", name);

    if (name == "grow")
    {
        caseGrow();
    }
    else if (name == "shrink")
    {
        caseShrink();
    }
    else if (name == "gc")
    {
        caseGc();
    }
    else if (name == "echo")
    {
        caseEcho();
    }
    else if (name == "multifd")
    {
        caseMultiFd();
    }
    else if (name == "wsa")
    {
        caseWsa();
    }
    else if (name == "sleep")
    {
        caseSleep();
    }
    else if (name == "evselect")
    {
        caseEvSelect();
    }
    else if (name == "crtfd")
    {
        caseCrtFd();
    }
    else if (name == "dns")
    {
        caseDns();
    }
    else if (name == "dnsrev")
    {
        caseDnsRev();
    }
    else if (name == "batchj")
    {
        caseBatchJ();
    }
    else if (name == "blockio")
    {
        caseBlockIo();
    }
    else if (name == "overflow")
    {
        caseOverflow();
    }
    else if (name == "all")
    {
        caseGrow();
        caseShrink();
        caseGc();
        io::eprintfn("WINPROBE: grow/shrink/gc PASS；开始 overflow");
        caseOverflow();
    }
    else
    {
        die("未知 WINPROBE_CASE='%s'（用 grow|shrink|gc|echo|multifd|wsa|sleep|evselect|crtfd|dns|dnsrev|batchj|blockio|overflow|all）", name);
    }

    io::eprintfn("WINPROBE: PASS (%s)", name);
    os::exit(0);
}
