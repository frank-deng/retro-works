/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * Outbound destination port remapping for the slirp backend.
 *
 * libslirp offers no way to rewrite the destination port of a connection that
 * the guest opens, so the remapping is done on the IPv4 packets themselves:
 * when the guest sends a TCP/UDP packet to a port covered by a rule, the
 * destination port is rewritten before slirp sees it, and the source port of
 * the replies is rewritten back before they reach the guest. This is a pure
 * IPv4 packet implementation (no Ethernet header).
 */

#ifndef PPP_PORT_REMAP_H
#define PPP_PORT_REMAP_H

#include <cstdint>
#include <map>
#include <string>
#include <vector>

class PortRemapper {
public:
	/* Rules are space separated, format:
	 *   [destination[/prefix]:]guest_port:mapped_port
	 * e.g. "80:8080", "8000-8010:9000-9010", "10.0.2.2:80:8080",
	 *      "192.168.0.0/16:80:8080". Both ranges must have the same length. */
	void AddRules(uint8_t protocol, const std::string& rule_string,
	              const char* protocol_name);
	void Clear(void);
	bool Empty(void) const { return rules.empty(); }

	/* ip points to the IPv4 header (no Ethernet header). On a match the
	 * rewritten packet is stored in copy and true is returned. */
	bool RemapOutbound(const uint8_t* ip, size_t len, std::vector<uint8_t>& copy);
	bool RemapInbound(const uint8_t* ip, size_t len, std::vector<uint8_t>& copy);
	void Expire(void);

	/* Override the monotonic clock (nanoseconds) used for expiry, for tests */
	void SetClockForTest(uint64_t (*fn)(void)) { clock_fn = fn; }

private:
	struct RemapRule {
		uint8_t protocol;
		uint8_t dst_prefix; /* 0 = any destination address */
		uint32_t dst;       /* host byte order, masked to dst_prefix */
		uint16_t from_start;
		uint16_t from_end;
		uint16_t to_start;
	};

	struct PacketView {
		size_t l4_offset;
		size_t l4_length;
		uint8_t protocol;
		uint32_t src_ip;
		uint32_t dst_ip;
		uint16_t sport;
		uint16_t dport;
	};

	static bool ParsePacket(const uint8_t* ip, size_t len, PacketView& view);

	struct ConnectionKey {
		uint8_t protocol;
		uint32_t guest_ip;
		uint32_t remote_ip;
		uint16_t guest_port;
		/* Original destination port for the outbound direction, mapped port
		 * for the reply direction. */
		uint16_t port;

		bool operator<(const ConnectionKey& other) const
		{
			if (protocol != other.protocol) return protocol < other.protocol;
			if (guest_ip != other.guest_ip) return guest_ip < other.guest_ip;
			if (guest_port != other.guest_port) return guest_port < other.guest_port;
			if (remote_ip != other.remote_ip) return remote_ip < other.remote_ip;
			return port < other.port;
		}
	};

	struct ConnectionEntry {
		uint16_t original_port;
		uint16_t mapped_port;
		uint64_t last_seen;
	};

	const RemapRule* FindRule(uint8_t protocol, uint32_t dst_ip, uint16_t dport) const;
	void Remember(const PacketView& view, uint16_t mapped_port);
	bool LookupOriginalPort(const PacketView& view, uint16_t& original_port);
	void EvictOldest(void);
	uint64_t Now(void) const;

	std::vector<RemapRule> rules;
	std::map<ConnectionKey, ConnectionEntry> connections;
	uint64_t last_expire = 0;
	unsigned int ambiguity_warnings = 0;
	uint64_t (*clock_fn)(void) = nullptr;
};

#endif /* PPP_PORT_REMAP_H */
