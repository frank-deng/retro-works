/*
 *  Copyright (C) 2026  frank-deng
 */



#include <cstring>
#include "ppp_fsm.h"
#include "ppp_log.h"

#define PPP_LOG(f, ...) do { (void)(f); LOG_MSG("PPP: " __VA_ARGS__); } while (0)

static void fsm_send_confreq(PppFsm* f, bool retransmit);
static void terminate_layer(PppFsm* f);
static void fsm_rconfreq(PppFsm* f, uint8_t id, const uint8_t* inp, int len);
static void fsm_rconfack(PppFsm* f, uint8_t id, const uint8_t* inp, int len);
static void fsm_rconfnakrej(PppFsm* f, uint8_t code, uint8_t id, const uint8_t* inp, int len);
static void fsm_rtermreq(PppFsm* f, uint8_t id, const uint8_t* inp, int len);
static void fsm_rtermack(PppFsm* f);
static void fsm_timeout(PppFsm* f);

void ppp_fsm_init(PppFsm* f, void* ctx, uint16_t protocol,
                  const PppFsmCallbacks* cb,
                  void (*send)(void* ctx, uint16_t protocol, const uint8_t* data, int len),
                  const char* name)
{
	memset(f, 0, sizeof(*f));
	f->ctx = ctx;
	f->cb = cb;
	f->send = send;
	f->protocol = protocol;
	f->name = name;
	f->state = PPP_FSM_INITIAL;
	f->flags = 0;
	f->id = 0;
	f->reqid = 0;
	f->seen_ack = false;
	f->maxconfreqtransmits = 10;
	f->maxtermtransmits = 2;
	f->maxnakloops = 5;
}

void ppp_fsm_lowerup(PppFsm* f)
{
	switch (f->state) {
	case PPP_FSM_INITIAL:
		f->state = PPP_FSM_CLOSED;
		break;
	case PPP_FSM_STARTING:
		f->state = PPP_FSM_CLOSED;
		ppp_fsm_open(f);
		break;
	default:
		break;
	}
}

void ppp_fsm_lowerdown(PppFsm* f)
{
	switch (f->state) {
	case PPP_FSM_CLOSED:
	case PPP_FSM_CLOSING:
		f->state = PPP_FSM_INITIAL;
		break;
	case PPP_FSM_STOPPED:
		f->state = PPP_FSM_STARTING;
		break;
	case PPP_FSM_STOPPING:
	case PPP_FSM_REQSENT:
	case PPP_FSM_ACKRCVD:
	case PPP_FSM_ACKSENT:
		f->state = PPP_FSM_INITIAL;
		break;
	case PPP_FSM_OPENED:
		if (f->cb->down) f->cb->down(f);
		f->state = PPP_FSM_INITIAL;
		break;
	default:
		break;
	}
	f->timeout_ms = 0;
}

void ppp_fsm_open(PppFsm* f)
{
	if (f->state == PPP_FSM_INITIAL || f->state == PPP_FSM_STARTING)
		f->state = PPP_FSM_CLOSED;
	switch (f->state) {
	case PPP_FSM_CLOSED:
	case PPP_FSM_STOPPED:
		fsm_send_confreq(f, false);
		f->state = PPP_FSM_REQSENT;
		break;
	default:
		break;
	}
}

void ppp_fsm_close(PppFsm* f)
{
	switch (f->state) {
	case PPP_FSM_STARTING:
	case PPP_FSM_CLOSED:
	case PPP_FSM_CLOSING:
	case PPP_FSM_STOPPING:
	case PPP_FSM_REQSENT:
	case PPP_FSM_ACKRCVD:
	case PPP_FSM_ACKSENT:
	case PPP_FSM_OPENED:
		terminate_layer(f);
		break;
	default:
		break;
	}
}

