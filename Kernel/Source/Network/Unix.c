#include <Network/Socket.h>
#include <Mem/Allocator.h>
#include <Network/Unix.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Fs/Pipe.h>
#include <Return.h>
#include <Errno.h>

#define UNIX_DGRAM_MAX  64
#define UNIX_DGRAM_SIZE 65536

typedef struct {
    UINT8  Data[UNIX_DGRAM_SIZE];
    UINT32 Len;
} Dgram;

typedef struct {
    Dgram    Slots[UNIX_DGRAM_MAX];
    UINT32   Head, Tail, Count;
    SpinLock Lock;
} DgramQueue;

typedef struct {
    Socket        *Self;
    Socket        *Peer;
    PipeEnd       *TxEnd;     /* writer */
    PipeEnd       *RxEnd;     /* reader */
    DgramQueue    *RxQ;
    UnixSockEntry *Entry;
} UnixSock;

STATIC INT  UnixSendStream(Socket *S, CONST VOID *Buf, USIZE Len, USIZE *Written);
STATIC INT  UnixRecvStream(Socket *S, VOID *Buf, USIZE Len, USIZE *Read);
STATIC INT  UnixSendDgram(Socket *S, CONST VOID *Buf, USIZE Len, USIZE *Written);
STATIC INT  UnixRecvDgram(Socket *S, VOID *Buf, USIZE Len, USIZE *Read);
STATIC VOID UnixClose(Socket *S);
STATIC INT UnixGetSockName(Socket *S, VOID *Addr, USIZE *AddrLen);

STATIC SocketOps GUnixStreamOps = {
    .Send = UnixSendStream, .Recv = UnixRecvStream,
    .Bind = UnixBind, .Listen = UnixListen, .Connect = UnixConnect,
    .Accept = UnixAccept, .Close = UnixClose, .GetSockName = UnixGetSockName,
};
STATIC SocketOps GUnixDgramOps = {
    .Send = UnixSendDgram, .Recv = UnixRecvDgram,
    .Bind = UnixBind, .Listen = UnixListen, .Connect = UnixConnect,
    .Accept = UnixAccept, .Close = UnixClose,
};

STATIC ListHead GUnixRegistry;
STATIC SpinLock GUnixRegistryLock;

STATIC UnixSockEntry *UnixRegistryFind(CONST CHAR *Path) {
    ListHead *Pos;
    ListForEach(Pos, &GUnixRegistry) {
        UnixSockEntry *E = ListEntry(Pos, UnixSockEntry, Node);
        if (StrCmp(E->Path, Path) == 0) return E;
    }
    return NULLPTR;
}

INT UnixSocketSetup(Socket *S) {
#ifdef CONFIG_NET_SOCKET
    if (!S || S->Domain != AF_UNIX) return -EINVAL;
    if (S->Priv) return SUCCESS;
    UnixSock *U = (UnixSock *)MemoryAllocate(sizeof(UnixSock));
    if (!U) return -ENOMEM;
    MemSet(U, 0, sizeof(*U));
    U->Self = S;
    S->Priv = U;
    S->Ops  = (S->Type == SOCK_STREAM) ? &GUnixStreamOps : &GUnixDgramOps;
#endif
    return SUCCESS;
}

STATIC INT UnixGetSockName(Socket *S, VOID *Addr, USIZE *AddrLen) {
    if (!S || !Addr || !AddrLen) return -EINVAL;
    struct sockaddr_un *Un = (struct sockaddr_un *)Addr;
    USIZE MaxLen = *AddrLen;

    MemSet(Un, 0, sizeof(*Un));
    Un->sun_family = AF_UNIX;

    USIZE PathLen = S->LocalAddrLen;
    if (PathLen > UNIX_PATH_MAX) PathLen = UNIX_PATH_MAX;

    if (PathLen > 0) {
        MemCpy(Un->sun_path, S->LocalAddr, PathLen);
    }

    USIZE ResultLen = sizeof(Un->sun_family) + PathLen;
    if (ResultLen > MaxLen) ResultLen = MaxLen;
    *AddrLen = ResultLen;

    return SUCCESS;
}

