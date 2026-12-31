#include <Network/Socket.h>
#include <Network/Inet.h>
#include <Network/Tcp.h>
#include <Network/Udp.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Scheduler.h>
#include <Io/StdOut.h>
#include <Return.h>
#include <Errno.h>

typedef struct SocketWaiter {
    Task    *Task;
    ListHead Node;
} SocketWaiter;

/* ============================================================================
* TCP callbacks
* ========================================================================== */
STATIC VOID InetTcpConnectCb(TcpSocket *Tcp, BOOL Success) {
    Socket *S = (Socket *)Tcp->Priv;
    if (!S) return;
    UINTPTR F = SpinLockAcquireIrq(&S->Lock);
    if (!ListEmpty(&S->Waiters)) {
        ListHead *WPos = S->Waiters.Next;
        SocketWaiter *W = ListEntry(WPos, SocketWaiter, Node);
        ListDel(WPos);
        if (W->Task) TaskWakeup(W->Task);
        MemoryFree(W);
    }
    SpinLockReleaseIrq(&S->Lock, F);
    (VOID)Success;
}

STATIC VOID InetTcpRecvCb(TcpSocket *Tcp) {
    Socket *S = (Socket *)Tcp->Priv;
    if (!S) return;
    UINTPTR F = SpinLockAcquireIrq(&S->Lock);
    if (!ListEmpty(&S->Waiters)) {
        ListHead *WPos = S->Waiters.Next;
        SocketWaiter *W = ListEntry(WPos, SocketWaiter, Node);
        ListDel(WPos);
        if (W->Task) TaskWakeup(W->Task);
        MemoryFree(W);
    }
    SpinLockReleaseIrq(&S->Lock, F);
}

/* ============================================================================
* UDP global handler dispatch
* ========================================================================== */
STATIC ListHead GInetUdpSockets;
STATIC SpinLock GInetUdpSocketsLock;

STATIC VOID InetUdpRxDispatch(NetworkBuf *Buf, UINT32 SrcAddr, UINT32 DstAddr,
                              UINT16 SrcPort, UINT16 DstPort) {
    UINTPTR F = SpinLockAcquireIrq(&GInetUdpSocketsLock);
    Socket *Target = NULLPTR;
    ListHead *Pos;
    ListForEach(Pos, &GInetUdpSockets) {
        Socket *S = ListEntry(Pos, Socket, InetNode);
        InetSocket *IS = (InetSocket *)S->Priv;
        if (IS && IS->IsTcp == FALSE &&
            IS->LocalPort == DstPort &&
            (IS->LocalAddr == 0 || IS->LocalAddr == DstAddr)) {
            Target = S;
            SocketRef(Target);
            break;
        }
    }
    SpinLockReleaseIrq(&GInetUdpSocketsLock, F);

    if (!Target) {
        NetworkFreeBuf(Buf);
        return;
    }

    InetSocket *IS = (InetSocket *)Target->Priv;
    if (!IS->RxQ) {
        SocketUnref(Target);
        NetworkFreeBuf(Buf);
        return;
    }

    if (Buf->Len > INET_DGRAM_SIZE) {
        SocketUnref(Target);
        NetworkFreeBuf(Buf);
        return;
    }

    F = SpinLockAcquireIrq(&IS->RxQ->Lock);
    if (IS->RxQ->Count < INET_DGRAM_MAX) {
        InetDgram *D = &IS->RxQ->Slots[IS->RxQ->Head];
        MemCpy(D->Data, Buf->Data, Buf->Len);
        D->Len     = Buf->Len;
        D->SrcAddr = SrcAddr;
        D->SrcPort = SrcPort;
        IS->RxQ->Head = (IS->RxQ->Head + 1) % INET_DGRAM_MAX;
        IS->RxQ->Count++;

        /* Wake blocked recvfrom */
        ListHead *WPos, *WNext;
        ListForEachSafe(WPos, WNext, &IS->RxQ->Waiters) {
            SocketWaiter *W = ListEntry(WPos, SocketWaiter, Node);
            ListDel(WPos);
            if (W->Task) TaskWakeup(W->Task);
            MemoryFree(W);
        }
    }
    SpinLockReleaseIrq(&IS->RxQ->Lock, F);

    SocketUnref(Target);
    NetworkFreeBuf(Buf);
}