static void terminate_layer(PppFsm* f)
{
	if (f->state == PPP_FSM_OPENED && f->cb->down)
		f->cb->down(f);
	f->retransmits = f->maxtermtransmits;
	ppp_fsm_sdata(f, PPP_TERMREQ, ++f->id, NULL, 0);
	switch (f->state) {
	case PPP_FSM_CLOSED:
	case PPP_FSM_STOPPED:
	case PPP_FSM_CLOSING:
	case PPP_FSM_STOPPING:
		break;
	default:
		f->state = PPP_FSM_CLOSING;
		break;
	}
	f->timeout_ms = PPP_FSM_TIMEOUT_MS;
}

void ppp_fsm_sdata(PppFsm* f, uint8_t code, uint8_t id, const uint8_t* data, int len)
{
	uint8_t pkt[PPP_MAX_FRAME];
	if (len < 0 || len > PPP_MAX_FRAME - 4) return;
	pkt[0] = code;
	pkt[1] = id;
	ppp_put16(pkt + 2, (uint16_t)(len + 4));
	if (len > 0 && data) memcpy(pkt + 4, data, (size_t)len);
	if (f->send) f->send(f->ctx, f->protocol, pkt, len + 4);
}

static void fsm_send_confreq(PppFsm* f, bool retransmit)
{
	if (!retransmit) {
		f->id++;
		f->reqid = f->id;
		f->seen_ack = false;
		f->nakloops = 0;
		f->retransmits = f->maxconfreqtransmits;
	}
	uint8_t opts[PPP_MAX_FRAME];
	int pos = 0;
	if (f->cb->resetci == NULL || f->cb->addci == NULL) return;
	f->cb->addci(f, opts, &pos);
	if (pos < 0) pos = 0;
	if (pos > PPP_MAX_FRAME - 4) pos = PPP_MAX_FRAME - 4;
	uint8_t pkt[PPP_MAX_FRAME];
	pkt[0] = PPP_CONFREQ;
	pkt[1] = f->reqid;
	ppp_put16(pkt + 2, (uint16_t)(pos + 4));
	if (pos > 0) memcpy(pkt + 4, opts, (size_t)pos);
	if (f->send) f->send(f->ctx, f->protocol, pkt, pos + 4);
	f->timeout_ms = PPP_FSM_TIMEOUT_MS;
}

void ppp_fsm_tick(PppFsm* f, uint32_t ms)
{
	if (f->timeout_ms == 0) return;
	if (ms >= f->timeout_ms) {
		f->timeout_ms = 0;
		fsm_timeout(f);
	} else {
		f->timeout_ms -= ms;
	}
}

static void fsm_timeout(PppFsm* f)
{
	switch (f->state) {
	case PPP_FSM_CLOSING:
	case PPP_FSM_STOPPING:
		if (f->retransmits <= 0) {
			f->state = (f->state == PPP_FSM_CLOSING) ? PPP_FSM_CLOSED : PPP_FSM_STOPPED;
			if (f->cb->finished) f->cb->finished(f);
		} else {
			f->retransmits--;
			ppp_fsm_sdata(f, PPP_TERMREQ, f->id, NULL, 0);
			f->timeout_ms = PPP_FSM_TIMEOUT_MS;
		}
		break;
	case PPP_FSM_CLOSED:
	case PPP_FSM_STOPPED:
	case PPP_FSM_INITIAL:
	case PPP_FSM_STARTING:
	case PPP_FSM_OPENED:
		break;
	default: /* REQSENT, ACKRCVD, ACKSENT */
		if (f->retransmits <= 0) {
			PPP_LOG(f, "too many Configure-Request retransmits, closing");
			f->state = PPP_FSM_STOPPING;
			f->retransmits = f->maxtermtransmits;
			ppp_fsm_sdata(f, PPP_TERMREQ, ++f->id, NULL, 0);
			f->timeout_ms = PPP_FSM_TIMEOUT_MS;
		} else {
			f->retransmits--;
			fsm_send_confreq(f, true);
		}
		break;
	}
}

