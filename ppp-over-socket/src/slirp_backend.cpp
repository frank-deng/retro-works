/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * Minimal libslirp backend for ppp-over-socket.
 */
#include "slirp_backend.h"
#include "ppp_log.h"

#include <cstring>
#include <ctime>
#include <algorithm>
#include <arpa/inet.h>

static int64_t slirp_clock_ns(void* opaque)
{
	(void)opaque;
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (int64_t)ts.tv_nsec + ((int64_t)ts.tv_sec * 1000000000LL);
}

static slirp_ssize_t cb_send_packet(const void* buf, size_t len, void* opaque)
{
	((SlirpBackend*)opaque)->ReceivePacket((const uint8_t*)buf, (int)len);
	return (slirp_ssize_t)len;
}

static void cb_guest_error(const char* msg, void* opaque)
{
	(void)opaque;
	LOG_MSG("slirp: %s", msg);
}

static int64_t cb_clock_get_ns(void* opaque) { return slirp_clock_ns(opaque); }

static void* cb_timer_new(SlirpTimerCb cb, void* timer_opaque, void* opaque)
{
	return ((SlirpBackend*)opaque)->TimerNew(cb, timer_opaque);
}

static void cb_timer_free(void* timer, void* opaque)
{
	((SlirpBackend*)opaque)->TimerFree(timer);
}

static void cb_timer_mod(void* timer, int64_t expire_time, void* opaque)
{
	((SlirpBackend*)opaque)->TimerMod(timer, expire_time);
}

static int cb_add_poll(int fd, int events, void* opaque)
{
	return ((SlirpBackend*)opaque)->PollAdd(fd, events);
}

static int cb_get_revents(int idx, void* opaque)
{
	return ((SlirpBackend*)opaque)->PollGetRevents(idx);
}

static void cb_register_poll_fd(int fd, void* opaque)
{
	((SlirpBackend*)opaque)->PollRegister(fd);
}

static void cb_unregister_poll_fd(int fd, void* opaque)
{
	((SlirpBackend*)opaque)->PollUnregister(fd);
}

static void cb_notify(void* opaque)
{
	(void)opaque;
}

SlirpBackend::SlirpBackend()
{
}

SlirpBackend::~SlirpBackend()
{
	Shutdown();
}

bool SlirpBackend::Init(const std::string& network, const std::string& netmask,
                        const std::string& host, const std::string& dns,
                        const std::string& dhcp_start, int mtu)
{
	if (slirp) return true;
	bool ok = true;
#if defined(SLIRP_CONFIG_VERSION_MAX) && SLIRP_CONFIG_VERSION_MAX >= 3
	config.version = 3;
#else
	config.version = 1;
#endif
	config.restricted = false;
	config.disable_host_loopback = false;
	config.enable_emu = false;
	config.in_enabled = true;
	config.in6_enabled = false;
	ok &= inet_pton(AF_INET, network.c_str(), &config.vnetwork) == 1;
	ok &= inet_pton(AF_INET, netmask.c_str(), &config.vnetmask) == 1;
	ok &= inet_pton(AF_INET, host.c_str(), &config.vhost) == 1;
	ok &= inet_pton(AF_INET, dns.c_str(), &config.vnameserver) == 1;
	ok &= inet_pton(AF_INET, dhcp_start.c_str(), &config.vdhcp_start) == 1;
	if (!ok) {
		LOG_MSG("invalid slirp IPv4 configuration");
		return false;
	}
	/* When the DNS address is the virtual host address, the guest reaches
	 * the host resolver through a port remap (e.g. 10.0.2.2:53 -> 8053).
	 * libslirp treats vnameserver specially and rejects any port other than
	 * 53 with EPERM, so turn its built-in DNS handling off in that case. */
	if (config.vnameserver.s_addr == config.vhost.s_addr) {
#if defined(SLIRP_CONFIG_VERSION_MAX) && SLIRP_CONFIG_VERSION_MAX >= 3
		config.disable_dns = true;
		LOG_MSG("dns equals host address; disabling libslirp built-in DNS");
#else
		LOG_MSG("warning: dns equals host address requires libslirp SlirpConfig v3 (disable_dns)");
#endif
	}
	config.if_mtu = (mtu > 0 && mtu <= 1600) ? (size_t)mtu : 1500;
	config.if_mru = config.if_mtu;
	config.vhostname = "ppp-over-socket";
	config.vdnssearch = nullptr;
	config.vdomainname = nullptr;
	config.tftp_server_name = nullptr;
	config.tftp_path = nullptr;
	config.bootfile = nullptr;

	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.send_packet = cb_send_packet;
	callbacks.guest_error = cb_guest_error;
	callbacks.clock_get_ns = cb_clock_get_ns;
	callbacks.timer_new = cb_timer_new;
	callbacks.timer_free = cb_timer_free;
	callbacks.timer_mod = cb_timer_mod;
	callbacks.register_poll_fd = cb_register_poll_fd;
	callbacks.unregister_poll_fd = cb_unregister_poll_fd;
	callbacks.notify = cb_notify;

	slirp = slirp_new(&config, &callbacks, this);
	if (!slirp) {
		LOG_MSG("slirp_new failed");
		return false;
	}
	/* Guest MAC: 52:55 followed by the 4 bytes of the guest address */
	memcpy(guest_mac, "\x52\x55", 2);
	memcpy(guest_mac + 2, &config.vdhcp_start.s_addr, 4);
	return true;
}

