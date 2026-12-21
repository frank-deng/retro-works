/*
 *  Copyright (C) 2026  frank-deng
 */



#include <cstring>
#include <arpa/inet.h>
#include "ppp_ipcp.h"
#include "ppp_server.h"
#include "ppp_log.h"

static void ipcp_resetci_cb(PppFsm* f) { ((PppIpcp*)f->ctx)->DoResetCi(); }
static int  ipcp_cilen_cb(PppFsm* f) { return ((PppIpcp*)f->ctx)->DoCilen(); }
static void ipcp_addci_cb(PppFsm* f, uint8_t* out, int* len) { ((PppIpcp*)f->ctx)->DoAddCi(out, len); }
static int  ipcp_ackci_cb(PppFsm* f, const uint8_t* inp, int len) { return ((PppIpcp*)f->ctx)->DoAckCi(inp, len); }
static int  ipcp_nakci_cb(PppFsm* f, const uint8_t* inp, int len) { return ((PppIpcp*)f->ctx)->DoNakCi(inp, len); }
static int  ipcp_rejci_cb(PppFsm* f, const uint8_t* inp, int len) { return ((PppIpcp*)f->ctx)->DoRejCi(inp, len); }
static int  ipcp_reqci_cb(PppFsm* f, const uint8_t* inp, int len, uint8_t* out, int* outlen)
{
	return ((PppIpcp*)f->ctx)->DoReqCi(inp, len, out, outlen);
}
static void ipcp_up_cb(PppFsm* f) { ((PppIpcp*)f->ctx)->OnUp(); }
static void ipcp_down_cb(PppFsm* f) { ((PppIpcp*)f->ctx)->OnDown(); }
static void ipcp_finished_cb(PppFsm* f) { ((PppIpcp*)f->ctx)->OnFinished(); }

static const PppFsmCallbacks ipcp_callbacks = {
	ipcp_resetci_cb,
	ipcp_cilen_cb,
	ipcp_addci_cb,
	ipcp_ackci_cb,
	ipcp_nakci_cb,
	ipcp_rejci_cb,
	ipcp_reqci_cb,
	ipcp_up_cb,
	ipcp_down_cb,
	ipcp_finished_cb
};

static void ipcp_send_thunk(void* ctx, uint16_t protocol, const uint8_t* data, int len)
{
	PppIpcp* ipcp = (PppIpcp*)ctx;
	if (ipcp->server) ipcp->server->SendPacket(protocol, data, len);
}

PppIpcp::PppIpcp()
	: our_addr(0), peer_addr(0), dns_addr(0),
	  neg_addr(false), addr(0), neg_dns(false), dns(0),
	  peer_addr_acked(false), peer_dns_set(false), server(NULL)
{
}

void PppIpcp::Init(PppServer* srv, uint32_t our_address, uint32_t peer_address, uint32_t dns_address)
{
	server = srv;
	our_addr = our_address;
	peer_addr = peer_address;
	dns_addr = dns_address;
	ppp_fsm_init(&fsm, this, PPP_PROTO_IPCP, &ipcp_callbacks, ipcp_send_thunk, "IPCP");
	DoResetCi();
}

void PppIpcp::DoResetCi(void)
{
	neg_addr = true;
	addr = our_addr;
	neg_dns = (dns_addr != 0);
	dns = dns_addr;
	peer_addr_acked = false;
	peer_dns_set = false;
}

void PppIpcp::EncodeOptions(uint8_t* out, int* pos)
{
	int p = *pos;
	/* Addresses are kept in network byte order (struct in_addr.s_addr), so
	 * they are copied as-is instead of going through ppp_put32(), which
	 * would byte swap them on little-endian hosts. */
	if (neg_addr) {
		out[p] = IPCP_CI_ADDR; out[p+1] = 6;
		memcpy(out + p + 2, &addr, 4);
		p += 6;
	}
	if (neg_dns) {
		out[p] = IPCP_CI_MS_DNS1; out[p+1] = 6;
		memcpy(out + p + 2, &dns, 4);
		p += 6;
	}
	*pos = p;
}

int PppIpcp::DoCilen(void)
{
	int l = 0;
	if (neg_addr) l += 6;
	if (neg_dns) l += 6;
	return l;
}

void PppIpcp::DoAddCi(uint8_t* out, int* pos)
{
	EncodeOptions(out, pos);
}

int PppIpcp::DoAckCi(const uint8_t* inp, int len)
{
	uint8_t expected[64];
	int elen = 0;
	EncodeOptions(expected, &elen);
	if (elen != len || memcmp(expected, inp, (size_t)len) != 0) {
		LOG_MSG("PPP: IPCP ConfAck does not match our Configure-Request");
		return -1;
	}
	peer_addr_acked = true;
	return 0;
}