/* ============================================================================
* SocketCreate support
* ========================================================================== */
INT InetSocketSetup(Socket *S) {
    if (!S || S->Domain != AF_INET) return -EINVAL;
    if (S->Priv) return SUCCESS;

    InetSocket *IS = (InetSocket *)MemoryAllocate(sizeof(InetSocket));
    if (!IS) return -ENOMEM;
    MemSet(IS, 0, sizeof(*IS));
    IS->Self = S;
    S->Priv = IS;

    if (S->Type == SOCK_STREAM) {
        IS->IsTcp = TRUE;
        IS->Tcp = TcpSocketCreate();
        if (!IS->Tcp) {
            MemoryFree(IS);
            S->Priv = NULLPTR;
            return -ENOMEM;
        }
        IS->Tcp->Priv = S;
        IS->Tcp->ConnectCb = InetTcpConnectCb;
        IS->Tcp->RecvCb    = InetTcpRecvCb;
        S->Ops = &GInetTcpOps;
    } else {
        IS->IsTcp = FALSE;
        IS->RxQ = (InetDgramQueue *)MemoryAllocate(sizeof(InetDgramQueue));
        if (!IS->RxQ) {
            MemoryFree(IS);
            S->Priv = NULLPTR;
            return -ENOMEM;
        }
        MemSet(IS->RxQ, 0, sizeof(*IS->RxQ));
        SpinLockInit(&IS->RxQ->Lock);
        ListInit(&IS->RxQ->Waiters);
        S->Ops = &GInetUdpOps;
    }
    return SUCCESS;
}

VOID InetSocketTeardown(Socket *S) {
    if (!S || !S->Priv) return;
    InetSocket *IS = (InetSocket *)S->Priv;

    if (IS->IsTcp && IS->Tcp) {
        TcpAbort(IS->Tcp);
        IS->Tcp = NULLPTR;
    }
    if (!IS->IsTcp && IS->RxQ) {
        UINTPTR F = SpinLockAcquireIrq(&IS->RxQ->Lock);
        ListHead *Pos, *Next;
        ListForEachSafe(Pos, Next, &IS->RxQ->Waiters) {
            SocketWaiter *W = ListEntry(Pos, SocketWaiter, Node);
            ListDel(Pos);
            if (W->Task) TaskWakeup(W->Task);
            MemoryFree(W);
        }
        SpinLockReleaseIrq(&IS->RxQ->Lock, F);
        MemoryFree(IS->RxQ);
        IS->RxQ = NULLPTR;
    }
    if (!IS->IsTcp && IS->UdpHandlerRegistered) {
        UdpUnregisterHandler(IS->LocalPort);
        IS->UdpHandlerRegistered = FALSE;
        UINTPTR F = SpinLockAcquireIrq(&GInetUdpSocketsLock);
        ListDel(&S->InetNode);
        SpinLockReleaseIrq(&GInetUdpSocketsLock, F);
    }
    MemoryFree(IS);
    S->Priv = NULLPTR;
}

/* ============================================================================
* TCP ops
* ========================================================================== */
STATIC INT InetTcpBind(Socket *S, CONST VOID *Addr, USIZE AddrLen) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS || !IS->Tcp) return -ENOTSOCK;
    if (IS->Bound) return -EINVAL;
    if (AddrLen < sizeof(struct sockaddr_in)) return -EINVAL;

    CONST struct sockaddr_in *In = (CONST struct sockaddr_in *)Addr;
    if (In->sin_family != AF_INET) return -EAFNOSUPPORT;

    UINT32 Ip   = Ntohl(In->sin_addr);
    UINT16 Port = Ntohs(In->sin_port);

    INT Rc = TcpBind(IS->Tcp, Ip, Port);
    if (Rc != SUCCESS) {
        if (Rc == ALREADY_EXISTS) return -EADDRINUSE;
        if (Rc == NO_MEMORY)      return -EADDRINUSE;
        return -EINVAL;
    }
    /* TcpBind may have assigned an ephemeral port — read it back. */
    IS->LocalAddr = IS->Tcp->LocalAddr;
    IS->LocalPort = IS->Tcp->LocalPort;
    IS->Bound = TRUE;
    /* Fill Socket::LocalAddr for getsockname. */
    S->LocalAddrLen = sizeof(struct sockaddr_in);
    MemSet(S->LocalAddr, 0, sizeof(S->LocalAddr));
    struct sockaddr_in *LocalIn = (struct sockaddr_in *)S->LocalAddr;
    LocalIn->sin_family = AF_INET;
    LocalIn->sin_addr   = Htonl(IS->LocalAddr);
    LocalIn->sin_port   = Htons(IS->LocalPort);

    return SUCCESS;
}

