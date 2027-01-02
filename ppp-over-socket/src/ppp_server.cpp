/*
 *  Copyright (C) 2026  frank-deng
 */

#include <cstring>
#include <cstdio>
#include <string>

#include <arpa/inet.h>

#include "ppp_server.h"
#include "ppp_log.h"

int ppp_log_enabled = 1;

void PPP_SelfTest(void)
{
	/* RFC 1321 test vectors */
	static const char* vec_in[3] = { "", "a", "abc" };
	static const char* vec_out[3] = {
		"d41d8cd98f00b204e9800998ecf8427e",
		"0cc175b9c0f1b6a831c399e269772661",
		"900150983cd24fb0d6963f7d28e17f72"
	};
	for (int i = 0; i < 3; i++) {
		uint8_t digest[16];
		ppp_md5_buffer((const uint8_t*)vec_in[i], strlen(vec_in[i]), digest);
		char hex[33];
		for (int j = 0; j < 16; j++) sprintf(&hex[j * 2], "%02x", digest[j]);
		hex[32] = 0;
		if (strcmp(hex, vec_out[i]) != 0) {
			LOG_MSG("selftest FAILED (MD5 vector %d: got %s)", i, hex);
			return;
		}
	}
	uint16_t fcs = PppHdlcSender::Fcs16((const uint8_t*)"123456789", 9, 0xffff) ^ 0xffff;
	if (fcs != 0x906e) {
		LOG_MSG("selftest FAILED (FCS16 got 0x%04x)", fcs);
		return;
	}
	LOG_MSG("selftest passed");
}

/* ------------------------------------------------------------------ */
/* PppServer                                                          */
/* ------------------------------------------------------------------ */

static uint32_t ppp_ipv4_net(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
	uint8_t v[4] = { a, b, c, d };
	uint32_t r = 0;
	memcpy(&r, v, 4);
	return r;
}

static void ppp_rx_frame_thunk(void* ctx, const uint8_t* frame, size_t len)
{
	((PppServer*)ctx)->OnFrame(frame, len);
}

static void ppp_auth_send_thunk(void* ctx, uint16_t protocol, const uint8_t* data, int len)
{
	((PppServer*)ctx)->SendPacket(protocol, data, len);
}

static void ppp_auth_result_thunk(void* ctx, bool ok)
{
	((PppServer*)ctx)->OnAuthResult(ok);
}

static void ppp_slirp_ipv4_thunk(void* ctx, const uint8_t* ip, int len)
{
	((PppServer*)ctx)->OnSlirpIPv4(ip, len);
}

PppServer::PppServer()
	: tx_pos(0), state(STATE_IDLE),
	  guest_ip(0), gateway_ip(0), dns_ip(0), mtu(PPP_DEF_MRU),
	  started(false), closed(false), closing(false),
	  ipcp_started(false), slirp_attached(false),
	  closing_deadline_ms(0)
{
}

void PppServer::LoadSlirpAddresses(void)
{
	uint32_t g = 0, gw = 0, d = 0;
	int m = PPP_DEF_MRU;
	if (slirp.Available()) {
		slirp.GetConfig(&g, &gw, &d, &m);
		guest_ip = g;
		gateway_ip = gw;
		dns_ip = d;
		if (m >= PPP_MIN_MRU && m <= PPP_DEF_MRU) mtu = m;
		else mtu = PPP_DEF_MRU;
	} else {
		guest_ip   = ppp_ipv4_net(10, 0, 2, 15);
		gateway_ip = ppp_ipv4_net(10, 0, 2, 2);
		dns_ip     = ppp_ipv4_net(10, 0, 2, 3);
		mtu = PPP_DEF_MRU;
	}
}

