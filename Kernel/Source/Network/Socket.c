#include <Network/Socket.h>
#include <Mem/Allocator.h>
#include <Network/Unix.h>
#include <Network/Inet.h>
#include <Lib/String.h>
#include <Fs/FdTable.h>
#include <Return.h>
#include <Errno.h>

Socket *SocketCreate(SocketDomain Dom, SocketType Type) {
#ifdef CONFIG_NET_SOCKET
    if (Type != SOCK_STREAM && Type != SOCK_DGRAM) return NULLPTR;

    Socket *S = (Socket *)MemoryAllocate(sizeof(Socket));
    if (!S) return NULLPTR;
    MemSet(S, 0, sizeof(Socket));
    S->Domain   = Dom;
    S->Type     = Type;
    S->State    = SOCK_STATE_NEW;
    S->RefCount = 1;
    SpinLockInit(&S->Lock);
    ListInit(&S->Waiters);
    ListInit(&S->Pending);

    INT Rc;
    if (Dom == AF_UNIX) {
        extern INT UnixSocketSetup(Socket *S);
        Rc = UnixSocketSetup(S);
    } else if (Dom == AF_INET) {
        extern INT InetSocketSetup(Socket *S);
        Rc = InetSocketSetup(S);
    } else {
        MemoryFree(S);
        return NULLPTR;
    }
    if (Rc != SUCCESS) {
        MemoryFree(S);
        return NULLPTR;
    }
    return S;
#else
    (VOID)Dom; (VOID)Type;
    return NULLPTR;
#endif
}

VOID SocketRef(Socket *S) {
#ifdef CONFIG_NET_SOCKET
    if (S) __sync_fetch_and_add(&S->RefCount, 1);
#else
    (VOID)S;
#endif
}

VOID SocketUnref(Socket *S) {
#ifdef CONFIG_NET_SOCKET
    if (!S) return;
    UINT32 Old = __sync_fetch_and_sub(&S->RefCount, 1);
    if (Old == 0) {
        __sync_fetch_and_add(&S->RefCount, 1);
        return;
    }
    if (Old != 1) return;
    if (S->Ops && S->Ops->Close) S->Ops->Close(S);
    MemoryFree(S);
#else
    (VOID)S;
#endif
}

INT SocketSend(Socket *S, CONST VOID *Buf, USIZE Len, USIZE *Written) {
#ifdef CONFIG_NET_SOCKET
    if (!S || !S->Ops || !S->Ops->Send) return -ENOTSOCK;
    return S->Ops->Send(S, Buf, Len, Written);
#else
    (VOID)S; (VOID)Buf; (VOID)Len; (VOID)Written;
    return -ENOSYS;
#endif
}

INT SocketRecv(Socket *S, VOID *Buf, USIZE Len, USIZE *Read) {
#ifdef CONFIG_NET_SOCKET
    if (!S || !S->Ops || !S->Ops->Recv) return -ENOTSOCK;
    return S->Ops->Recv(S, Buf, Len, Read);
#else
    (VOID)S; (VOID)Buf; (VOID)Len; (VOID)Read;
    return -ENOSYS;
#endif
}

VOID SocketClose(Socket *S) {
#ifdef CONFIG_NET_SOCKET
    SocketUnref(S);
#else
    (VOID)S;
#endif
}

INT FdInstallSocket(FdTable *T, Socket *S, UINT32 Flags) {
#ifdef CONFIG_NET_SOCKET
    if (!T || !S) return -EINVAL;
    INT Fd = FdAlloc(T);
    if (Fd < 0) { SocketUnref(S); return Fd; }
    FdEntry *E = &T->Entries[Fd];
    E->Kind     = FD_KIND_SOCKET;
    E->Sock     = S;
    E->Flags    = Flags;
    E->Offset   = 0;
    E->RefCount = 1;
    return Fd;
#else
    (VOID)T; (VOID)S; (VOID)Flags;
    return -ENOSYS;
#endif
}

Socket *FdGetSocket(FdTable *T, UINT32 Fd) {
#ifdef CONFIG_NET_SOCKET
    FdEntry *E = FdGet(T, Fd);
    if (!E || E->Kind != FD_KIND_SOCKET) return NULLPTR;
    return E->Sock;
#else
    (VOID)T; (VOID)Fd;
    return NULLPTR;
#endif
}

INT SocketGetSockName(Socket *S, VOID *Addr, USIZE *AddrLen) {
#ifdef CONFIG_NET_SOCKET
    if (!S || !S->Ops || !S->Ops->GetSockName) return -ENOTSOCK;
    return S->Ops->GetSockName(S, Addr, AddrLen);
#else
    (VOID)S; (VOID)Addr; (VOID)AddrLen;
    return -ENOSYS;
#endif
}