STATIC INT UnixParsePath(CONST VOID *Addr, USIZE AddrLen, CHAR *OutPath) {
    CONST struct sockaddr_un *Un = (CONST struct sockaddr_un *)Addr;
    if (Un->sun_family != AF_UNIX) return -EAFNOSUPPORT;
    USIZE Off = OffsetOf(struct sockaddr_un, sun_path);
    if (AddrLen <= Off) return -EINVAL;
    USIZE Avail = AddrLen - Off;
    if (Avail > UNIX_PATH_MAX) Avail = UNIX_PATH_MAX;
    USIZE Len = 0;
    while (Len < Avail && Un->sun_path[Len]) Len++;
    if (Len == 0) return -EINVAL;
    MemCpy(OutPath, Un->sun_path, Len);
    OutPath[Len] = '\0';
    return SUCCESS;
}

/* ==================== Pending queue ==================== */

STATIC INT UnixPendingPush(Socket *Listen, Socket *ServerSock) {
    UnixPendingConn *C = (UnixPendingConn *)MemoryAllocate(sizeof(UnixPendingConn));
    if (!C) return -ENOMEM;
    C->ServerSock = ServerSock;
    ListInit(&C->Node);
    UINTPTR F = SpinLockAcquireIrq(&Listen->Lock);
    if (Listen->PendingCount >= (UINT32)Listen->Backlog) {
        SpinLockReleaseIrq(&Listen->Lock, F);
        MemoryFree(C);
        return -ECONNREFUSED;
    }
    ListAddTail(&Listen->Pending, &C->Node);
    Listen->PendingCount++;
    SpinLockReleaseIrq(&Listen->Lock, F);
    return SUCCESS;
}

STATIC Socket *UnixPendingPop(Socket *Listen) {
    UINTPTR F = SpinLockAcquireIrq(&Listen->Lock);
    if (ListEmpty(&Listen->Pending)) {
        SpinLockReleaseIrq(&Listen->Lock, F);
        return NULLPTR;
    }
    ListHead *Pos = Listen->Pending.Next;
    UnixPendingConn *C = ListEntry(Pos, UnixPendingConn, Node);
    ListDel(Pos);
    Listen->PendingCount--;
    SpinLockReleaseIrq(&Listen->Lock, F);
    Socket *S = C->ServerSock;
    MemoryFree(C);
    return S;
}

/* ==================== DGRAM ==================== */

STATIC VOID DgramInit(DgramQueue *Q) {
    MemSet(Q, 0, sizeof(*Q));
    SpinLockInit(&Q->Lock);
}

/* ==================== STREAM send/recv ==================== */

STATIC INT UnixSendStream(Socket *S, CONST VOID *Buf, USIZE Len, USIZE *Written) {
#ifdef CONFIG_NET_SOCKET
    UnixSock *U = (UnixSock *)S->Priv;
    if (!U || !U->TxEnd) return -ENOTCONN;
    UINT32 W = 0;
    INT Rc = PipeWrite(U->TxEnd, Buf, (UINT32)Len, &W, 0);
    if (Rc < 0) return Rc;
    if (Written) *Written = W;
#endif
    return SUCCESS;
}

STATIC INT UnixRecvStream(Socket *S, VOID *Buf, USIZE Len, USIZE *Read) {
#ifdef CONFIG_NET_SOCKET
    UnixSock *U = (UnixSock *)S->Priv;
    if (!U || !U->RxEnd) return -ENOTCONN;
    UINT32 R = 0;
    INT Rc = PipeRead(U->RxEnd, Buf, (UINT32)Len, &R, 0);
    if (Rc < 0) return Rc;
    if (Read) *Read = R;
#endif
    return SUCCESS;
}