void SlirpBackend::Shutdown()
{
	ppp_active = false;
	ppp_sink.on_ipv4 = nullptr;
	ppp_sink.ctx = nullptr;
	remapper.Clear();
	TimersClear();
	registered_fds.clear();
	if (slirp) {
		slirp_cleanup(slirp);
		slirp = nullptr;
	}
}

void SlirpBackend::SetPortRemaps(const std::string& tcp_rules, const std::string& udp_rules)
{
	remapper.Clear();
	remapper.AddRules(6 /* TCP */, tcp_rules, "TCP");
	remapper.AddRules(17 /* UDP */, udp_rules, "UDP");
}

bool SlirpBackend::Attach(const PppSlirpSink* sink)
{
	if (!slirp || !sink) return false;
	ppp_sink = *sink;
	ppp_active = true;
	return true;
}

void SlirpBackend::Detach(void)
{
	ppp_active = false;
	ppp_sink.on_ipv4 = nullptr;
	ppp_sink.ctx = nullptr;
}

void SlirpBackend::Poll(void)
{
	if (!slirp) return;
	polls.clear();
	for (size_t i = 0; i < registered_fds.size(); i++)
		PollAdd(registered_fds[i], SLIRP_POLL_IN | SLIRP_POLL_OUT);
	uint32_t timeout_ms = 0;
	slirp_pollfds_fill(slirp, &timeout_ms, cb_add_poll, this);
	int ret = 0;
	if (!polls.empty()) {
		ret = poll(polls.data(), polls.size(), 0);
	}
	slirp_pollfds_poll(slirp, ret < 0 ? 1 : 0, cb_get_revents, this);
	TimersRun();
	if (!remapper.Empty()) remapper.Expire();
}

void SlirpBackend::ReceivePacket(const uint8_t* packet, int len)
{
	if (!ppp_active || !ppp_sink.on_ipv4) return;
	if (len < 14 + 20) return;
	if (packet[12] != 0x08 || packet[13] != 0x00) return; /* only IPv4 */
	int total_len = ((int)packet[16] << 8) | packet[17];
	if (total_len < 20 || 14 + total_len > len) return;
	const uint8_t* ip = packet + 14;
	std::vector<uint8_t> remapped;
	if (!remapper.Empty() && remapper.RemapInbound(ip, (size_t)total_len, remapped)) {
		ppp_sink.on_ipv4(ppp_sink.ctx, remapped.data(), (int)remapped.size());
		return;
	}
	ppp_sink.on_ipv4(ppp_sink.ctx, ip, total_len);
}

bool SlirpBackend::SendIPv4(const uint8_t* ip_packet, int len)
{
	if (!slirp || len < 20 || (size_t)len > config.if_mru) return false;
	const uint8_t* ip = ip_packet;
	std::vector<uint8_t> remapped;
	if (!remapper.Empty() && remapper.RemapOutbound(ip_packet, (size_t)len, remapped)) {
		ip = remapped.data();
		len = (int)remapped.size();
	}
	uint8_t frame[14 + 1600];
	/* Destination: slirp's virtual gateway MAC (52:55:<vhost bytes>) */
	frame[0] = 0x52; frame[1] = 0x55;
	memcpy(frame + 2, &config.vhost.s_addr, 4);
	memcpy(frame + 6, guest_mac, 6);
	frame[12] = 0x08; frame[13] = 0x00;
	memcpy(frame + 14, ip, (size_t)len);
	slirp_input(slirp, frame, len + 14);
	return true;
}

