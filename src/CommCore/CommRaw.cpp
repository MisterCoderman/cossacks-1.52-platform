// RAW Frame encapsulation part
//
#include "CommCore.h"
#include <stdio.h>
#include <errno.h>

// ---------------------------------------------------------------------------------------------

BOOL CCommCore::ReSendFrame(u_short uFrameNum)
{

	sockaddr_storage		ssPeer;
	socklen_t				salen = PeerAddr_MakeSockaddr(
		m_FrameList[uFrameNum].m_PeerAddr,
		m_FrameList[uFrameNum].m_PeerPort,
		ssPeer);

	char szPeer[64];
	Sockaddr_LogStr(ssPeer, szPeer, sizeof(szPeer));

	m_dwNxBytes += m_FrameList[uFrameNum].m_uSize;

	if (sendto(m_DataSocket,
		(char*)m_FrameList[uFrameNum].m_lpFrame,
		m_FrameList[uFrameNum].m_uSize,
		0x00,
		(sockaddr*)&ssPeer,
		salen) == SOCKET_ERROR) {
		fprintf(stderr, "[CC] ReSend FAIL type=0x%02x to=%s errno=%d\n",
			m_FrameList[uFrameNum].m_lpFrame->m_uType, szPeer, errno);
		return FALSE;
	}

	fprintf(stderr, "[CC] ReSend OK type=0x%02x to=%s size=%u retry=%u\n",
		m_FrameList[uFrameNum].m_lpFrame->m_uType, szPeer,
		m_FrameList[uFrameNum].m_uSize,
		m_FrameList[uFrameNum].m_uRetrCount);

	return TRUE;
}


// ---------------------------------------------------------------------------------------------

BOOL CCommCore::SendRawPacket(PEER_ADDR			PeerAddr,
	PEER_PORT			PeerPort,
	u_short				uType,
	LPBYTE				lpbBuffer,
	u_short				uSize,
	BOOL				bSecureMessage,
	BOOL				bWaitForCompletion)
{
	sockaddr_storage	ssPeer;
	LPCC_PK_RAW_FRAME	lpRawFrame;
	u_short				uRawFrameSize;

	uRawFrameSize = RAW_FRAME_HEADER_SIZE + uSize;
	lpRawFrame = (LPCC_PK_RAW_FRAME)malloc(uRawFrameSize);
	assert(lpRawFrame);

	lpRawFrame->m_lProto = PROTO_ID;
	lpRawFrame->m_uType = uType;
	lpRawFrame->m_lStamp = bSecureMessage ? ++m_lStamp : 0x00;
	lpRawFrame->m_PeerId = m_piNumber;

	if (m_lStamp == MAX_PACKET_STAMP)
		m_lStamp = 0;

	memcpy(lpRawFrame->m_bData, lpbBuffer, uSize);

	socklen_t salen = PeerAddr_MakeSockaddr(PeerAddr, PeerPort, ssPeer);

	char szPeer[64];
	Sockaddr_LogStr(ssPeer, szPeer, sizeof(szPeer));

	m_dwTxBytes += uRawFrameSize;

#ifdef CC_DEBUG
	CHAR		szMsg[255];
	sprintf(szMsg, "call SendRawPacket()");
	DebugMessage(szMsg);

	sprintf(szMsg, "     To:	%s", szPeer);
	DebugMessage(szMsg);

	sprintf(szMsg, "     Type:	%u", lpRawFrame->m_uType);
	DebugMessage(szMsg);

	sprintf(szMsg, "     PeerId:	%u", lpRawFrame->m_PeerId);
	DebugMessage(szMsg);

	sprintf(szMsg, "     Size:	%u", uRawFrameSize);
	DebugMessage(szMsg);
#endif //CC_DEBUG

	int sendResult = sendto(m_DataSocket,
		(char*)lpRawFrame,
		uRawFrameSize,
		0x00,
		(sockaddr*)&ssPeer,
		salen);
	if (sendResult == SOCKET_ERROR)
	{
		fprintf(stderr, "[CC] sendto FAILED type=0x%02x to=%s size=%u errno=%d\n",
			uType, szPeer, uRawFrameSize, errno);
		free(lpRawFrame);
		return FALSE;
	}
	if (uType == CC_PT_TRY_CONNECT || uType == CC_PT_CONNECT_OK || uType == CC_PT_CONNECT_REJECT)
		fprintf(stderr, "[CC] sendto OK type=0x%02x to=%s size=%u sent=%d\n",
			uType, szPeer, uRawFrameSize, sendResult);

	if (!bSecureMessage) {
		free(lpRawFrame);
		return TRUE;
	};

	BOOL bRes = QueueAddPacket(PeerAddr,
		PeerPort,
		lpRawFrame,
		uRawFrameSize);

	if (!bRes)
		return FALSE;

	if (!bWaitForCompletion)
		return TRUE;

	DWORD dwSendTime = m_FrameList[m_uFrameCount - 1].m_dwSendTime;

	m_bBlockingCall = TRUE;

	while (QueuePacketExists(m_lStamp)) {
		ReceiveData(NULL);
		QueueProcess();
		if (lpIdleProc)
			lpIdleProc();
	};

	m_bBlockingCall = FALSE;

	return ((GetTickCount() - dwSendTime) < (RETRY_COUNT * RETRY_TIME));
}
