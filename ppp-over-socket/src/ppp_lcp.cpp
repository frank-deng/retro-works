/*
 *  Copyright (C) 2026  frank-deng
 */



#include <cstring>
#include <ctime>
#include "ppp_lcp.h"
#include "ppp_server.h"
#include "ppp_log.h"

static uint32_t lcp_random_magic(void)
{
	static uint32_t seed = 0;
	if (seed == 0) seed = (uint32_t)time(NULL) ^ 0x5a5a1234u ^ (uint32_t)(uintptr_t)&seed;
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	if (seed == 0) seed = 0x10203040u;
	return seed;
}

static void append_auth_nak(uint8_t* nak, int* len, uint16_t proto)
{
	int n = *len;
	nak[n++] = LCP_CI_AUTHTYPE;
	if (proto == PPP_PROTO_CHAP) {
		nak[n++] = 5;
		ppp_put16(nak + n, PPP_PROTO_CHAP); n += 2;
		nak[n++] = CHAP_ALG_MD5;
	} else {
		nak[n++] = 4;
		ppp_put16(nak + n, proto); n += 2;
	}
	*len = n;
}

/* --- FSM callback thunks --- */

static void lcp_resetci_cb(PppFsm* f) { ((PppLcp*)f->ctx)->DoResetCi(); }
static int  lcp_cilen_cb(PppFsm* f) { return ((PppLcp*)f->ctx)->DoCilen(); }
static void lcp_addci_cb(PppFsm* f, uint8_t* out, int* len) { ((PppLcp*)f->ctx)->DoAddCi(out, len); }
static int  lcp_ackci_cb(PppFsm* f, const uint8_t* inp, int len) { return ((PppLcp*)f->ctx)->DoAckCi(inp, len); }
static int  lcp_nakci_cb(PppFsm* f, const uint8_t* inp, int len) { return ((PppLcp*)f->ctx)->DoNakCi(inp, len); }
static int  lcp_rejci_cb(PppFsm* f, const uint8_t* inp, int len) { return ((PppLcp*)f->ctx)->DoRejCi(inp, len); }
static int  lcp_reqci_cb(PppFsm* f, const uint8_t* inp, int len, uint8_t* out, int* outlen)
{
	return ((PppLcp*)f->ctx)->DoReqCi(inp, len, out, outlen);
}
static void lcp_up_cb(PppFsm* f) { ((PppLcp*)f->ctx)->OnUp(); }
static void lcp_down_cb(PppFsm* f) { ((PppLcp*)f->ctx)->OnDown(); }
static void lcp_finished_cb(PppFsm* f) { ((PppLcp*)f->ctx)->OnFinished(); }

static const PppFsmCallbacks lcp_callbacks = {
	lcp_resetci_cb,
	lcp_cilen_cb,
	lcp_addci_cb,
	lcp_ackci_cb,
	lcp_nakci_cb,
	lcp_rejci_cb,
	lcp_reqci_cb,
	lcp_up_cb,
	lcp_down_cb,
	lcp_finished_cb
};

static void lcp_send_thunk(void* ctx, uint16_t protocol, const uint8_t* data, int len)
{
	PppLcp* lcp = (PppLcp*)ctx;
	if (lcp->server) lcp->server->SendPacket(protocol, data, len);
}

PppLcp::PppLcp()
	: neg_mru(false), mru(PPP_DEF_MRU), neg_asyncmap(false), asyncmap(0),
	  neg_auth(false), auth_proto(0), auth_alg(0), neg_magic(false), magic(0),
	  his_mru(PPP_DEF_MRU), his_asyncmap(0),
	  allow_pap(true), allow_chap(true), require_auth(true), prefer_pap(false),
	  auth_negotiation_failed(false), peer_auth_proto(0), peer_auth_alg(0),
	  echo_interval_ms(0), echo_timer_ms(0), echo_failure_limit(4),
	  echo_unanswered(0), echo_seq(0), echo_failed(false),
	  server(NULL)
{
}

