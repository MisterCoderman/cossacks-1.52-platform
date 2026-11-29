// Network initialization part
//
#include "CommCore.h"
#include <stdio.h>
#include <errno.h>
#ifdef _WIN32
    #include <iphlpapi.h>
    #pragma comment(lib, "Iphlpapi.lib")
#else
    #include "platform.h"
#endif

// ---------------------------------------------------------------------------------------------

BOOL CCommCore::InitNetwork()
{
	_log_message("InitNetwork()");
	fprintf(stderr, "[CC] InitNetwork() called\n");

#ifdef _WIN32
	WSADATA WSAData;

	if(WSAStartup(MAKEWORD(2,2),&WSAData)!=0)
		return FALSE;
#endif

	if(!InitSocket())
		return FALSE;

	if(!InitHost())
		return FALSE;

	return TRUE;
}

// ---------------------------------------------------------------------------------------------

BOOL CCommCore::InitHost()
{
	_log_message("InitHost()");

	m_uAddrCount = 0;

#ifdef _WIN32
	ULONG bufLen = 15000;
	PIP_ADAPTER_ADDRESSES pAddresses = NULL;
	ULONG ret;

	do {
		pAddresses = (PIP_ADAPTER_ADDRESSES)malloc(bufLen);
		if (!pAddresses)
			return FALSE;

		ret = GetAdaptersAddresses(AF_UNSPEC,
			GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
			GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_FRIENDLY_NAME,
			NULL, pAddresses, &bufLen);

		if (ret == ERROR_BUFFER_OVERFLOW) {
			free(pAddresses);
			pAddresses = NULL;
		}
	} while (ret == ERROR_BUFFER_OVERFLOW);

	if (ret != NO_ERROR) {
		if (pAddresses) free(pAddresses);
		return FALSE;
	}

	for (PIP_ADAPTER_ADDRESSES pCurr = pAddresses;
		pCurr && m_uAddrCount < 8;
		pCurr = pCurr->Next)
	{
		if (pCurr->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
		if (pCurr->OperStatus != IfOperStatusUp) continue;

		for (PIP_ADAPTER_UNICAST_ADDRESS pUnicast = pCurr->FirstUnicastAddress;
			pUnicast && m_uAddrCount < 8;
			pUnicast = pUnicast->Next)
		{
			sockaddr* sa = pUnicast->Address.lpSockaddr;
			if (sa->sa_family != AF_INET && sa->sa_family != AF_INET6)
				continue;
			PEER_ADDR pa;
			PeerAddr_FromSockaddr(pa, sa);
			m_dwAddrList[m_uAddrCount++] = pa;
		}
	}

	free(pAddresses);
#else
	{
		// Interim shim: platform_get_local_addresses still fills DWORD (IPv4).
		// Will be replaced when platform.cpp/h are converted.
		DWORD dwTemp[8];
		int n = platform_get_local_addresses(dwTemp, 8);
		for (int k = 0; k < n && m_uAddrCount < 8; k++) {
			PEER_ADDR pa;
			memset(&pa, 0, sizeof(pa));
			pa.m_Family = AF_INET;
			memcpy(pa.m_bBytes + 12, &dwTemp[k], 4);
			m_dwAddrList[m_uAddrCount++] = pa;
		}
	}

#endif

#ifdef __EMSCRIPTEN__
	// A browser sandbox has no real NIC to enumerate - getifaddrs() here calls socket(PF_NETLINK,...)
	// internally, which Emscripten's SOCKFS rejects with EAFNOSUPPORT (it only implements AF_INET),
	// so m_uAddrCount is architecturally always 0. That is NOT a network failure: this build's actual
	// transport is the WebSocket relay (web/cos_net.js -> server/cos_master.js), which assigns each
	// peer a virtual address server-side and never reads m_dwAddrList/m_uAddrCount to establish a
	// connection. The only consumers of these fields (CommLanDiscovery.cpp's subnet-broadcast loop,
	// CommInit.cpp's self-advertised peer address) already degrade gracefully to a no-op/0.0.0.0 when
	// the count is 0 - so treating an empty list as failure here only serves to make InitNetwork()
	// falsely fail on every call under Emscripten, which is exactly what was happening.
	return TRUE;
#else
	return (m_uAddrCount > 0);
#endif
}

// ---------------------------------------------------------------------------------------------

BOOL CCommCore::CloseNetwork()
{
	_log_message("CloseNetwork()");

	if(!CloseSocket())
		return FALSE;

#ifdef _WIN32
	if(WSACleanup()==SOCKET_ERROR)
		return FALSE;
#endif

	return TRUE;
}

// ---------------------------------------------------------------------------------------------

BOOL CCommCore::InitSocket()
{
	_log_message("InitSocket()");

	BOOL bDualStack = FALSE;

#ifdef __EMSCRIPTEN__
	// Web build: cos_net.h redirects socket calls to the virtual-UDP transport,
	// which expects sockaddr_in at its boundary. Keep classic AF_INET here.
	m_DataSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (m_DataSocket == INVALID_SOCKET)
		return FALSE;
#else
	// Native build: ONE dual-stack socket (AF_INET6 + IPV6_V6ONLY=0) accepts both
	// IPv4 and IPv6 peers on the same UDP port (v4 arrives as ::ffff:a.b.c.d).
	m_DataSocket = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
	if (m_DataSocket != INVALID_SOCKET) {
		int v6only = 0;
		if (setsockopt(m_DataSocket, IPPROTO_IPV6, IPV6_V6ONLY,
			(char*)&v6only, sizeof(v6only)) == 0) {
			bDualStack = TRUE;
		}
		else {
			fprintf(stderr, "[CC] IPV6_V6ONLY=0 failed (errno=%d) - IPv6 only socket\n", errno);
		}
	}
	else {
		fprintf(stderr, "[CC] AF_INET6 socket failed (errno=%d), falling back to IPv4\n", errno);
		m_DataSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	}
	if (m_DataSocket == INVALID_SOCKET)
		return FALSE;
#endif

#ifdef _WIN32
	u_long	lArgP = 0x01;
	if (ioctlsocket(m_DataSocket, FIONBIO, &lArgP) == SOCKET_ERROR)
		return FALSE;

	u_long	lMaxSize;
	int		iSizeOfMaxSize = sizeof(u_long);
	if (getsockopt(m_DataSocket, SOL_SOCKET, SO_MAX_MSG_SIZE, (char*)&lMaxSize, &iSizeOfMaxSize) == SOCKET_ERROR)
		return FALSE;

	m_uMaxMsgSize = (u_short)lMaxSize;
#else
	if (platform_set_nonblocking(m_DataSocket, 1) != 0)
		return FALSE;

	m_uMaxMsgSize = 65507; // Max UDP payload size
#endif

	if (bDualStack) {
		sockaddr_in6 locaddr;
		memset(&locaddr, 0, sizeof(locaddr));
		locaddr.sin6_family = AF_INET6;
		locaddr.sin6_addr = in6addr_any;
		locaddr.sin6_port = htons(DATA_PORT);
		if (bind(m_DataSocket, (sockaddr*)&locaddr, sizeof(locaddr)) == SOCKET_ERROR) {
			fprintf(stderr, "[CC] bind(port=%d) FAILED errno=%d\n", DATA_PORT, errno);
			return FALSE;
		}
	}
	else {
		sockaddr_in locaddr;
		memset(&locaddr, 0, sizeof(locaddr));
		locaddr.sin_family = AF_INET;
		locaddr.sin_addr.s_addr = htonl(INADDR_ANY);
		locaddr.sin_port = htons(DATA_PORT);
		if (bind(m_DataSocket, (sockaddr*)&locaddr, sizeof(locaddr)) == SOCKET_ERROR) {
			fprintf(stderr, "[CC] bind(port=%d) FAILED errno=%d\n", DATA_PORT, errno);
			return FALSE;
		}
	}

	fprintf(stderr, "[CC] InitSocket OK: socket=%d bound to port %d (%s)\n",
		(int)m_DataSocket, DATA_PORT, bDualStack ? "dual-stack v4+v6" : "IPv4 only");
	return TRUE;
}

// ---------------------------------------------------------------------------------------------

BOOL CCommCore::CloseSocket()
{
	_log_message("CloseSocket()");
	fprintf(stderr, "[CC] CloseSocket() socket=%d\n", (int)m_DataSocket);

	if(closesocket(m_DataSocket)==SOCKET_ERROR)
		return FALSE;

	return TRUE;
}

// ---------------------------------------------------------------------------------------------