void SlirpBackend::AnnounceGuest(uint32_t guest_ip)
{
	if (!slirp) return;
	uint8_t frame[42];
	memset(frame, 0, sizeof(frame));
	memset(frame, 0xff, 6);                  /* destination: broadcast */
	memcpy(frame + 6, guest_mac, 6);
	frame[12] = 0x08; frame[13] = 0x06;      /* ARP */
	frame[14] = 0x00; frame[15] = 0x01;      /* htype Ethernet */
	frame[16] = 0x08; frame[17] = 0x00;      /* ptype IPv4 */
	frame[18] = 6; frame[19] = 4;
	frame[20] = 0x00; frame[21] = 0x01;      /* request */
	memcpy(frame + 22, guest_mac, 6);        /* sender MAC */
	memcpy(frame + 28, &guest_ip, 4);        /* sender IP */
	memcpy(frame + 32, guest_mac, 6);        /* target MAC */
	memcpy(frame + 38, &guest_ip, 4);        /* target IP */
	slirp_input(slirp, frame, (int)sizeof(frame));
}

void SlirpBackend::GetConfig(uint32_t* guest_ip, uint32_t* gateway_ip,
                             uint32_t* dns_ip, int* mtu) const
{
	if (guest_ip) *guest_ip = config.vdhcp_start.s_addr;
	if (gateway_ip) *gateway_ip = config.vhost.s_addr;
	if (dns_ip) *dns_ip = config.vnameserver.s_addr;
	if (mtu) {
		int m = (int)config.if_mtu;
		if (m <= 0) m = 1500;
		*mtu = m;
	}
}

int SlirpBackend::PollAdd(int fd, int slirp_events)
{
	struct pollfd pfd;
	pfd.fd = fd;
	pfd.events = 0;
	pfd.revents = 0;
	if (slirp_events & SLIRP_POLL_IN) pfd.events |= POLLIN;
	if (slirp_events & SLIRP_POLL_OUT) pfd.events |= POLLOUT;
	if (slirp_events & SLIRP_POLL_PRI) pfd.events |= POLLPRI;
	polls.push_back(pfd);
	return (int)polls.size() - 1;
}

int SlirpBackend::PollGetRevents(int idx)
{
	if (idx < 0 || idx >= (int)polls.size()) return 0;
	int rev = polls[(size_t)idx].revents;
	int out = 0;
	if (rev & POLLIN) out |= SLIRP_POLL_IN;
	if (rev & POLLOUT) out |= SLIRP_POLL_OUT;
	if (rev & POLLPRI) out |= SLIRP_POLL_PRI;
	if (rev & POLLERR) out |= SLIRP_POLL_ERR;
	if (rev & POLLHUP) out |= SLIRP_POLL_HUP;
	return out;
}

void SlirpBackend::PollRegister(int fd)
{
	PollUnregister(fd);
	registered_fds.push_back(fd);
}

void SlirpBackend::PollUnregister(int fd)
{
	for (std::vector<int>::iterator it = registered_fds.begin(); it != registered_fds.end(); ) {
		if (*it == fd) it = registered_fds.erase(it);
		else ++it;
	}
}

void* SlirpBackend::TimerNew(SlirpTimerCb cb, void* timer_opaque)
{
	Timer* t = new Timer;
	t->cb = cb;
	t->opaque = timer_opaque;
	t->expires_ns = 0;
	timers.push_back(t);
	return t;
}

void SlirpBackend::TimerFree(void* timer)
{
	Timer* t = (Timer*)timer;
	for (std::vector<Timer*>::iterator it = timers.begin(); it != timers.end(); ++it) {
		if (*it == t) {
			timers.erase(it);
			break;
		}
	}
	delete t;
}

void SlirpBackend::TimerMod(void* timer, int64_t expire_time)
{
	Timer* t = (Timer*)timer;
	if (!t) return;
	/* expire_time is in milliseconds */
	t->expires_ns = expire_time * 1000000LL;
}

void SlirpBackend::TimersRun(void)
{
	int64_t now = slirp_clock_ns(nullptr);
	for (size_t i = 0; i < timers.size(); i++) {
		Timer* t = timers[i];
		if (t->expires_ns && t->expires_ns < now) {
			t->expires_ns = 0;
			if (t->cb) t->cb(t->opaque);
		}
	}
}

void SlirpBackend::TimersClear(void)
{
	for (size_t i = 0; i < timers.size(); i++) delete timers[i];
	timers.clear();
}