STATIC INT UnixSendDgram(Socket *S, CONST VOID *Buf, USIZE Len, USIZE *Written) {
#ifdef CONFIG_NET_SOCKET
    UnixSock *U = (UnixSock *)S->Priv;
    if (!U || !U->Peer) return -ENOTCONN;
    UnixSock *PU = (UnixSock *)U->Peer->Priv;
    if (!PU || !PU->RxQ) return -ENOTCONN;
    if (Len > UNIX_DGRAM_SIZE) return -EMSGSIZE;
    UINTPTR F = SpinLockAcquireIrq(&PU->RxQ->Lock);
    if (PU->RxQ->Count >= UNIX_DGRAM_MAX) {
        SpinLockReleaseIrq(&PU->RxQ->Lock, F);
        return -ENOBUFS;
    }
    Dgram *D = &PU->RxQ->Slots[PU->RxQ->Head];
    MemCpy(D->Data, Buf, Len);
    D->Len = (UINT32)Len;
    PU->RxQ->Head = (PU->RxQ->Head + 1) % UNIX_DGRAM_MAX;
    PU->RxQ->Count++;
    SpinLockReleaseIrq(&PU->RxQ->Lock, F);
    if (Written) *Written = Len;
#endif
    return SUCCESS;
}

STATIC INT UnixRecvDgram(Socket *S, VOID *Buf, USIZE Len, USIZE *Read) {
#ifdef CONFIG_NET_SOCKET
    UnixSock *U = (UnixSock *)S->Priv;
    if (!U || !U->RxQ) return -ENOTCONN;
    for (;;) {
        UINTPTR F = SpinLockAcquireIrq(&U->RxQ->Lock);
        if (U->RxQ->Count > 0) {
            Dgram *D = &U->RxQ->Slots[U->RxQ->Tail];
            USIZE N = D->Len < Len ? D->Len : Len;
            MemCpy(Buf, D->Data, N);
            if (Read) *Read = N;
            U->RxQ->Tail = (U->RxQ->Tail + 1) % UNIX_DGRAM_MAX;
            U->RxQ->Count--;
            SpinLockReleaseIrq(&U->RxQ->Lock, F);
            return SUCCESS;
        }
        SpinLockReleaseIrq(&U->RxQ->Lock, F);
        TimerSleep(1);
    }
#endif
}

/* ==================== Close ==================== */

STATIC VOID UnixClose(Socket *S) {
#ifdef CONFIG_NET_SOCKET
    UnixSock *U = (UnixSock *)S->Priv;
    if (!U) return;
    S->Priv  = NULLPTR;
    S->State = SOCK_STATE_CLOSED;

    if (U->Entry) {
        UINTPTR F = SpinLockAcquireIrq(&GUnixRegistryLock);
        ListDel(&U->Entry->Node);
        SpinLockReleaseIrq(&GUnixRegistryLock, F);
        MemoryFree(U->Entry);
        U->Entry = NULLPTR;
    }

    for (;;) {
        Socket *Pend = UnixPendingPop(S);
        if (!Pend) break;
        SocketUnref(Pend);
    }

    if (U->TxEnd) { PipeCloseEnd(U->TxEnd); U->TxEnd = NULLPTR; }
    if (U->RxEnd) { PipeCloseEnd(U->RxEnd); U->RxEnd = NULLPTR; }
    if (U->RxQ)   MemoryFree(U->RxQ);
    MemoryFree(U);
#endif
}

