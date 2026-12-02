#ifndef _COMM_ADDR_H_INCLUDED_
#define _COMM_ADDR_H_INCLUDED_

#include "CommCore.h"

// Конвертация sockaddr -> PEER_ADDR (v4 хранится как обычный AF_INET в байтах 12..15)
void PeerAddr_FromSockaddr(PEER_ADDR& dst, const sockaddr* sa);

// PEER_ADDR + порт -> sockaddr_storage; возвращает фактическую длину sockaddr
socklen_t PeerAddr_MakeSockaddr(const PEER_ADDR& src, PEER_PORT port, sockaddr_storage& out);

// Порт из sockaddr_storage (семейство любое)
u_short Sockaddr_Port(const sockaddr_storage& ss);

// Разбор строки "192.168.1.5" или "2001:db8::1" (getaddrinfo). FALSE при ошибке
BOOL PeerAddr_Parse(PEER_ADDR& dst, const char* lpszAddr);

// Печать адреса в строку (inet_ntop)
void PeerAddr_ToString(const PEER_ADDR& src, char* buf, size_t bufLen);

// Сравнение двух адресов
BOOL PeerAddr_Equal(const PEER_ADDR& a, const PEER_ADDR& b);

// "адрес:порт" из sockaddr_storage — для логов
const char* Sockaddr_LogStr(const sockaddr_storage& ss, char* buf, size_t n);

#endif // _COMM_ADDR_H_INCLUDED_
