#pragma once

#include <Network/Socket.h>
#include <SpinLock.h>
#include <Types.h>
#include <List.h>

/* AF_UNIX sockaddr */
struct sockaddr_un {
    UINT16 sun_family;
    CHAR   sun_path[108];
};

#define UNIX_PATH_MAX 108

/* Registry entry: path -> listen socket */
typedef struct UnixSockEntry {
    CHAR      Path[UNIX_PATH_MAX + 1];
    Socket   *ListenSock;
    ListHead  Node;
} UnixSockEntry;

/* Pending connection: server-side socket waiting to be accept()'ed */
typedef struct UnixPendingConn {
    Socket   *ServerSock;   /* socket handed to the server via accept() */
    ListHead  Node;
} UnixPendingConn;

INT UnixInit(VOID);
INT UnixSocketpair(SocketType Type, Socket **SockA, Socket **SockB);

/* Internal, used by syscall handlers */
INT  UnixBind(Socket *S, CONST VOID *Addr, USIZE AddrLen);
INT  UnixConnect(Socket *S, CONST VOID *Addr, USIZE AddrLen);
INT  UnixListen(Socket *S, INT Backlog);
INT  UnixAccept(Socket *S, Socket **Out);
VOID UnixUnbind(Socket *S);   /* remove from registry on close */

INT UnixSocketSetup(Socket *S);