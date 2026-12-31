#include <Syscall/Internal.h>
#include <Network/Socket.h>
#include <Mem/Allocator.h>
#include <Network/Unix.h>
#include <Fs/FdTable.h>
#include <Errno.h>

UINT64 SysSocketHandler(UINT64 Domain, UINT64 Type, UINT64 Proto) {
    (VOID)Proto;
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    if (Domain != AF_UNIX && Domain != AF_INET)
        return SYSCALL_ERR(EAFNOSUPPORT);
    if (Type != SOCK_STREAM && Type != SOCK_DGRAM)
        return SYSCALL_ERR(EINVAL);

    Socket *S = SocketCreate((SocketDomain)Domain, (SocketType)Type);
    if (!S) return SYSCALL_ERR(ENOMEM);

    INT Fd = FdInstallSocket(&Cur->Fds, S, O_RDWR);
    if (Fd < 0) { SocketUnref(S); return SYSCALL_ERR(EMFILE); }
    return (UINT64)Fd;
}

UINT64 SysSocketpairHandler(UINT64 Domain, UINT64 Type, UINT64 Proto, UINT64 SvPtr) {
    (VOID)Proto;
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (Domain != AF_UNIX) return SYSCALL_ERR(EAFNOSUPPORT);
    if (!IsUserPointer((VOID *)SvPtr)) return SYSCALL_ERR(EFAULT);
    Socket *A = NULLPTR, *B = NULLPTR;
    INT Rc = UnixSocketpair((SocketType)Type, &A, &B);
    if (Rc != SUCCESS) return SYSCALL_ERR(ENOMEM);
    INT Fa = FdInstallSocket(&Cur->Fds, A, O_RDWR);
    INT Fb = FdInstallSocket(&Cur->Fds, B, O_RDWR);
    if (Fa < 0 || Fb < 0) {
        if (Fa >= 0) FdFree(&Cur->Fds, (UINT32)Fa);
        if (Fb >= 0) FdFree(&Cur->Fds, (UINT32)Fb);
        return SYSCALL_ERR(EMFILE);
    }
    INT Out[2] = { Fa, Fb };
    if (SyscallCopyToUser((VOID *)SvPtr, Out, sizeof(Out)) != 0)
        return SYSCALL_ERR(EFAULT);
    return 0;
}

UINT64 SysSendHandler(UINT64 Fd, UINT64 BufPtr, UINT64 Len, UINT64 Flags) {
    (VOID)Flags;
    if (Len == 0) return 0;
    if (Len > 65536) Len = 65536;
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);
    if (BufPtr + Len < BufPtr) return SYSCALL_ERR(EFAULT);
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(EBADF);
    Socket *S = FdGetSocket(&Cur->Fds, (UINT32)Fd);
    if (!S) return SYSCALL_ERR(ENOTSOCK);
    UINT8 *K = (UINT8 *)MemoryAllocate(Len);
    if (!K) return SYSCALL_ERR(ENOMEM);
    if (SyscallCopyFromUser(K, (CONST VOID *)BufPtr, Len) != 0) {
        MemoryFree(K);
        return SYSCALL_ERR(EFAULT);
    }
    USIZE W = 0;
    INT Rc = SocketSend(S, K, Len, &W);
    MemoryFree(K);
    if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
    return (UINT64)W;
}

UINT64 SysRecvHandler(UINT64 Fd, UINT64 BufPtr, UINT64 Len, UINT64 Flags) {
    (VOID)Flags;
    if (Len == 0) return 0;
    if (Len > 65536) Len = 65536;
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);
    if (BufPtr + Len < BufPtr) return SYSCALL_ERR(EFAULT);
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(EBADF);
    Socket *S = FdGetSocket(&Cur->Fds, (UINT32)Fd);
    if (!S) return SYSCALL_ERR(ENOTSOCK);
    UINT8 *K = (UINT8 *)MemoryAllocate(Len);
    if (!K) return SYSCALL_ERR(ENOMEM);
    USIZE R = 0;
    INT Rc = SocketRecv(S, K, Len, &R);
    if (Rc < 0) { MemoryFree(K); return SYSCALL_ERR((UINT64)(-Rc)); }
    if (R > 0 && SyscallCopyToUser((VOID *)BufPtr, K, R) != 0) {
        MemoryFree(K);
        return SYSCALL_ERR(EFAULT);
    }
    MemoryFree(K);
    return (UINT64)R;
}