STATIC INT InetTcpListen(Socket *S, INT Backlog) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS || !IS->Tcp) return -ENOTSOCK;
    if (!IS->Bound) return -EINVAL;
    IS->Tcp->RecvCb = InetTcpRecvCb;
    return TcpListen(IS->Tcp, Backlog);
}

STATIC INT InetTcpConnect(Socket *S, CONST VOID *Addr, USIZE AddrLen) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS || !IS->Tcp) return -ENOTSOCK;
    if (AddrLen < sizeof(struct sockaddr_in)) return -EINVAL;

    CONST struct sockaddr_in *In = (CONST struct sockaddr_in *)Addr;
    if (In->sin_family != AF_INET) return -EAFNOSUPPORT;

    UINT32 Ip   = Ntohl(In->sin_addr);
    UINT16 Port = Ntohs(In->sin_port);

    INT Rc = TcpConnect(IS->Tcp, Ip, Port);
    if (Rc != SUCCESS) return -ECONNREFUSED;

    /* Waiting ESTABLISHED */
    for (;;) {
        UINTPTR F = SpinLockAcquireIrq(&S->Lock);
        if (IS->Tcp->State == TCP_STATE_ESTABLISHED) {
            SpinLockReleaseIrq(&S->Lock, F);
            break;
        }
        if (IS->Tcp->State == TCP_STATE_CLOSED ||
            IS->Tcp->State == TCP_STATE_FIN_WAIT_1 ||
            IS->Tcp->State == TCP_STATE_LAST_ACK) {
            SpinLockReleaseIrq(&S->Lock, F);
            return -ECONNREFUSED;
        }
        /* Park waiter */
        SocketWaiter *W = (SocketWaiter *)MemoryAllocate(sizeof(SocketWaiter));
        if (!W) { SpinLockReleaseIrq(&S->Lock, F); return -ENOMEM; }
        W->Task = GetCurrentTask();
        ListInit(&W->Node);
        ListAddTail(&S->Waiters, &W->Node);
        SpinLockReleaseIrq(&S->Lock, F);
        TaskBlock();
    }

    IS->RemoteAddr = Ip;
    IS->RemotePort = Port;
    S->State = SOCK_STATE_CONNECTED;

    IS->LocalAddr = IS->Tcp->LocalAddr;
    IS->LocalPort = IS->Tcp->LocalPort;
    S->LocalAddrLen = sizeof(struct sockaddr_in);
    MemSet(S->LocalAddr, 0, sizeof(S->LocalAddr));
    struct sockaddr_in *LocalIn = (struct sockaddr_in *)S->LocalAddr;
    LocalIn->sin_family = AF_INET;
    LocalIn->sin_addr   = Htonl(IS->LocalAddr);
    LocalIn->sin_port   = Htons(IS->LocalPort);
    return SUCCESS;
}

