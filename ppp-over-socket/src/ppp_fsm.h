/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * Generic PPP Control Protocol state machine (RFC 1661).
 * Used for both LCP and IPCP.
 */

#ifndef PPP_FSM_H
#define PPP_FSM_H

#include <cstdint>
#include "ppp_defs.h"

struct PppFsm;

struct PppFsmCallbacks {
	void (*resetci)(PppFsm* f);
	int  (*cilen)(PppFsm* f);
	void (*addci)(PppFsm* f, uint8_t* out, int* len);
	int  (*ackci)(PppFsm* f, const uint8_t* inp, int len); /* 0 = ok */
	int  (*nakci)(PppFsm* f, const uint8_t* inp, int len);
	int  (*rejci)(PppFsm* f, const uint8_t* inp, int len);
	/* Decide about a received Configure-Request. Returns PPP_CONFACK,
	 * PPP_CONFNAK or PPP_CONFREJ. For NAK/REJ, 'out'/'outlen' receives
	 * the option list to send back. */
	int  (*reqci)(PppFsm* f, const uint8_t* inp, int len, uint8_t* out, int* outlen);
	void (*up)(PppFsm* f);
	void (*down)(PppFsm* f);
	void (*finished)(PppFsm* f);
};

enum PppFsmState {
	PPP_FSM_INITIAL = 0,
	PPP_FSM_STARTING,
	PPP_FSM_CLOSED,
	PPP_FSM_STOPPED,
	PPP_FSM_CLOSING,
	PPP_FSM_STOPPING,
	PPP_FSM_REQSENT,
	PPP_FSM_ACKRCVD,
	PPP_FSM_ACKSENT,
	PPP_FSM_OPENED
};

static const int PPP_FSM_OPT_PASSIVE = 1;
static const int PPP_FSM_OPT_SILENT  = 2;
static const uint32_t PPP_FSM_TIMEOUT_MS = 3000;

struct PppFsm {
	void* ctx;
	const PppFsmCallbacks* cb;
	void (*send)(void* ctx, uint16_t protocol, const uint8_t* data, int len);
	uint16_t protocol;
	int state;
	int flags;
	uint8_t id;         /* id of last packet we sent */
	uint8_t reqid;      /* id of last Configure-Request we sent */
	bool seen_ack;
	int retransmits;
	int maxconfreqtransmits;
	int maxtermtransmits;
	int nakloops;
	int maxnakloops;
	uint32_t timeout_ms; /* ms until retransmit timeout, 0 = none */
	const char* name;
};

void ppp_fsm_init(PppFsm* f, void* ctx, uint16_t protocol,
                  const PppFsmCallbacks* cb,
                  void (*send)(void* ctx, uint16_t protocol, const uint8_t* data, int len),
                  const char* name);
void ppp_fsm_lowerup(PppFsm* f);
void ppp_fsm_lowerdown(PppFsm* f);
void ppp_fsm_open(PppFsm* f);
void ppp_fsm_close(PppFsm* f);
void ppp_fsm_input(PppFsm* f, const uint8_t* inp, int len);
void ppp_fsm_sdata(PppFsm* f, uint8_t code, uint8_t id, const uint8_t* data, int len);
void ppp_fsm_tick(PppFsm* f, uint32_t ms);

#endif /* PPP_FSM_H */
