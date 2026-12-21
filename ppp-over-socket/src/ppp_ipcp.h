/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * IPCP (RFC 1332) server side implementation.
 * Offers one fixed IP address to the peer plus a DNS server address.
 */

#ifndef PPP_IPCP_H
#define PPP_IPCP_H

#include <cstdint>
#include "ppp_defs.h"
#include "ppp_fsm.h"

class PppServer;

class PppIpcp {
public:
	PppIpcp();

	/* Addresses are in network byte order (struct in_addr.s_addr) */
	void Init(PppServer* srv, uint32_t our_address, uint32_t peer_address, uint32_t dns_address);
	void Input(const uint8_t* data, int len);

	PppFsm fsm;

	uint32_t our_addr;
	uint32_t peer_addr;
	uint32_t dns_addr;

	bool neg_addr;
	uint32_t addr;
	bool neg_dns;
	uint32_t dns;

	bool peer_addr_acked;
	bool peer_dns_set;

	/* FSM callbacks */
	void DoResetCi(void);
	int DoCilen(void);
	void DoAddCi(uint8_t* out, int* pos);
	int DoAckCi(const uint8_t* inp, int len);
	int DoNakCi(const uint8_t* inp, int len);
	int DoRejCi(const uint8_t* inp, int len);
	int DoReqCi(const uint8_t* inp, int len, uint8_t* out, int* outlen);
	void OnUp(void);
	void OnDown(void);
	void OnFinished(void);

	PppServer* server;

private:
	void EncodeOptions(uint8_t* out, int* pos);
};

#endif /* PPP_IPCP_H */