void PppLcp::Init(PppServer* srv, bool ap, bool ac, bool req, bool pp)
{
	server = srv;
	allow_pap = ap;
	allow_chap = ac;
	require_auth = req;
	prefer_pap = pp;
	ppp_fsm_init(&fsm, this, PPP_PROTO_LCP, &lcp_callbacks, lcp_send_thunk, "LCP");
	ResetOptions();
}

uint16_t PppLcp::PickAuthProto(void) const
{
	if (prefer_pap) {
		if (allow_pap) return PPP_PROTO_PAP;
		if (allow_chap) return PPP_PROTO_CHAP;
	} else {
		if (allow_chap) return PPP_PROTO_CHAP;
		if (allow_pap) return PPP_PROTO_PAP;
	}
	return 0;
}

void PppLcp::SelectAuthProto(uint16_t proto)
{
	if (proto == PPP_PROTO_PAP) {
		neg_auth = true;
		auth_proto = PPP_PROTO_PAP;
		auth_alg = 0;
	} else if (proto == PPP_PROTO_CHAP) {
		neg_auth = true;
		auth_proto = PPP_PROTO_CHAP;
		auth_alg = CHAP_ALG_MD5;
	} else {
		neg_auth = false;
		auth_proto = 0;
		auth_alg = 0;
	}
}

void PppLcp::ResetOptions()
{
	neg_mru = true;
	mru = PPP_DEF_MRU;
	neg_asyncmap = true;
	asyncmap = PPP_ACCM_DEFAULT;
	SelectAuthProto(PickAuthProto());
	neg_magic = true;
	magic = lcp_random_magic();
	his_mru = PPP_DEF_MRU;
	his_asyncmap = 0;
	auth_negotiation_failed = false;
	peer_auth_proto = 0;
	peer_auth_alg = 0;
}

void PppLcp::EncodeOptions(uint8_t* out, int* pos)
{
	int p = *pos;
	if (neg_mru) {
		out[p] = LCP_CI_MRU; out[p+1] = 4;
		ppp_put16(out + p + 2, (uint16_t)mru);
		p += 4;
	}
	if (neg_asyncmap) {
		out[p] = LCP_CI_ASYNCMAP; out[p+1] = 6;
		ppp_put32(out + p + 2, asyncmap);
		p += 6;
	}
	if (neg_auth) {
		if (auth_proto == PPP_PROTO_CHAP) {
			out[p] = LCP_CI_AUTHTYPE; out[p+1] = 5;
			ppp_put16(out + p + 2, PPP_PROTO_CHAP);
			out[p+4] = auth_alg;
			p += 5;
		} else if (auth_proto == PPP_PROTO_PAP) {
			out[p] = LCP_CI_AUTHTYPE; out[p+1] = 4;
			ppp_put16(out + p + 2, PPP_PROTO_PAP);
			p += 4;
		}
	}
	if (neg_magic) {
		out[p] = LCP_CI_MAGICNUMBER; out[p+1] = 6;
		ppp_put32(out + p + 2, magic);
		p += 6;
	}
	*pos = p;
}

void PppLcp::DoResetCi(void)
{
	ResetOptions();
}

int PppLcp::DoCilen(void)
{
	int l = 0;
	if (neg_mru) l += 4;
	if (neg_asyncmap) l += 6;
	if (neg_auth) {
		if (auth_proto == PPP_PROTO_CHAP) l += 5;
		else if (auth_proto == PPP_PROTO_PAP) l += 4;
	}
	if (neg_magic) l += 6;
	return l;
}

void PppLcp::DoAddCi(uint8_t* out, int* pos)
{
	EncodeOptions(out, pos);
}

int PppLcp::DoAckCi(const uint8_t* inp, int len)
{
	uint8_t expected[PPP_MAX_FRAME];
	int elen = 0;
	EncodeOptions(expected, &elen);
	if (elen != len || memcmp(expected, inp, (size_t)len) != 0) {
		LOG_MSG("LCP ConfAck does not match our Configure-Request");
		return -1;
	}
	/* The peer acknowledged our authentication option: this decides which
	 * protocol it must use to authenticate itself to us. */
	if (neg_auth) {
		peer_auth_proto = auth_proto;
		peer_auth_alg = auth_alg;
	} else {
		peer_auth_proto = 0;
		peer_auth_alg = 0;
	}
	LOG_MSG("LCP options acknowledged (MRU %d, %s)", mru,
	        neg_auth ? (auth_proto == PPP_PROTO_CHAP ? "CHAP-MD5" : "PAP") : "no auth");
	return 0;
}

