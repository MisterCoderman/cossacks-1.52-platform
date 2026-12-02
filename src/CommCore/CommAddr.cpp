// PEER_ADDR helpers: единая точка конвертации адрес/sockaddr
#include "CommAddr.h"
#include <stdio.h>
#include <string.h>
#include <arpa/inet.h>
#ifndef _WIN32
#include <netdb.h>
#endif

void PeerAddr_FromSockaddr(PEER_ADDR& dst, const sockaddr* sa)
{
	memset(&dst, 0, sizeof(dst));
	if (sa->sa_family == AF_INET6)
	{
		const sockaddr_in6* s6 = (const sockaddr_in6*)sa;
		if (IN6_IS_ADDR_V4MAPPED(&s6->sin6_addr))
		{
			dst.m_Family = AF_INET;
			memcpy(dst.m_bBytes + 12, s6->sin6_addr.s6_addr + 12, 4);
		}
		else
		{
			dst.m_Family = AF_INET6;
			memcpy(dst.m_bBytes, s6->sin6_addr.s6_addr, 16);
		}
	}
	else
	{
		dst.m_Family = AF_INET;
		memcpy(dst.m_bBytes + 12, &((const sockaddr_in*)sa)->sin_addr, 4);
	}
}

socklen_t PeerAddr_MakeSockaddr(const PEER_ADDR& src, PEER_PORT port, sockaddr_storage& out)
{
	memset(&out, 0, sizeof(out));
	if (src.m_Family == AF_INET6)
	{
		sockaddr_in6* s6 = (sockaddr_in6*)&out;
		s6->sin6_family = AF_INET6;
		memcpy(s6->sin6_addr.s6_addr, src.m_bBytes, 16);
		s6->sin6_port = port;
		return sizeof(sockaddr_in6);
	}
	sockaddr_in* s4 = (sockaddr_in*)&out;
	s4->sin_family = AF_INET;
	memcpy(&s4->sin_addr, src.m_bBytes + 12, 4);
	s4->sin_port = port;
	return sizeof(sockaddr_in);
}

u_short Sockaddr_Port(const sockaddr_storage& ss)
{
	return (ss.ss_family == AF_INET6)
		? ((const sockaddr_in6*)&ss)->sin6_port
		: ((const sockaddr_in*)&ss)->sin_port;
}

BOOL PeerAddr_Parse(PEER_ADDR& dst, const char* lpszAddr)
{
	addrinfo	hints;
	addrinfo* res = NULL;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_DGRAM;
	if (getaddrinfo(lpszAddr, NULL, &hints, &res) != 0 || !res)
		return FALSE;
	PeerAddr_FromSockaddr(dst, res->ai_addr);
	freeaddrinfo(res);
	return TRUE;
}

void PeerAddr_ToString(const PEER_ADDR& src, char* buf, size_t bufLen)
{
	buf[0] = '\0';
	if (src.m_Family == AF_INET6)
	{
		in6_addr a; memcpy(a.s6_addr, src.m_bBytes, 16);
		inet_ntop(AF_INET6, &a, buf, (socklen_t)bufLen);
	}
	else
	{
		in_addr a; memcpy(&a, src.m_bBytes + 12, 4);
		inet_ntop(AF_INET, &a, buf, (socklen_t)bufLen);
	}
}

BOOL PeerAddr_Equal(const PEER_ADDR& a, const PEER_ADDR& b)
{
	return a.m_Family == b.m_Family && memcmp(a.m_bBytes, b.m_bBytes, 16) == 0;
}

const char* Sockaddr_LogStr(const sockaddr_storage& ss, char* buf, size_t n)
{
	const void* paddr;
	u_short		port;

	if (ss.ss_family == AF_INET6)
	{
		paddr = &((const sockaddr_in6*)&ss)->sin6_addr;
		port = ntohs(((const sockaddr_in6*)&ss)->sin6_port);
	}
	else
	{
		paddr = &((const sockaddr_in*)&ss)->sin_addr;
		port = ntohs(((const sockaddr_in*)&ss)->sin_port);
	}
	inet_ntop(ss.ss_family, paddr, buf, (socklen_t)n);
	size_t l = strlen(buf);
	snprintf(buf + l, n - l, ":%u", (unsigned)port);
	return buf;
}