int PppIpcp::DoNakCi(const uint8_t* inp, int len)
{
	/*
	 * The peer proposed other values for our address or DNS. We must keep
	 * our address in sync with the slirp virtual network, so we ignore
	 * address suggestions; the peer will either accept ours or the
	 * negotiation will fail after a few attempts.
	 */
	const uint8_t* p = inp;
	const uint8_t* end = inp + len;
	while (p + 2 <= end) {
		uint8_t type = p[0];
		uint8_t olen = p[1];
		if (olen < 2 || p + olen > end) break;
		if (type == IPCP_CI_MS_DNS1 && olen == 6) {
			uint32_t v;
			memcpy(&v, p + 2, 4);
			if (v != 0 && v != dns_addr) {
				LOG_MSG("PPP: peer suggested DNS address, keeping configured one");
			}
		}
		p += olen;
	}
	return 0;
}

int PppIpcp::DoRejCi(const uint8_t* inp, int len)
{
	const uint8_t* p = inp;
	const uint8_t* end = inp + len;
	while (p + 2 <= end) {
		uint8_t type = p[0];
		uint8_t olen = p[1];
		if (olen < 2 || p + olen > end) break;
		if (type == IPCP_CI_ADDR) {
			/* Peer doesn't want our address option at all. Keep the
			 * address for routing purposes but stop proposing it. */
			neg_addr = false;
		} else if (type == IPCP_CI_MS_DNS1) {
			neg_dns = false;
		}
		p += olen;
	}
	return 0;
}

int PppIpcp::DoReqCi(const uint8_t* inp, int len, uint8_t* out, int* outlen)
{
	uint8_t nak[PPP_MAX_FRAME];
	int naklen = 0;
	uint8_t rej[PPP_MAX_FRAME];
	int rejlen = 0;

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
		case IPCP_CI_ADDR:
			if (olen != 6) {
				memcpy(rej + rejlen, p, olen); rejlen += olen;
			} else {
				uint32_t v;
				memcpy(&v, p + 2, 4);
				if (v == peer_addr) {
					/* Exactly the address we want to give the peer */
				} else {
					/* Assign our fixed address */
					nak[naklen++] = IPCP_CI_ADDR; nak[naklen++] = 6;
					memcpy(nak + naklen, &peer_addr, 4); naklen += 4;
				}
			}
			break;
		case IPCP_CI_ADDRS:
		case IPCP_CI_COMPRESSTYPE:
		case IPCP_CI_MS_WINS1:
		case IPCP_CI_MS_WINS2:
			/* Old-style addresses, VJ compression and WINS are not
			 * supported */
			memcpy(rej + rejlen, p, olen); rejlen += olen;
			break;
		case IPCP_CI_MS_DNS1:
		case IPCP_CI_MS_DNS2:
			if (olen != 6) {
				memcpy(rej + rejlen, p, olen); rejlen += olen;
			} else {
				uint32_t v;
				memcpy(&v, p + 2, 4);
				if (v == 0 && dns_addr != 0) {
					nak[naklen++] = type; nak[naklen++] = 6;
					memcpy(nak + naklen, &dns_addr, 4); naklen += 4;
				}
				/* Otherwise the peer asked for a specific DNS server;
				 * accept its choice. */
			}
			break;
		default:
			memcpy(rej + rejlen, p, olen); rejlen += olen;
			break;
		}
		p += olen;
	}

	if (rejlen > 0) {
		memcpy(out, rej, (size_t)rejlen);
		*outlen = rejlen;
		return PPP_CONFREJ;
	}
	if (naklen > 0) {
		memcpy(out, nak, (size_t)naklen);
		*outlen = naklen;
		return PPP_CONFNAK;
	}
	*outlen = 0;
	return PPP_CONFACK;
}

void PppIpcp::Input(const uint8_t* data, int len)
{
	if (len < PPP_CP_HEADERLEN) return;
	ppp_fsm_input(&fsm, data, len);
}

void PppIpcp::OnUp(void)
{
	char peer_buf[INET_ADDRSTRLEN], dns_buf[INET_ADDRSTRLEN];
	inet_ntop(AF_INET, &peer_addr, peer_buf, sizeof(peer_buf));
	inet_ntop(AF_INET, &dns_addr, dns_buf, sizeof(dns_buf));
	LOG_MSG("PPP: IPCP opened (peer %s, dns %s)", peer_buf, dns_buf);
	if (server) server->OnIpcpUp();
}

void PppIpcp::OnDown(void)
{
	if (server) server->OnIpcpDown();
}

void PppIpcp::OnFinished(void)
{
	if (server) server->OnIpcpFinished();
}