int PppLcp::DoNakCi(const uint8_t* inp, int len)
{
	const uint8_t* p = inp;
	const uint8_t* end = inp + len;
	while (p + 2 <= end) {
		uint8_t type = p[0];
		uint8_t olen = p[1];
		if (olen < 2 || p + olen > end) break;
		if (type == LCP_CI_MRU && olen == 4) {
			uint16_t v = ppp_get16(p + 2);
			if (v >= PPP_MIN_MRU && v <= PPP_DEF_MRU) {
				mru = v;
			} else if (v > PPP_DEF_MRU) {
				mru = PPP_DEF_MRU;
			}
		} else if (type == LCP_CI_ASYNCMAP && olen == 6) {
			asyncmap = ppp_get32(p + 2);
		} else if (type == LCP_CI_MAGICNUMBER && olen == 6) {
			magic = ppp_get32(p + 2);
		} else if (type == LCP_CI_AUTHTYPE && olen >= 4) {
			/* Peer NAKed our authentication option and proposes another
			 * one; use it if we support it, otherwise fall back to our
			 * preferred protocol among the ones we allow. */
			uint16_t proto = ppp_get16(p + 2);
			bool peer_pap = (proto == PPP_PROTO_PAP);
			bool peer_chap_md5 = (proto == PPP_PROTO_CHAP && olen >= 5 && p[4] == CHAP_ALG_MD5);
			if (peer_pap && allow_pap) {
				SelectAuthProto(PPP_PROTO_PAP);
			} else if (peer_chap_md5 && allow_chap) {
				SelectAuthProto(PPP_PROTO_CHAP);
			} else if (!peer_pap && !peer_chap_md5) {
				/* MS-CHAP, EAP or CHAP with an algorithm we do not
				 * support: fall back to what we support. */
				uint16_t alt = PickAuthProto();
				if (alt) SelectAuthProto(alt);
				else auth_negotiation_failed = true;
			} else if (peer_chap_md5) {
				/* Peer wants CHAP-MD5, we only do PAP */
				if (allow_pap) SelectAuthProto(PPP_PROTO_PAP);
				else auth_negotiation_failed = true;
			} else {
				/* Peer wants PAP, we only do CHAP-MD5 */
				if (allow_chap) SelectAuthProto(PPP_PROTO_CHAP);
				else auth_negotiation_failed = true;
			}
		}
		p += olen;
	}
	(void)len;
	return 0;
}

int PppLcp::DoRejCi(const uint8_t* inp, int len)
{
	const uint8_t* p = inp;
	const uint8_t* end = inp + len;
	while (p + 2 <= end) {
		uint8_t type = p[0];
		uint8_t olen = p[1];
		if (olen < 2 || p + olen > end) break;
		switch (type) {
		case LCP_CI_MRU:
			neg_mru = false;
			break;
		case LCP_CI_ASYNCMAP:
			neg_asyncmap = false;
			break;
		case LCP_CI_MAGICNUMBER:
			neg_magic = false;
			break;
		case LCP_CI_AUTHTYPE:
			if (neg_auth) {
				uint16_t alt = 0;
				if (auth_proto == PPP_PROTO_CHAP && allow_pap) alt = PPP_PROTO_PAP;
				else if (auth_proto == PPP_PROTO_PAP && allow_chap) alt = PPP_PROTO_CHAP;
				if (alt) {
					LOG_MSG("peer rejected %s, falling back to %s",
					        auth_proto == PPP_PROTO_CHAP ? "CHAP-MD5" : "PAP",
					        alt == PPP_PROTO_PAP ? "PAP" : "CHAP-MD5");
					SelectAuthProto(alt);
				} else {
					LOG_MSG("peer rejected our authentication option");
					neg_auth = false;
					auth_negotiation_failed = true;
				}
			}
			break;
		default:
			break;
		}
		p += olen;
	}
	return 0;
}