STATIC INT InetTcpAccept(Socket *S, Socket **Out) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS || !IS->Tcp) return -ENOTSOCK;
    if (!Out) return -EINVAL;

    for (;;) {
        TcpSocket *NewTcp = TcpAccept(IS->Tcp);
        if (NewTcp) {
            Socket *NewS = SocketCreate(AF_INET, SOCK_STREAM);
            if (!NewS) {
                TcpSocketDestroy(NewTcp);
                return -ENOMEM;
            }
            InetSocketSetup(NewS);
            InetSocket *NewIS = (InetSocket *)NewS->Priv;
            NewIS->Tcp = NewTcp;
            NewTcp->Priv = NewS;
            NewTcp->ConnectCb = InetTcpConnectCb;
            NewTcp->RecvCb    = InetTcpRecvCb;
            NewIS->LocalAddr  = NewTcp->LocalAddr;
            NewIS->LocalPort  = NewTcp->LocalPort;
            NewIS->RemoteAddr = NewTcp->RemoteAddr;
            NewIS->RemotePort = NewTcp->RemotePort;
            NewIS->Bound      = TRUE;
            NewS->State       = SOCK_STATE_CONNECTED;
            *Out = NewS;
            return SUCCESS;
        }
        UINTPTR F = SpinLockAcquireIrq(&S->Lock);
        SocketWaiter *W = (SocketWaiter *)MemoryAllocate(sizeof(SocketWaiter));
        if (!W) { SpinLockReleaseIrq(&S->Lock, F); return -ENOMEM; }
        W->Task = GetCurrentTask();
        ListInit(&W->Node);
        ListAddTail(&S->Waiters, &W->Node);
        SpinLockReleaseIrq(&S->Lock, F);
        TaskBlock();
    }
}

STATIC INT InetTcpSend(Socket *S, CONST VOID *Buf, USIZE Len, USIZE *Written) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS || !IS->Tcp) return -ENOTSOCK;
    if (IS->Tcp->State != TCP_STATE_ESTABLISHED &&
        IS->Tcp->State != TCP_STATE_CLOSE_WAIT) return -ENOTCONN;
    INT N = TcpSend(IS->Tcp, (CONST UINT8 *)Buf, (UINT32)Len);
    if (N < 0) return -EIO;
    if (Written) *Written = (USIZE)N;
    return SUCCESS;
}

STATIC INT InetTcpRecv(Socket *S, VOID *Buf, USIZE Len, USIZE *Read) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS || !IS->Tcp) return -ENOTSOCK;

    for (;;) {
        INT N = TcpRecv(IS->Tcp, (UINT8 *)Buf, (UINT32)Len);
        if (N > 0) {
            if (Read) *Read = (USIZE)N;
            return SUCCESS;
        }
        if (IS->Tcp->State == TCP_STATE_CLOSE_WAIT ||
            IS->Tcp->State == TCP_STATE_CLOSED) {
            if (Read) *Read = 0;   /* EOF */
            return SUCCESS;
        }
        UINTPTR F = SpinLockAcquireIrq(&S->Lock);
        SocketWaiter *W = (SocketWaiter *)MemoryAllocate(sizeof(SocketWaiter));
        if (!W) { SpinLockReleaseIrq(&S->Lock, F); return -ENOMEM; }
        W->Task = GetCurrentTask();
        ListInit(&W->Node);
        ListAddTail(&S->Waiters, &W->Node);
        SpinLockReleaseIrq(&S->Lock, F);
        TaskBlock();
    }
}

STATIC VOID InetTcpClose(Socket *S) {
    InetSocketTeardown(S);
}

STATIC INT InetGetSockName(Socket *S, VOID *Addr, USIZE *AddrLen) {
    if (!S || !Addr || !AddrLen) return -EINVAL;
    struct sockaddr_in *In = (struct sockaddr_in *)Addr;
    USIZE MaxLen = *AddrLen;

    MemSet(In, 0, sizeof(*In));
    In->sin_family = AF_INET;

    InetSocket *IS = (InetSocket *)S->Priv;
    if (IS) {
        In->sin_addr = Htonl(IS->LocalAddr);
        In->sin_port = Htons(IS->LocalPort);
    }

    USIZE ResultLen = sizeof(struct sockaddr_in);
    if (ResultLen > MaxLen) ResultLen = MaxLen;
    *AddrLen = ResultLen;

    return SUCCESS;
}

STATIC BOOL InetTcpPollRead(Socket *S) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS || !IS->Tcp) return FALSE;
    
    if (!ListEmpty(&IS->Tcp->RecvQueue)) return TRUE;
    
    if (IS->Tcp->State == TCP_STATE_LISTEN && 
        !ListEmpty(&IS->Tcp->AcceptQueue)) return TRUE;
    
    if (IS->Tcp->State == TCP_STATE_CLOSE_WAIT ||
        IS->Tcp->State == TCP_STATE_CLOSED) return TRUE;
    
    return FALSE;
}

