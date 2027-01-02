#pragma once

#include <Network/Socket.h>
#include <Network/Tcp.h>
#include <Network/Udp.h>
#include <SpinLock.h>
#include <Types.h>

#define INET_DGRAM_MAX      256
#define INET_DGRAM_SIZE     65536

typedef struct {
    UINT8  Data[INET_DGRAM_SIZE];
    UINT32 Len;
    UINT32 SrcAddr;          /* host order */
    UINT16 SrcPort;          /* host order */
} InetDgram;

typedef struct {
    InetDgram Slots[INET_DGRAM_MAX];
    UINT32    Head, Tail, Count;
    SpinLock  Lock;
    ListHead  Waiters;       /* SocketWaiter* */
} InetDgramQueue;

/* Per-socket state. Lives in Socket->Priv. */
typedef struct InetSocket {
    Socket      *Self;       /* back-pointer */
    UINT32       LocalAddr;  /* host order */
    UINT16       LocalPort;  /* host order */
    UINT32       RemoteAddr; /* host order */
    UINT16       RemotePort; /* host order */
    BOOL         Bound;
    BOOL         IsTcp;

    /* TCP only */
    TcpSocket   *Tcp;

    /* UDP only */
    InetDgramQueue *RxQ;
    BOOL         UdpHandlerRegistered;
} InetSocket;

INT InetInit(VOID);

/* Lifecycle */
INT  InetSocketSetup(Socket *S);
VOID InetSocketTeardown(Socket *S);

/* Ops vtables */
extern SocketOps GInetTcpOps;
extern SocketOps GInetUdpOps;