/* ==================== Socketpair ==================== */
INT UnixSocketpair(SocketType Type, Socket **SockA, Socket **SockB) {
#ifdef CONFIG_NET_SOCKET
    if (!SockA || !SockB) return -EINVAL;
    if (Type != SOCK_STREAM && Type != SOCK_DGRAM) return -EINVAL;

    Socket *A = SocketCreate(AF_UNIX, Type);
    Socket *B = SocketCreate(AF_UNIX, Type);
    if (!A || !B) {
        if (A) SocketUnref(A);
        if (B) SocketUnref(B);
        return -ENOMEM;
    }
    UnixSock *UA = (UnixSock *)A->Priv;
    UnixSock *UB = (UnixSock *)B->Priv;
    A->State = B->State = SOCK_STATE_CONNECTED;

    if (Type == SOCK_STREAM) {
        Pipe *P1 = NULLPTR, *P2 = NULLPTR;
        if (PipeCreate(&P1) != SUCCESS) {
            SocketUnref(A); SocketUnref(B);
            return -ENOMEM;
        }
        if (PipeCreate(&P2) != SUCCESS) {
            PipeUnref(P1);
            SocketUnref(A); SocketUnref(B);
            return -ENOMEM;
        }
        UA->TxEnd = PipeEndCreate(P1, FALSE);
        UA->RxEnd = PipeEndCreate(P2, TRUE);
        UB->TxEnd = PipeEndCreate(P2, FALSE);
        UB->RxEnd = PipeEndCreate(P1, TRUE);
        PipeUnref(P1); PipeUnref(P2);
        if (!UA->TxEnd || !UA->RxEnd || !UB->TxEnd || !UB->RxEnd) {
            SocketUnref(A); SocketUnref(B);
            return -ENOMEM;
        }
    } else {
        UA->RxQ = (DgramQueue *)MemoryAllocate(sizeof(DgramQueue));
        UB->RxQ = (DgramQueue *)MemoryAllocate(sizeof(DgramQueue));
        if (!UA->RxQ || !UB->RxQ) {
            SocketUnref(A); SocketUnref(B);
            return -ENOMEM;
        }
        DgramInit(UA->RxQ); DgramInit(UB->RxQ);
        UA->Peer = B; UB->Peer = A;
    }
    *SockA = A; *SockB = B;
#endif
    return SUCCESS;
}

INT UnixInit(VOID) {
    ListInit(&GUnixRegistry);
    SpinLockInit(&GUnixRegistryLock);
    return SUCCESS;
}

/* ==================== bind / unbind / listen ==================== */

INT UnixBind(Socket *S, CONST VOID *Addr, USIZE AddrLen) {
#ifdef CONFIG_NET_SOCKET
    if (!S || !Addr) return -EINVAL;
    CONST struct sockaddr_un *UnAddr = (CONST struct sockaddr_un *)Addr;
    if (UnAddr->sun_family != AF_UNIX) return -EAFNOSUPPORT;
    if (S->State != SOCK_STATE_NEW) return -EINVAL;

    CHAR Path[UNIX_PATH_MAX + 1];
    USIZE PathLen = AddrLen - OffsetOf(struct sockaddr_un, sun_path);
    if (PathLen == 0 || PathLen > UNIX_PATH_MAX) return -EINVAL;
    MemCpy(Path, UnAddr->sun_path, PathLen);
    Path[PathLen] = '\0';

    UINTPTR F = SpinLockAcquireIrq(&GUnixRegistryLock);
    if (UnixRegistryFind(Path)) {
        SpinLockReleaseIrq(&GUnixRegistryLock, F);
        return -EADDRINUSE;
    }

    UnixSockEntry *E = (UnixSockEntry *)MemoryAllocate(sizeof(UnixSockEntry));
    if (!E) {
        SpinLockReleaseIrq(&GUnixRegistryLock, F);
        return -ENOMEM;
    }

    StrCpy(E->Path, Path);
    E->ListenSock = S;
    ListInit(&E->Node);
    ListAddTail(&GUnixRegistry, &E->Node);
    SpinLockReleaseIrq(&GUnixRegistryLock, F);

    S->State = SOCK_STATE_BOUND;
    S->Priv = E;

    S->LocalAddrLen = (UINT32)PathLen;
    if (S->LocalAddrLen > SOCKET_LOCAL_ADDR_MAX)
        S->LocalAddrLen = SOCKET_LOCAL_ADDR_MAX;
    MemCpy(S->LocalAddr, Path, S->LocalAddrLen);
#endif
    return SUCCESS;
}

VOID UnixUnbind(Socket *S) {
#ifdef CONFIG_NET_SOCKET
    if (!S) return;
    UnixSock *U = (UnixSock *)S->Priv;
    if (!U || !U->Entry) return;
    UINTPTR F = SpinLockAcquireIrq(&GUnixRegistryLock);
    ListDel(&U->Entry->Node);
    SpinLockReleaseIrq(&GUnixRegistryLock, F);
    MemoryFree(U->Entry);
    U->Entry = NULLPTR;
#endif
}