int PppLcp::DoReqCi(const uint8_t* inp, int len, uint8_t* out, int* outlen)
{
	uint8_t nak[PPP_MAX_FRAME];
	int naklen = 0;
	uint8_t rej[PPP_MAX_FRAME];
	int rejlen = 0;

	his_mru = PPP_DEF_MRU;
	his_asyncmap = 0;

	const uint8_t* p = inp;
	const uint8_t* end = inp + len;
	while (p < end) {
		if (p + 2 > end) {
			*outlen = len;
			if (len > 0) memcpy(out, inp, (size_t)len);
			return PPP_CONFREJ;
		}
		uint8_t type = p[0];
		uint8_t olen = p[1];
		if (olen < 2 || p + olen > end) {
			*outlen = len;
			if (len > 0) memcpy(out, inp, (size_t)len);
			return PPP_CONFREJ;
		}
		switch (type) {
		case LCP_CI_MRU:
			if (olen != 4) {
				memcpy(rej + rejlen, p, olen); rejlen += olen;
			} else {
				uint16_t v = ppp_get16(p + 2);
				if (v < PPP_MIN_MRU) {
					nak[naklen++] = LCP_CI_MRU; nak[naklen++] = 4;
					ppp_put16(nak + naklen, PPP_MIN_MRU); naklen += 2;
				} else if (v > PPP_DEF_MRU) {
					nak[naklen++] = LCP_CI_MRU; nak[naklen++] = 4;
					ppp_put16(nak + naklen, PPP_DEF_MRU); naklen += 2;
				} else {
					his_mru = v;
				}
			}
			break;
		case LCP_CI_ASYNCMAP:
			if (olen != 6) {
				memcpy(rej + rejlen, p, olen); rejlen += olen;
			} else {
				his_asyncmap = ppp_get32(p + 2);
			}
			break;
		case LCP_CI_MAGICNUMBER:
			if (olen != 6) {
				memcpy(rej + rejlen, p, olen); rejlen += olen;
			} else {
				uint32_t pmagic = ppp_get32(p + 2);
				if (neg_magic && pmagic == magic) {
					/* Loopback detected: suggest a new magic number */
					nak[naklen++] = LCP_CI_MAGICNUMBER; nak[naklen++] = 6;
					ppp_put32(nak + naklen, lcp_random_magic()); naklen += 4;
				}
			}
			break;
		case LCP_CI_AUTHTYPE:
			if (olen >= 4 && ppp_get16(p + 2) == PPP_PROTO_PAP) {
				if (olen != 4) {
					memcpy(rej + rejlen, p, olen); rejlen += olen;
				} else if (!allow_pap) {
					/* Suggest what we are willing to do */
					uint16_t alt = PickAuthProto();
					if (alt) append_auth_nak(nak, &naklen, alt);
					else { memcpy(rej + rejlen, p, olen); rejlen += olen; }
				}
				/* else: accepted (we just record it implicitly) */
			} else if (olen >= 5 && ppp_get16(p + 2) == PPP_PROTO_CHAP) {
				uint8_t alg = p[4];
				if (olen == 5 && alg == CHAP_ALG_MD5 && allow_chap) {
					/* accepted */
				} else {
					/* We do not do CHAP, only CHAP-MD5, or the peer
					 * wants another CHAP algorithm. */
					uint16_t alt = PickAuthProto();
					if (alt) append_auth_nak(nak, &naklen, alt);
					else { memcpy(rej + rejlen, p, olen); rejlen += olen; }
				}
			} else {
				/* Unknown/Microsoft CHAP/EAP - offer what we support */
				uint16_t alt = PickAuthProto();
				if (alt) append_auth_nak(nak, &naklen, alt);
				else { memcpy(rej + rejlen, p, olen); rejlen += olen; }
			}
			break;
		default:
			/* Reject everything else (PFC, ACFC, Quality, Callback,
			 * Multilink, ...) */
			memcpy(rej + rejlen, p, olen); rejlen += olen;
			break;
		}
		p += olen;
	}

	if (rejlen > 0) {
		if (rejlen > PPP_MAX_FRAME) rejlen = PPP_MAX_FRAME;
		memcpy(out, rej, (size_t)rejlen);
		*outlen = rejlen;
		return PPP_CONFREJ;
	}
	if (naklen > 0) {
		if (naklen > PPP_MAX_FRAME) naklen = PPP_MAX_FRAME;
		memcpy(out, nak, (size_t)naklen);
		*outlen = naklen;
		return PPP_CONFNAK;
	}
	*outlen = 0;
	return PPP_CONFACK;
}