void PppServer::Start(const PppConfig& config)
{
	if (started) return;
	started = true;
	cfg = config;

	if (!slirp.Available()) {
		if (!slirp.Init(cfg.network, cfg.netmask, cfg.host_addr,
		                cfg.dns_addr, cfg.dhcp_start, cfg.mtu)) {
			LOG_MSG("warning: slirp backend failed to initialize");
		}
	}
	slirp.SetPortRemaps(cfg.tcp_port_remaps, cfg.udp_port_remaps);
	LoadSlirpAddresses();

	char guest_buf[INET_ADDRSTRLEN], gw_buf[INET_ADDRSTRLEN], dns_buf[INET_ADDRSTRLEN];
	inet_ntop(AF_INET, &guest_ip, guest_buf, sizeof(guest_buf));
	inet_ntop(AF_INET, &gateway_ip, gw_buf, sizeof(gw_buf));
	inet_ntop(AF_INET, &dns_ip, dns_buf, sizeof(dns_buf));
	LOG_MSG("starting session (guest %s, gateway %s, dns %s)", guest_buf, gw_buf, dns_buf);

	rx.Init(ppp_rx_frame_thunk, this);
	rx.SetAccm(PPP_ACCM_DEFAULT);

	auth_cfg.allow_pap = cfg.allow_pap;
	auth_cfg.allow_chap = cfg.allow_chap;
	auth_cfg.require_auth = cfg.require_auth;
	auth_cfg.users = cfg.users;
	auth_cfg.server_name = cfg.server_name;

	lcp.Init(this, cfg.allow_pap, cfg.allow_chap, cfg.require_auth, cfg.prefer_pap);
	lcp.echo_interval_ms = cfg.echo_interval_sec * 1000u;
	lcp.echo_failure_limit = cfg.echo_failure;
	lcp.echo_timer_ms = lcp.echo_interval_ms;

	ipcp.Init(this, gateway_ip, guest_ip, dns_ip);

	auth.SetConfig(&auth_cfg);
	auth.SetSender(this, ppp_auth_send_thunk);
	auth.SetResultCallback(this, ppp_auth_result_thunk);
	auth.Reset();

	state = STATE_LCP;
	ppp_fsm_lowerup(&lcp.fsm);
	ppp_fsm_open(&lcp.fsm);
}

void PppServer::FeedBytes(const uint8_t* data, size_t len)
{
	if (closed || !started) return;
	for (size_t i = 0; i < len; i++) rx.Feed(data[i]);
}

size_t PppServer::TakeBytes(uint8_t* out, size_t maxlen)
{
	if (closed) return 0;
	size_t n = 0;
	while (n < maxlen && tx_pos < tx_q.size()) {
		out[n++] = tx_q[tx_pos++];
	}
	if (tx_pos >= tx_q.size()) {
		tx_q.clear();
		tx_pos = 0;
	}
	if (closing && n == 0 && tx_q.empty()) {
		closed = true;
		state = STATE_CLOSED;
	}
	return n;
}

void PppServer::Tick(uint32_t ms)
{
	if (!started || closed) return;
	ppp_fsm_tick(&lcp.fsm, ms);
	if (ipcp_started) ppp_fsm_tick(&ipcp.fsm, ms);
	if (state == STATE_AUTH) auth.Tick(ms);
	lcp.EchoTick(ms);

	if (closing) {
		if (closing_deadline_ms > ms) {
			closing_deadline_ms -= ms;
		} else {
			closing_deadline_ms = 0;
			if (tx_q.empty() || tx_pos >= tx_q.size()) {
				closed = true;
				state = STATE_CLOSED;
			}
		}
	}

	if (slirp_attached) {
		slirp.Poll();
	}
}

void PppServer::SendPacket(uint16_t protocol, const uint8_t* data, int len)
{
	if (closed || len < 0 || len > PPP_MAX_FRAME - 4) return;
	uint8_t frame[PPP_MAX_FRAME];
	/* Always use the address-and-control fields and a 2 byte protocol.
	 * PFC/ACFC are rejected during LCP negotiation. */
	frame[0] = 0xff;
	frame[1] = 0x03;
	ppp_put16(frame + 2, protocol);
	if (len > 0 && data) memcpy(frame + 4, data, (size_t)len);
	if (cfg.log) {
		if (protocol == PPP_PROTO_LCP || protocol == PPP_PROTO_IPCP) {
			LOG_MSG("send proto 0x%04x code %d id %d len %d",
			        protocol, len > 0 ? data[0] : -1, len > 1 ? data[1] : -1, len);
		} else if (protocol == PPP_PROTO_IP) {
			LOG_MSG("send IPv4 packet (%d bytes)", len);
		} else {
			LOG_MSG("send proto 0x%04x (%d bytes)", protocol, len);
		}
	}
	PppHdlcSender::Encode(frame, (size_t)len + 4, PPP_ACCM_DEFAULT, tx_q);
}