INT UnixListen(Socket *S, INT Backlog) {
#ifdef CONFIG_NET_SOCKET
    if (!S) return -EINVAL;
    if (S->Type != SOCK_STREAM) return -EOPNOTSUPP;
    if (S->State != SOCK_STATE_BOUND) return -EINVAL;
    if (Backlog <= 0) Backlog = 5;
    if (Backlog > 128) Backlog = 128;
    S->Backlog = Backlog;
    S->State = SOCK_STATE_LISTEN;
#endif
    return SUCCESS;
}

/* ==================== connect ==================== */

INT UnixConnect(Socket *ClientSock, CONST VOID *Addr, USIZE AddrLen) {
#ifdef CONFIG_NET_SOCKET
    if (!ClientSock || !Addr) return -EINVAL;
    if (ClientSock->Type != SOCK_STREAM) return -EOPNOTSUPP;
    if (ClientSock->State != SOCK_STATE_NEW) return -EINVAL;

    CHAR Path[UNIX_PATH_MAX + 1];
    INT Rc = UnixParsePath(Addr, AddrLen, Path);
    if (Rc != SUCCESS) return Rc;

    UINTPTR F = SpinLockAcquireIrq(&GUnixRegistryLock);
    UnixSockEntry *E = UnixRegistryFind(Path);
    Socket *Listen = E ? E->ListenSock : NULLPTR;
    if (Listen) SocketRef(Listen);
    SpinLockReleaseIrq(&GUnixRegistryLock, F);
    if (!Listen) return -ECONNREFUSED;
    if (Listen->State != SOCK_STATE_LISTEN) {
        SocketUnref(Listen);
        return -ECONNREFUSED;
    }

    Socket *PairA = NULLPTR, *PairB = NULLPTR;
    Rc = UnixSocketpair(SOCK_STREAM, &PairA, &PairB);
    if (Rc != SUCCESS) { SocketUnref(Listen); return Rc; }

    UnixSock *UC = (UnixSock *)ClientSock->Priv;
    UnixSock *UA = (UnixSock *)PairA->Priv;
    UnixSock *UB = (UnixSock *)PairB->Priv;

    UC->TxEnd = UA->TxEnd;  UA->TxEnd = NULLPTR;
    UC->RxEnd = UA->RxEnd;  UA->RxEnd = NULLPTR;
    UC->Peer = PairB;
    UB->Peer = ClientSock;

    Rc = UnixPendingPush(Listen, PairB);
    if (Rc != SUCCESS) {
        PipeCloseEnd(UC->TxEnd); UC->TxEnd = NULLPTR;
        PipeCloseEnd(UC->RxEnd); UC->RxEnd = NULLPTR;
        UC->Peer = NULLPTR;
        SocketUnref(PairB);
        SocketUnref(PairA);
        SocketUnref(Listen);
        return Rc;
    }
    ClientSock->State = SOCK_STATE_CONNECTED;
    SocketUnref(PairA);
    SocketUnref(Listen);
#endif
    return SUCCESS;
}

/* ==================== accept ==================== */

INT UnixAccept(Socket *Listen, Socket **Out) {
#ifdef CONFIG_NET_SOCKET
    if (!Listen || !Out) return -EINVAL;
    if (Listen->State != SOCK_STATE_LISTEN) return -EINVAL;
    for (;;) {
		Socket *S = UnixPendingPop(Listen);
		if (S) {
		    S->LocalAddrLen = Listen->LocalAddrLen;
		    if (S->LocalAddrLen > 0 &&
		        S->LocalAddrLen <= SOCKET_LOCAL_ADDR_MAX) {
		        MemCpy(S->LocalAddr, Listen->LocalAddr, S->LocalAddrLen);
		    }
		    *Out = S;
		    return SUCCESS;
		}
        TimerSleep(1);
        if (Listen->State != SOCK_STATE_LISTEN) return -EINVAL;
    }
#else
	return SUCCESS;
#endif
}