void PppLcp::Input(const uint8_t* data, int len)
{
	if (len < PPP_CP_HEADERLEN) return;
	uint8_t code = data[0];
	uint8_t id = data[1];
	if (code == PPP_ECHOREQ) {
		uint8_t payload[PPP_MAX_FRAME];
		ppp_put32(payload, magic);
		int plen = len - PPP_CP_HEADERLEN;
		if (plen > 4) {
			int extra = plen - 4;
			if (extra > PPP_MAX_FRAME - 4) extra = PPP_MAX_FRAME - 4;
			memcpy(payload + 4, data + PPP_CP_HEADERLEN + 4, (size_t)extra);
			plen = 4 + extra;
		} else {
			plen = 4;
		}
		ppp_fsm_sdata(&fsm, PPP_ECHOREP, id, payload, plen);
		return;
	}
	if (code == PPP_ECHOREP) {
		int plen = len - PPP_CP_HEADERLEN;
		if (plen >= 4) {
			uint32_t m = ppp_get32(data + PPP_CP_HEADERLEN);
			if (m == magic) {
				/* Some peers echo the request's magic number back instead
				 * of using their own; only log this, the reply still proves
				 * the peer is alive. */
				LOG_MSG("LCP Echo-Reply contains our own magic number");
			}
			echo_unanswered = 0;
		}
		return;
	}
	if (code == PPP_PROTREJ) {
		int plen = len - PPP_CP_HEADERLEN;
		if (plen >= 2) {
			uint16_t rej_proto = ppp_get16(data + PPP_CP_HEADERLEN);
			LOG_MSG("peer rejected protocol 0x%04x", rej_proto);
		}
		return;
	}
	if (code == PPP_DISCREQ || code == PPP_TIMEREM) {
		return;
	}
	if (code >= PPP_PROTREJ) return;
	ppp_fsm_input(&fsm, data, len);
}

void PppLcp::SendProtocolReject(uint16_t rejected_protocol, const uint8_t* info, int len)
{
	uint8_t payload[PPP_MAX_FRAME];
	if (len < 0) len = 0;
	if (len > PPP_MAX_FRAME - 2) len = PPP_MAX_FRAME - 2;
	ppp_put16(payload, rejected_protocol);
	if (len > 0 && info) memcpy(payload + 2, info, (size_t)len);
	ppp_fsm_sdata(&fsm, PPP_PROTREJ, ++fsm.id, payload, len + 2);
}

void PppLcp::EchoTick(uint32_t ms)
{
	if (!echo_interval_ms || echo_failed) return;
	if (fsm.state != PPP_FSM_OPENED) return;
	if (echo_timer_ms <= ms) {
		echo_timer_ms = echo_interval_ms;
		uint8_t payload[8];
		ppp_put32(payload, magic);
		ppp_put32(payload + 4, echo_seq);
		ppp_fsm_sdata(&fsm, PPP_ECHOREQ, (uint8_t)(echo_seq & 0xff), payload, 8);
		echo_seq++;
		echo_unanswered++;
		if (echo_unanswered > echo_failure_limit) {
			echo_failed = true;
			LOG_MSG("LCP echo keepalive lost %d times, closing link", echo_unanswered);
			if (server) server->OnEchoFailure();
		}
	} else {
		echo_timer_ms -= ms;
	}
}

void PppLcp::OnUp(void)
{
	echo_failed = false;
	echo_unanswered = 0;
	echo_timer_ms = echo_interval_ms;
	if (server) server->OnLcpUp();
}

void PppLcp::OnDown(void)
{
	if (server) server->OnLcpDown();
}

void PppLcp::OnFinished(void)
{
	if (server) server->OnLcpFinished();
}

