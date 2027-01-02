/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * Built-in PPP "ISP" server: drives the PPP protocol stack on top of a
 * byte stream and bridges IP packets to a private libslirp instance.
 */

#ifndef PPP_SERVER_H
#define PPP_SERVER_H

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

#include "ppp_defs.h"
#include "ppp_hdlc.h"
#include "ppp_fsm.h"
#include "ppp_lcp.h"
#include "ppp_ipcp.h"
#include "ppp_auth.h"
#include "slirp_backend.h"

struct PppConfig {
	bool allow_pap = true;
	bool allow_chap = true;
	bool prefer_pap = false; /* propose PAP before CHAP when both are allowed */
	bool require_auth = true;
	std::vector<PppUserEntry> users;
	std::string server_name = "ppp-over-socket";
	uint32_t echo_interval_sec = 30;
	int echo_failure = 4;
	bool log = false;

	/* slirp virtual network (defaults match libslirp's standard network) */
	std::string network = "10.0.2.0";
	std::string netmask = "255.255.255.0";
	std::string host_addr = "10.0.2.2";
	std::string dns_addr = "10.0.2.3";
	std::string dhcp_start = "10.0.2.15";
	int mtu = 1500;

	/* Outbound destination port remaps (guest -> outside):
	 *   [destination[/prefix]:]guest_port:mapped_port ... */
	std::string tcp_port_remaps;
	std::string udp_port_remaps;
};

class PppServer {
public:
	enum State {
		STATE_IDLE = 0,
		STATE_LCP,
		STATE_AUTH,
		STATE_IPCP,
		STATE_NETWORK,
		STATE_CLOSING,
		STATE_CLOSED
	};

	PppServer();

	void Start(const PppConfig& config);
	void FeedBytes(const uint8_t* data, size_t len);
	size_t TakeBytes(uint8_t* out, size_t maxlen);
	void Tick(uint32_t ms);
	bool IsClosed(void) const { return closed; }
	State GetState(void) const { return state; }

	void SendPacket(uint16_t protocol, const uint8_t* data, int len);

	/* Callbacks from the protocol layers */
	void OnLcpUp(void);
	void OnLcpDown(void);
	void OnLcpFinished(void);
	void OnEchoFailure(void);
	void OnIpcpUp(void);
	void OnIpcpDown(void);
	void OnIpcpFinished(void);
	void OnAuthResult(bool ok);

	void OnSlirpIPv4(const uint8_t* ip, int len);
	void OnFrame(const uint8_t* frame, size_t len);
	void CloseLink(const char* reason);

	PppConfig cfg;

private:
	void LoadSlirpAddresses(void);
	void StartIpcp(void);
	void StartAuth(void);

	PppHdlcReceiver rx;
	std::vector<uint8_t> tx_q;
	size_t tx_pos;

	PppLcp lcp;
	PppIpcp ipcp;
	PppAuth auth;
	PppAuthConfig auth_cfg;
	SlirpBackend slirp;

	State state;
	uint32_t guest_ip;
	uint32_t gateway_ip;
	uint32_t dns_ip;
	int mtu;

	bool started;
	bool closed;
	bool closing;
	bool ipcp_started;
	bool slirp_attached;
	uint32_t closing_deadline_ms;
};

#endif /* PPP_SERVER_H */