void ppp_fsm_input(PppFsm* f, const uint8_t* inp, int l)
{
	uint8_t buf[PPP_MAX_FRAME];
	if (l < PPP_CP_HEADERLEN) return;
	int len = ppp_get16(inp + 2);
	if (len < PPP_CP_HEADERLEN || len > l || len > (int)sizeof(buf)) return;
	uint8_t code = inp[0];
	uint8_t id = inp[1];
	int dlen = len - PPP_CP_HEADERLEN;
	if (dlen > 0) memcpy(buf, inp + PPP_CP_HEADERLEN, (size_t)dlen);

	if (code < PPP_CONFREQ || code > PPP_CODEREJ) {
		/* Unknown code: send Code-Reject */
		if (f->state != PPP_FSM_CLOSED && f->state != PPP_FSM_STOPPED &&
		    f->state != PPP_FSM_INITIAL && f->state != PPP_FSM_STARTING) {
			ppp_fsm_sdata(f, PPP_CODEREJ, ++f->id, inp, len);
		}
		return;
	}
	switch (code) {
	case PPP_CONFREQ: fsm_rconfreq(f, id, buf, dlen); break;
	case PPP_CONFACK: fsm_rconfack(f, id, buf, dlen); break;
	case PPP_CONFNAK:
	case PPP_CONFREJ: fsm_rconfnakrej(f, code, id, buf, dlen); break;
	case PPP_TERMREQ: fsm_rtermreq(f, id, buf, dlen); break;
	case PPP_TERMACK: fsm_rtermack(f); break;
	case PPP_CODEREJ:
		/* Peer could not understand a packet we sent. Log and continue. */
		PPP_LOG(f, "received Code-Reject (%d bytes)", dlen);
		break;
	}
}

static void fsm_rconfreq(PppFsm* f, uint8_t id, const uint8_t* inp, int len)
{
	switch (f->state) {
	case PPP_FSM_CLOSED:
		ppp_fsm_sdata(f, PPP_TERMACK, id, NULL, 0);
		return;
	case PPP_FSM_STOPPED:
	case PPP_FSM_CLOSING:
	case PPP_FSM_STOPPING:
		return;
	default:
		break;
	}

	uint8_t out[PPP_MAX_FRAME];
	int outlen = 0;
	int code = f->cb->reqci ? f->cb->reqci(f, inp, len, out, &outlen) : PPP_CONFACK;

	switch (code) {
	case PPP_CONFACK:
		ppp_fsm_sdata(f, PPP_CONFACK, id, inp, len);
		break;
	case PPP_CONFNAK:
		if (outlen > 0 && outlen <= (int)sizeof(out)) {
			ppp_fsm_sdata(f, PPP_CONFNAK, id, out, outlen);
		} else {
			ppp_fsm_sdata(f, PPP_CONFACK, id, inp, len);
		}
		f->nakloops++;
		if (f->nakloops > f->maxnakloops) {
			PPP_LOG(f, "too many Configure-Naks from peer");
			terminate_layer(f);
			return;
		}
		break;
	case PPP_CONFREJ:
	default:
		if (outlen > 0 && outlen <= (int)sizeof(out)) {
			ppp_fsm_sdata(f, PPP_CONFREJ, id, out, outlen);
		} else {
			ppp_fsm_sdata(f, PPP_CONFREJ, id, inp, len);
		}
		break;
	}

	if (code == PPP_CONFACK) {
		/* Only an accepted Configure-Request advances the state machine
		 * (RFC 1661 state table: RCR+ transitions). */
		switch (f->state) {
		case PPP_FSM_ACKRCVD:
		case PPP_FSM_ACKSENT:
			f->state = PPP_FSM_OPENED;
			f->timeout_ms = 0; /* no more Configure-Request retransmits */
			if (f->cb->up) f->cb->up(f);
			break;
		case PPP_FSM_REQSENT:
			f->state = PPP_FSM_ACKSENT;
			break;
		default:
			break;
		}
	}
}