STATIC BOOL InetTcpPollWrite(Socket *S) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS || !IS->Tcp) return FALSE;
    
    return (IS->Tcp->State == TCP_STATE_ESTABLISHED ||
            IS->Tcp->State == TCP_STATE_CLOSE_WAIT);
}

SocketOps GInetTcpOps = {
    .Send    = InetTcpSend,
    .Recv    = InetTcpRecv,
    .Bind    = InetTcpBind,
    .Listen  = InetTcpListen,
    .Connect = InetTcpConnect,
    .Accept  = InetTcpAccept,
    .Close   = InetTcpClose,
    .GetSockName = InetGetSockName,
    .PollRead  = InetTcpPollRead,
    .PollWrite = InetTcpPollWrite,
};

/* ============================================================================
* UDP ops
* ========================================================================== */
STATIC INT InetUdpBind(Socket *S, CONST VOID *Addr, USIZE AddrLen) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS) return -ENOTSOCK;
    if (IS->Bound) return -EINVAL;
    if (AddrLen < sizeof(struct sockaddr_in)) return -EINVAL;

    CONST struct sockaddr_in *In = (CONST struct sockaddr_in *)Addr;
    if (In->sin_family != AF_INET) return -EAFNOSUPPORT;

    UINT32 Ip   = Ntohl(In->sin_addr);
    UINT16 Port = Ntohs(In->sin_port);

    if (Port == 0) {
        /* Ephemeral port */
        Port = 49152;
        while (Port < 65535) {
            INT Rc = UdpRegisterHandler(Port, InetUdpRxDispatch);
            if (Rc == SUCCESS) break;
            Port++;
        }
        if (Port >= 65535) return -EADDRINUSE;
    } else {
        INT Rc = UdpRegisterHandler(Port, InetUdpRxDispatch);
        if (Rc != SUCCESS) {
            if (Rc == ALREADY_EXISTS) return -EADDRINUSE;
            return -EINVAL;
        }
    }

    IS->LocalAddr = Ip;
    IS->LocalPort = Port;
    IS->Bound = TRUE;
    IS->UdpHandlerRegistered = TRUE;

    S->LocalAddrLen = sizeof(struct sockaddr_in);
    MemSet(S->LocalAddr, 0, sizeof(S->LocalAddr));
    struct sockaddr_in *LocalIn = (struct sockaddr_in *)S->LocalAddr;
    LocalIn->sin_family = AF_INET;
    LocalIn->sin_addr   = Htonl(Ip);
    LocalIn->sin_port   = Htons(Port);

    UINTPTR F = SpinLockAcquireIrq(&GInetUdpSocketsLock);
    ListInit(&S->InetNode);
    ListAddTail(&GInetUdpSockets, &S->InetNode);
    SpinLockReleaseIrq(&GInetUdpSocketsLock, F);

    return SUCCESS;
}

STATIC INT InetUdpSendTo(Socket *S, CONST VOID *Buf, USIZE Len,
                         UINT32 DstAddr, UINT16 DstPort, USIZE *Written) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS) return -ENOTSOCK;

    NetworkBuf *NetBuf = NetworkAllocBuf((UINT32)Len);
    if (!NetBuf) return -ENOMEM;
    if (NetworkPut(NetBuf, (UINT32)Len) != SUCCESS) {
        NetworkFreeBuf(NetBuf);
        return -EMSGSIZE;
    }
    MemCpy(NetBuf->Data, Buf, Len);

    INT Rc = UdpOutput(NetBuf, DstAddr, IS->LocalAddr, DstPort, IS->LocalPort);
    if (Rc != SUCCESS) {
        if (Rc != NOT_FOUND) return -EIO;
    }
    if (Written) *Written = Len;
    return SUCCESS;
}

