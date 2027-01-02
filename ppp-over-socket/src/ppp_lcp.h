/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * LCP (Link Control Protocol, RFC 1661) server side implementation.
 * Supports MRU, ACCM, Authentication-Protocol and Magic-Number plus
 * Echo-Request/Reply keepalive. All other options are rejected.
 */

#ifndef PPP_LCP_H
#define PPP_LCP_H

#include <cstdint>
#include "ppp_defs.h"
#include "ppp_fsm.h"

class PppServer;

class PppLcp {
public:
	PppLcp();

	void Init(PppServer* srv, bool allow_pap, bool allow_chap, bool require_auth,
	          bool prefer_pap = false);
	void ResetOptions();

	/* Process a received LCP packet (without the PPP protocol header) */
	void Input(const uint8_t* data, int len);
	void EchoTick(uint32_t ms);
	void SendProtocolReject(uint16_t rejected_protocol, const uint8_t* info, int len);

	PppFsm fsm;

	/* Options we proposed / negotiated (our ConfReq) */
	bool neg_mru;
	int mru;
	bool neg_asyncmap;
	uint32_t asyncmap;
	bool neg_auth;
	uint16_t auth_proto;
	uint8_t auth_alg;
	bool neg_magic;
	uint32_t magic;

	/* Options the peer proposed in its ConfReq */
	int his_mru;
	uint32_t his_asyncmap;

	/* Config */
	bool allow_pap;
	bool allow_chap;
	bool require_auth;
	/* Propose PAP before CHAP when both are allowed */
	bool prefer_pap;

	/* True when the peer rejected every authentication option we have */
	bool auth_negotiation_failed;

	/* Resulting authentication protocol that the *peer* must use towards us
	 * (0 = none, PPP_PROTO_PAP or PPP_PROTO_CHAP) */
	uint16_t peer_auth_proto;
	uint8_t peer_auth_alg;

	/* Echo keepalive */
	uint32_t echo_interval_ms;
	uint32_t echo_timer_ms;
	int echo_failure_limit;
	int echo_unanswered;
	uint32_t echo_seq;
	bool echo_failed;

	/* FSM callbacks (called by ppp_fsm through thunks) */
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
	/* First allowed authentication protocol in preferred order, 0 if none */
	uint16_t PickAuthProto(void) const;
	void SelectAuthProto(uint16_t proto);
};

#endif /* PPP_LCP_H */
