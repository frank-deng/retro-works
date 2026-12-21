/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * Minimal libslirp backend for ppp-over-socket.
 *
 * Each PPP session owns one Slirp instance. IP packets from the PPP peer are
 * encapsulated into synthetic Ethernet frames before being passed to
 * slirp_input(); packets coming back from slirp are decapsulated and given to
 * the PPP server. A gratuitous ARP is injected at IPCP-up time so slirp knows
 * how to reach the PPP peer.
 */
#ifndef PPP_SLIRP_BACKEND_H
#define PPP_SLIRP_BACKEND_H

#include <cstdint>
#include <string>
#include <vector>
#include <poll.h>

#include <slirp/libslirp.h>

#include "port_remap.h"

struct PppSlirpSink {
	void (*on_ipv4)(void* ctx, const uint8_t* packet, int len);
	void* ctx;
};

class SlirpBackend {
public:
	SlirpBackend();
	~SlirpBackend();

	bool Init(const std::string& network, const std::string& netmask,
	          const std::string& host, const std::string& dns,
	          const std::string& dhcp_start, int mtu);
	void Shutdown();
	bool Available(void) const { return slirp != nullptr; }

	bool Attach(const PppSlirpSink* sink);
	void Detach(void);
	void Poll(void);
	void SetPortRemaps(const std::string& tcp_rules, const std::string& udp_rules);
	bool SendIPv4(const uint8_t* ip_packet, int len);
	void AnnounceGuest(uint32_t guest_ip);
	void GetConfig(uint32_t* guest_ip, uint32_t* gateway_ip,
	               uint32_t* dns_ip, int* mtu) const;

	/* callbacks invoked by libslirp (via C thunks) */
	void ReceivePacket(const uint8_t* packet, int len);
	int PollAdd(int fd, int slirp_events);
	int PollGetRevents(int idx);
	void PollRegister(int fd);
	void PollUnregister(int fd);
	void* TimerNew(SlirpTimerCb cb, void* timer_opaque);
	void TimerFree(void* timer);
	void TimerMod(void* timer, int64_t expire_time);

private:
	struct Timer {
		SlirpTimerCb cb;
		void* opaque;
		int64_t expires_ns;
	};

	void TimersRun(void);
	void TimersClear(void);

	Slirp* slirp = nullptr;
	SlirpConfig config = {};
	SlirpCb callbacks = {};
	PortRemapper remapper;
	std::vector<Timer*> timers;
	std::vector<int> registered_fds;
	std::vector<struct pollfd> polls;

	bool ppp_active = false;
	PppSlirpSink ppp_sink = { nullptr, nullptr };
	uint8_t guest_mac[6] = { 0x52, 0x55, 0x0a, 0x00, 0x02, 0x0f };
};

#endif /* PPP_SLIRP_BACKEND_H */