STATIC INT InetUdpSend(Socket *S, CONST VOID *Buf, USIZE Len, USIZE *Written) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS || !IS->Bound) return -ENOTCONN;
    if (IS->RemoteAddr == 0 || IS->RemotePort == 0) return -EDESTADDRREQ;
    return InetUdpSendTo(S, Buf, Len, IS->RemoteAddr, IS->RemotePort, Written);
}

STATIC INT InetUdpRecvFrom(Socket *S, VOID *Buf, USIZE Len,
                           UINT32 *OutSrcAddr, UINT16 *OutSrcPort,
                           USIZE *Read) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS || !IS->RxQ) return -ENOTSOCK;

    for (;;) {
        UINTPTR F = SpinLockAcquireIrq(&IS->RxQ->Lock);
        if (IS->RxQ->Count > 0) {
            InetDgram *D = &IS->RxQ->Slots[IS->RxQ->Tail];
            USIZE N = D->Len < Len ? D->Len : Len;
            MemCpy(Buf, D->Data, N);
            if (OutSrcAddr) *OutSrcAddr = D->SrcAddr;
            if (OutSrcPort) *OutSrcPort = D->SrcPort;
            if (Read) *Read = N;
            IS->RxQ->Tail = (IS->RxQ->Tail + 1) % INET_DGRAM_MAX;
            IS->RxQ->Count--;
            SpinLockReleaseIrq(&IS->RxQ->Lock, F);
            return SUCCESS;
        }
        SpinLockReleaseIrq(&IS->RxQ->Lock, F);

        SocketWaiter *W = (SocketWaiter *)MemoryAllocate(sizeof(SocketWaiter));
        if (!W) return -ENOMEM;
        W->Task = GetCurrentTask();
        ListInit(&W->Node);
        F = SpinLockAcquireIrq(&IS->RxQ->Lock);
        ListAddTail(&IS->RxQ->Waiters, &W->Node);
        SpinLockReleaseIrq(&IS->RxQ->Lock, F);
        TaskBlock();

        F = SpinLockAcquireIrq(&IS->RxQ->Lock);
        if (!ListEmpty(&W->Node)) {
            ListDel(&W->Node);
            SpinLockReleaseIrq(&IS->RxQ->Lock, F);
            MemoryFree(W);
        } else {
            SpinLockReleaseIrq(&IS->RxQ->Lock, F);
        }
    }
}

STATIC INT InetUdpRecv(Socket *S, VOID *Buf, USIZE Len, USIZE *Read) {
    return InetUdpRecvFrom(S, Buf, Len, NULLPTR, NULLPTR, Read);
}

STATIC INT InetUdpConnect(Socket *S, CONST VOID *Addr, USIZE AddrLen) {
    InetSocket *IS = (InetSocket *)S->Priv;
    if (!IS) return -ENOTSOCK;
    if (AddrLen < sizeof(struct sockaddr_in)) return -EINVAL;
    CONST struct sockaddr_in *In = (CONST struct sockaddr_in *)Addr;
    if (In->sin_family != AF_INET) return -EAFNOSUPPORT;
    IS->RemoteAddr = Ntohl(In->sin_addr);
    IS->RemotePort = Ntohs(In->sin_port);
    S->State = SOCK_STATE_CONNECTED;
    return SUCCESS;
}

STATIC INT InetUdpAccept(Socket *S, Socket **Out) {
    (VOID)S; (VOID)Out;
    return -EOPNOTSUPP;
}

STATIC VOID InetUdpClose(Socket *S) {
    InetSocketTeardown(S);
}

SocketOps GInetUdpOps = {
    .Send    = InetUdpSend,
    .Recv    = InetUdpRecv,
    .Bind    = InetUdpBind,
    .Listen  = NULLPTR,
    .Connect = InetUdpConnect,
    .Accept  = InetUdpAccept,
    .Close   = InetUdpClose,
    .GetSockName = InetGetSockName,
    .PollRead  = NULLPTR,
    .PollWrite = NULLPTR,
};

/* ============================================================================
* Init
* ========================================================================== */
INT InetInit(VOID) {
    ListInit(&GInetUdpSockets);
    SpinLockInit(&GInetUdpSocketsLock);
    StdOutPrintf("net: inet sockets initialized\n");
    return SUCCESS;
}