void PppServer::OnFrame(const uint8_t* frame, size_t len)
{
	if (closed) return;
	const uint8_t* p = frame;
	size_t l = len;
	if (l >= 2 && p[0] == 0xff && p[1] == 0x03) {
		p += 2;
		l -= 2;
	}
	if (l < 1) return;
	uint16_t proto;
	if (p[0] & 0x01) {
		proto = p[0];
		p += 1; l -= 1;
	} else {
		if (l < 2) return;
		proto = ppp_get16(p);
		p += 2; l -= 2;
	}

	if (cfg.log) {
		LOG_MSG("recv proto 0x%04x (%d bytes)", proto, (int)l);
	}

	if (proto == PPP_PROTO_LCP) {
		lcp.Input(p, (int)l);
		return;
	}
	if (proto == PPP_PROTO_PAP) {
		if (state == STATE_AUTH) auth.PapInput(p, (int)l);
		return;
	}
	if (proto == PPP_PROTO_CHAP) {
		if (state == STATE_AUTH) auth.ChapInput(p, (int)l);
		return;
	}
	if (proto == PPP_PROTO_IPCP) {
		if (ipcp_started && (state == STATE_IPCP || state == STATE_NETWORK)) {
			ipcp.Input(p, (int)l);
		}
		return;
	}
	if (proto == PPP_PROTO_IP) {
		if (state == STATE_NETWORK && ipcp.fsm.state == PPP_FSM_OPENED) {
			if ((int)l > 0 && (int)l <= mtu) {
				slirp.SendIPv4(p, (int)l);
			}
		}
		return;
	}
	if (lcp.fsm.state == PPP_FSM_OPENED) {
		lcp.SendProtocolReject(proto, p, (int)l);
	}
}

void PppServer::OnLcpUp(void)
{
	if (cfg.log) LOG_MSG("LCP opened");
	StartAuth();
}

void PppServer::StartAuth(void)
{
	if (lcp.auth_negotiation_failed || (cfg.require_auth && lcp.peer_auth_proto == 0)) {
		CloseLink("peer did not agree to a supported authentication protocol");
		return;
	}
	if (lcp.peer_auth_proto == 0) {
		StartIpcp();
		return;
	}
	state = STATE_AUTH;
	auth.Reset();
	if (lcp.peer_auth_proto == PPP_PROTO_CHAP) {
		LOG_MSG("authenticating peer with CHAP-MD5");
		auth.ChapStart();
	} else if (lcp.peer_auth_proto == PPP_PROTO_PAP) {
		LOG_MSG("authenticating peer with PAP");
		auth.PapStart();
	} else {
		CloseLink("unsupported authentication protocol");
	}
}

void PppServer::OnAuthResult(bool ok)
{
	if (state != STATE_AUTH) return;
	if (!ok) {
		CloseLink("authentication failed");
		return;
	}
	StartIpcp();
}

void PppServer::StartIpcp(void)
{
	state = STATE_IPCP;
	ipcp_started = true;
	ppp_fsm_lowerup(&ipcp.fsm);
	ppp_fsm_open(&ipcp.fsm);
}

void PppServer::OnLcpDown(void)
{
	if (cfg.log) LOG_MSG("LCP down");
	if (slirp_attached) {
		slirp.Detach();
		slirp_attached = false;
	}
	if (ipcp_started) {
		ppp_fsm_lowerdown(&ipcp.fsm);
		ipcp_started = false;
	}
	if (state != STATE_CLOSING && state != STATE_CLOSED) state = STATE_CLOSING;
}

void PppServer::OnLcpFinished(void)
{
	if (cfg.log) LOG_MSG("LCP finished");
	if (state != STATE_CLOSED) {
		state = STATE_CLOSING;
		closing = true;
		if (closing_deadline_ms == 0 || closing_deadline_ms > 300)
			closing_deadline_ms = 300;
	}
}

void PppServer::OnEchoFailure(void)
{
	CloseLink("LCP echo keepalive timeout");
}

void PppServer::OnIpcpUp(void)
{
	state = STATE_NETWORK;
	PppSlirpSink sink;
	sink.on_ipv4 = ppp_slirp_ipv4_thunk;
	sink.ctx = this;
	if (!slirp.Attach(&sink)) {
		CloseLink("slirp backend not available");
		return;
	}
	slirp_attached = true;
	slirp.AnnounceGuest(guest_ip);
	if (cfg.log) LOG_MSG("network phase started");
}

void PppServer::OnIpcpDown(void)
{
	if (slirp_attached) {
		slirp.Detach();
		slirp_attached = false;
	}
}

void PppServer::OnIpcpFinished(void)
{
	if (cfg.log) LOG_MSG("IPCP finished");
}

void PppServer::OnSlirpIPv4(const uint8_t* ip, int len)
{
	if (closed || state != STATE_NETWORK) return;
	if (len < 20 || len > mtu) return;
	SendPacket(PPP_PROTO_IP, ip, len);
}

void PppServer::CloseLink(const char* reason)
{
	if (closed || closing) return;
	LOG_MSG("closing link (%s)", reason);
	closing = true;
	state = STATE_CLOSING;
	closing_deadline_ms = 3000;
	ppp_fsm_close(&lcp.fsm);
}