UINT64 SysBindHandler(UINT64 Fd, UINT64 AddrPtr, UINT64 AddrLen) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(EBADF);
    Socket *S = FdGetSocket(&Cur->Fds, (UINT32)Fd);
    if (!S) return SYSCALL_ERR(ENOTSOCK);
    if (!IsUserPointer((VOID *)AddrPtr) || AddrLen == 0 || AddrLen > sizeof(struct sockaddr_un) + 64)
        return SYSCALL_ERR(EFAULT);
    struct sockaddr_un Addr;
    if (SyscallCopyFromUser(&Addr, (CONST VOID *)AddrPtr, 
            AddrLen < sizeof(Addr) ? AddrLen : sizeof(Addr)) != 0)
        return SYSCALL_ERR(EFAULT);
    INT Rc = S->Ops && S->Ops->Bind ? S->Ops->Bind(S, &Addr, AddrLen) : -EOPNOTSUPP;
    if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
    return 0;
}

UINT64 SysListenHandler(UINT64 Fd, UINT64 Backlog) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(EBADF);
    Socket *S = FdGetSocket(&Cur->Fds, (UINT32)Fd);
    if (!S) return SYSCALL_ERR(ENOTSOCK);
    INT Rc = S->Ops && S->Ops->Listen ? S->Ops->Listen(S, (INT)Backlog) : -EOPNOTSUPP;
    if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
    return 0;
}

UINT64 SysConnectHandler(UINT64 Fd, UINT64 AddrPtr, UINT64 AddrLen) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(EBADF);
    Socket *S = FdGetSocket(&Cur->Fds, (UINT32)Fd);
    if (!S) return SYSCALL_ERR(ENOTSOCK);
    if (!IsUserPointer((VOID *)AddrPtr)) return SYSCALL_ERR(EFAULT);
    struct sockaddr_un Addr;
    if (SyscallCopyFromUser(&Addr, (CONST VOID *)AddrPtr,
            AddrLen < sizeof(Addr) ? AddrLen : sizeof(Addr)) != 0)
        return SYSCALL_ERR(EFAULT);
    INT Rc = S->Ops && S->Ops->Connect ? S->Ops->Connect(S, &Addr, AddrLen) : -EOPNOTSUPP;
    if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
    return 0;
}

UINT64 SysAcceptHandler(UINT64 Fd, UINT64 AddrPtr, UINT64 AddrLenPtr) {
    (VOID)AddrPtr; (VOID)AddrLenPtr;
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(EBADF);
    Socket *Listen = FdGetSocket(&Cur->Fds, (UINT32)Fd);
    if (!Listen) return SYSCALL_ERR(ENOTSOCK);
    Socket *NewSock = NULLPTR;
    INT Rc = Listen->Ops && Listen->Ops->Accept ? Listen->Ops->Accept(Listen, &NewSock) : -EOPNOTSUPP;
    if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
    INT NewFd = FdInstallSocket(&Cur->Fds, NewSock, O_RDWR);
    if (NewFd < 0) { SocketUnref(NewSock); return SYSCALL_ERR(EMFILE); }
    return (UINT64)NewFd;
}

UINT64 SysGetsocknameHandler(UINT64 Fd, UINT64 AddrPtr, UINT64 AddrLenPtr) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(EBADF);

    Socket *S = FdGetSocket(&Cur->Fds, (UINT32)Fd);
    if (!S) return SYSCALL_ERR(ENOTSOCK);

    if (!IsUserPointer((VOID *)AddrPtr) ||
        !IsUserPointer((VOID *)AddrLenPtr))
        return SYSCALL_ERR(EFAULT);

    UINT32 AddrLen = 0;
    if (SyscallCopyFromUser(&AddrLen, (CONST VOID *)AddrLenPtr,
                            sizeof(AddrLen)) != 0)
        return SYSCALL_ERR(EFAULT);

    if (AddrLen == 0) return SYSCALL_ERR(EINVAL);
    if (AddrLen > 256) AddrLen = 256;   /* sanity cap */

    UINT8 *KernAddr = (UINT8 *)MemoryAllocate(AddrLen);
    if (!KernAddr) return SYSCALL_ERR(ENOMEM);
    MemSet(KernAddr, 0, AddrLen);

    USIZE OutLen = AddrLen;
    INT Rc = SocketGetSockName(S, KernAddr, &OutLen);
    if (Rc < 0) {
        MemoryFree(KernAddr);
        return SYSCALL_ERR((UINT64)(-Rc));
    }

    UINT32 ActualLen = (UINT32)OutLen;
    if (ActualLen > AddrLen) ActualLen = AddrLen;

    if (SyscallCopyToUser((VOID *)AddrPtr, KernAddr, ActualLen) != 0) {
        MemoryFree(KernAddr);
        return SYSCALL_ERR(EFAULT);
    }
    if (SyscallCopyToUser((VOID *)AddrLenPtr, &ActualLen,
                          sizeof(ActualLen)) != 0) {
        MemoryFree(KernAddr);
        return SYSCALL_ERR(EFAULT);
    }

    MemoryFree(KernAddr);
    return 0;
}