static void fsm_rconfack(PppFsm* f, uint8_t id, const uint8_t* inp, int len)
{
	if (id != f->reqid || f->seen_ack) {
		/* Possibly a retransmitted Configure-Ack */
		return;
	}
	switch (f->state) {
	case PPP_FSM_REQSENT:
	case PPP_FSM_ACKRCVD:
	case PPP_FSM_ACKSENT:
	case PPP_FSM_OPENED:
		break;
	default:
		return;
	}
	int code = f->cb->ackci ? f->cb->ackci(f, inp, len) : 0;
	if (code != 0) {
		/* Peer's Ack doesn't match what we sent; resend Configure-Request */
		fsm_send_confreq(f, false);
		f->state = PPP_FSM_REQSENT;
		return;
	}
	switch (f->state) {
	case PPP_FSM_REQSENT:
		f->seen_ack = true;
		f->state = PPP_FSM_ACKRCVD;
		break;
	case PPP_FSM_ACKRCVD:
		break;
	case PPP_FSM_ACKSENT:
		f->seen_ack = true;
		f->state = PPP_FSM_OPENED;
		f->timeout_ms = 0; /* no more Configure-Request retransmits */
		if (f->cb->up) f->cb->up(f);
		break;
	default:
		break;
	}
}

static void fsm_rconfnakrej(PppFsm* f, uint8_t code, uint8_t id, const uint8_t* inp, int len)
{
	switch (f->state) {
	case PPP_FSM_REQSENT:
	case PPP_FSM_ACKRCVD:
	case PPP_FSM_ACKSENT:
	case PPP_FSM_OPENED:
		break;
	default:
		return;
	}
	if (id != f->reqid) return; /* not for our latest Configure-Request */

	if (code == PPP_CONFNAK) {
		f->nakloops++;
		if (f->nakloops > f->maxnakloops) {
			PPP_LOG(f, "too many Configure-Naks, closing");
			terminate_layer(f);
			return;
		}
		if (f->cb->nakci) f->cb->nakci(f, inp, len);
	} else {
		f->nakloops = 0;
		if (f->cb->rejci) f->cb->rejci(f, inp, len);
	}
	f->seen_ack = false;
	switch (f->state) {
	case PPP_FSM_OPENED:
		terminate_layer(f);
		break;
	default:
		fsm_send_confreq(f, false);
		f->state = PPP_FSM_REQSENT;
		break;
	}
}

static void fsm_rtermreq(PppFsm* f, uint8_t id, const uint8_t* inp, int len)
{
	(void)inp; (void)len;
	switch (f->state) {
	case PPP_FSM_ACKRCVD:
	case PPP_FSM_ACKSENT:
		f->state = PPP_FSM_REQSENT;
		break;
	case PPP_FSM_OPENED:
		if (f->cb->down) f->cb->down(f);
		ppp_fsm_sdata(f, PPP_TERMACK, id, NULL, 0);
		f->state = PPP_FSM_STOPPED;
		f->timeout_ms = 0;
		if (f->cb->finished) f->cb->finished(f);
		return;
	case PPP_FSM_CLOSED:
		ppp_fsm_sdata(f, PPP_TERMACK, id, NULL, 0);
		return;
	default:
		break;
	}
	ppp_fsm_sdata(f, PPP_TERMACK, id, NULL, 0);
}

static void fsm_rtermack(PppFsm* f)
{
	switch (f->state) {
	case PPP_FSM_CLOSING:
		f->state = PPP_FSM_CLOSED;
		f->timeout_ms = 0;
		if (f->cb->finished) f->cb->finished(f);
		break;
	case PPP_FSM_STOPPING:
		f->state = PPP_FSM_STOPPED;
		f->timeout_ms = 0;
		if (f->cb->finished) f->cb->finished(f);
		break;
	case PPP_FSM_ACKRCVD:
		f->state = PPP_FSM_REQSENT;
		break;
	default:
		break;
	}
}

