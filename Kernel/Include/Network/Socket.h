#pragma once

#include <Fs/FdTable.h>
#include <SpinLock.h>
#include <Types.h>

/* Linux x86_64 socket syscall numbers */
#define SYS_SOCKET       41
#define SYS_CONNECT      42
#define SYS_ACCEPT       43
#define SYS_SENDTO       44
#define SYS_RECVFROM     45
#define SYS_SENDMSG      46
#define SYS_RECVMSG      47
#define SYS_SHUTDOWN     48
#define SYS_BIND         49
#define SYS_LISTEN       50
#define SYS_GETSOCKNAME  51
#define SYS_GETPEERNAME  52
#define SYS_SOCKETPAIR   53
#define SYS_SETSOCKOPT   54
#define SYS_GETSOCKOPT   55

#define SOCKET_LOCAL_ADDR_MAX 128

/* Socket domains */
typedef enum {
    AF_UNSPEC = 0,
    AF_UNIX   = 1,
    AF_INET   = 2,
} SocketDomain;

/* Socket types */
typedef enum {
    SOCK_STREAM    = 1,
    SOCK_DGRAM     = 2,
    SOCK_SEQPACKET = 5,
} SocketType;

/* Socket states (kernel-internal) */
enum {
    SOCK_STATE_NEW = 0,
    SOCK_STATE_BOUND,
    SOCK_STATE_LISTEN,
    SOCK_STATE_CONNECTING,
    SOCK_STATE_CONNECTED,
    SOCK_STATE_CLOSED,
};

struct Socket;

typedef struct SocketOps {
    INT  (*Send)(struct Socket *S, CONST VOID *Buf, USIZE Len, USIZE *Written);
    INT  (*Recv)(struct Socket *S, VOID *Buf, USIZE Len, USIZE *Read);
    INT  (*Bind)(struct Socket *S, CONST VOID *Addr, USIZE AddrLen);
    INT  (*Listen)(struct Socket *S, INT Backlog);
    INT  (*Connect)(struct Socket *S, CONST VOID *Addr, USIZE AddrLen);
    INT  (*Accept)(struct Socket *S, struct Socket **Out);
    VOID (*Close)(struct Socket *S);
    INT  (*GetSockName)(struct Socket *S, VOID *Addr, USIZE *AddrLen);
    BOOL (*PollRead)(struct Socket *S);
    BOOL (*PollWrite)(struct Socket *S);
} SocketOps;

typedef struct Socket {
    SocketDomain  Domain;
    SocketType    Type;
    INT           State;
    INT           Backlog;
    SocketOps    *Ops;
    VOID         *Priv;
    VOLATILE UINT32 RefCount;
    SpinLock      Lock;
    ListHead      Waiters;
    ListHead      Pending;
    UINT32        PendingCount;
    UINT8         LocalAddr[SOCKET_LOCAL_ADDR_MAX];
    UINT32        LocalAddrLen;
    ListHead      InetNode;
} Socket;

struct sockaddr_in {
    UINT16 sin_family;
    UINT16 sin_port;
    UINT32 sin_addr;
    UINT8  sin_zero[8];
};

/* Core lifecycle */
Socket *SocketCreate(SocketDomain Dom, SocketType Type);
VOID    SocketRef(Socket *S);
VOID    SocketUnref(Socket *S);
INT     SocketSend(Socket *S, CONST VOID *Buf, USIZE Len, USIZE *Written);
INT     SocketRecv(Socket *S, VOID *Buf, USIZE Len, USIZE *Read);
VOID    SocketClose(Socket *S);
INT     SocketGetSockName(Socket *S, VOID *Addr, USIZE *AddrLen);

/* Install into fd table */
INT FdInstallSocket(FdTable *T, Socket *S, UINT32 Flags);
Socket *FdGetSocket(FdTable *T, UINT32 Fd);