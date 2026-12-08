// Logging stand-ins for the nfapi.dll exports ExitLag doesn't use under Wine
// (see nfapi.def). Each returns 0: NF_STATUS_SUCCESS, FALSE, or a count of 0.
// Generated alongside nfapi.def from the real DLL's export table.

void logmsg(const char *fmt, ...);

#define STUB(name) \
	long long stub_##name(void) \
	{ \
		static int seen; \
		if (!seen++) \
			logmsg("nfapi: unimplemented %s called", #name); \
		return 0; \
	}

STUB(nf_addBindingRule)
STUB(nf_addRule)
STUB(nf_addRuleEx)
STUB(nf_adjustProcessPriviledges)
STUB(nf_completeTCPConnectRequest)
STUB(nf_completeUDPConnectRequest)
STUB(nf_deleteBindingRules)
STUB(nf_deleteRules)
STUB(nf_getConnCount)
STUB(nf_getDriverType)
STUB(nf_getFlowCtlQueueParams)
STUB(nf_getProcessNameA)
STUB(nf_getProcessNameW)
STUB(nf_getTCPConnInfo)
STUB(nf_getTCPStat)
STUB(nf_getUDPConnInfo)
STUB(nf_getUDPStat)
STUB(nf_ipPostReceive)
STUB(nf_ipPostSend)
STUB(nf_registerDriver)
STUB(nf_registerDriverEx)
STUB(nf_setOptions)
STUB(nf_setRules)
STUB(nf_setTCPTimeout)
STUB(nf_tcpClose)
STUB(nf_tcpDisableFiltering)
STUB(nf_tcpIsProxy)
STUB(nf_tcpPostReceive)
STUB(nf_tcpPostSend)
STUB(nf_tcpSetConnectionState)
STUB(nf_tcpSetSockOpt)
STUB(nf_udpSetConnectionState)
STUB(nf_unRegisterDriver)
