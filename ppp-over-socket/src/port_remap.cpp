/*
 *  Copyright (C) 2026  frank-deng
 */

#include "port_remap.h"
#include "ppp_log.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <string>
#include <vector>

#include <arpa/inet.h>

namespace {

const uint8_t ProtocolTCP = 6;
const uint8_t ProtocolUDP = 17;

/* Upper bound on tracked connections. Every connection is stored under two
 * keys (original and mapped port), so this is doubled internally. */
const size_t MaxRemapConnections = 512;

const uint64_t TcpRemapTimeout = 7200ULL * 1000 * 1000 * 1000;
const uint64_t UdpRemapTimeout = 60ULL * 1000 * 1000 * 1000;

uint16_t ReadBE16(const uint8_t* p)
{
	return (uint16_t)((p[0] << 8) | p[1]);
}

uint32_t ReadBE32(const uint8_t* p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

void WriteBE16(uint8_t* p, uint16_t value)
{
	p[0] = (uint8_t)(value >> 8);
	p[1] = (uint8_t)value;
}

/* Incremental update of a TCP/UDP checksum after replacing one 16 bit word
 * (RFC 1624, equation 3). Port fields are 16 bit aligned, so the checksum can
 * be patched without recomputing it over the whole payload. */
uint16_t ReplaceChecksumWord(uint16_t checksum, uint16_t old_word, uint16_t new_word)
{
	uint32_t sum = (uint16_t)~checksum;
	sum += (uint16_t)~old_word;
	sum += new_word;
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	return (uint16_t)~sum;
}

size_t ChecksumOffset(uint8_t protocol)
{
	return protocol == ProtocolTCP ? 16u : 6u;
}

std::vector<std::string> SplitSpaces(const std::string& text)
{
	std::vector<std::string> out;
	size_t i = 0;
	while (i < text.size()) {
		while (i < text.size() && isspace((unsigned char)text[i])) i++;
		size_t start = i;
		while (i < text.size() && !isspace((unsigned char)text[i])) i++;
		if (i > start) out.push_back(text.substr(start, i - start));
	}
	return out;
}

std::vector<std::string> Split(const std::string& text, char separator)
{
	std::vector<std::string> out;
	size_t start = 0;
	for (;;) {
		size_t pos = text.find(separator, start);
		if (pos == std::string::npos) {
			out.push_back(text.substr(start));
			break;
		}
		out.push_back(text.substr(start, pos - start));
		start = pos + 1;
	}
	return out;
}

bool ParsePortRange(const std::string& text, uint16_t& start, uint16_t& end)
{
	const std::vector<std::string> parts = Split(text, '-');
	if (parts.size() > 2)
		return false;
	long values[2];
	for (size_t i = 0; i < parts.size(); i++) {
		if (parts[i].empty())
			return false;
		try {
			size_t used = 0;
			values[i] = std::stol(parts[i], &used);
			if (used != parts[i].size())
				return false;
		} catch (...) {
			return false;
		}
		if (values[i] < 1 || values[i] > 65535)
			return false;
	}
	if (parts.size() == 1)
		values[1] = values[0];
	if (values[1] < values[0])
		return false;
	start = (uint16_t)values[0];
	end = (uint16_t)values[1];
	return true;
}

uint64_t MonotonicNs(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

} // namespace

/* Locates the TCP/UDP header of an IPv4 packet. Returns false for anything
 * that cannot be remapped (other protocols, IPv6, non-first fragments, ...).
 * Only the first fragment carries the layer 4 header; libslirp reassembles
 * fragments using the header of the first one, so rewriting that header is
 * enough for the reassembled datagram to use the new port. */
bool PortRemapper::ParsePacket(const uint8_t* ip, size_t len, PacketView& view)
{
	if (len < 20)
		return false;
	if ((ip[0] >> 4) != 4)
		return false;
	const size_t ip_header_length = (size_t)(ip[0] & 0xf) * 4;
	if (ip_header_length < 20 || len < ip_header_length)
		return false;
	if (ReadBE16(ip + 6) & 0x1fff)
		return false;

	const uint8_t protocol = ip[9];
	size_t minimum_l4_length;
	if (protocol == ProtocolTCP)
		minimum_l4_length = 20;
	else if (protocol == ProtocolUDP)
		minimum_l4_length = 8;
	else
		return false;

	const size_t total_length = ReadBE16(ip + 2);
	if (total_length < ip_header_length + minimum_l4_length)
		return false;
	const size_t l4_offset = ip_header_length;
	if (len < l4_offset + minimum_l4_length)
		return false;
	/* Ignore anything past the IP total length (padding) */
	const size_t l4_length = std::min(len - l4_offset, total_length - ip_header_length);
	if (l4_length < minimum_l4_length)
		return false;

	view.l4_offset = l4_offset;
	view.l4_length = l4_length;
	view.protocol = protocol;
	view.src_ip = ReadBE32(ip + 12);
	view.dst_ip = ReadBE32(ip + 16);
	view.sport = ReadBE16(ip + l4_offset);
	view.dport = ReadBE16(ip + l4_offset + 2);
	return true;
}

void PortRemapper::AddRules(uint8_t protocol, const std::string& rule_string, const char* protocol_name)
{
	const std::vector<std::string> tokens = SplitSpaces(rule_string);
	for (size_t t = 0; t < tokens.size(); t++) {
		const std::string& rule = tokens[t];

		std::vector<std::string> parts = Split(rule, ':');
		std::string dst_text;
		if (parts.size() == 3) {
			dst_text = parts[0];
			parts.erase(parts.begin());
		}
		if (parts.size() != 2) {
			LOG_MSG("port remap: invalid %s rule: %s", protocol_name, rule.c_str());
			continue;
		}

		RemapRule parsed = {};
		parsed.protocol = protocol;
		if (!dst_text.empty()) {
			const std::vector<std::string> dst_parts = Split(dst_text, '/');
			in_addr address = {};
			if (dst_parts.empty() || dst_parts.size() > 2 ||
			    inet_pton(AF_INET, dst_parts[0].c_str(), &address) != 1) {
				LOG_MSG("port remap: invalid %s destination: %s", protocol_name, dst_text.c_str());
				continue;
			}
			long prefix = 32;
			if (dst_parts.size() == 2) {
				try {
					size_t used = 0;
					prefix = std::stol(dst_parts[1], &used);
					if (used != dst_parts[1].size()) prefix = -1;
				} catch (...) {
					prefix = -1;
				}
			}
			if (prefix < 0 || prefix > 32) {
				LOG_MSG("port remap: invalid %s prefix: %s", protocol_name, dst_text.c_str());
				continue;
			}
			parsed.dst_prefix = (uint8_t)prefix;
			parsed.dst = ReadBE32((const uint8_t*)&address.s_addr);
			if (parsed.dst_prefix == 0)
				parsed.dst = 0;
			else if (parsed.dst_prefix < 32)
				parsed.dst &= 0xffffffffu << (32 - parsed.dst_prefix);
		}

		uint16_t from_start, from_end, to_start, to_end;
		if (!ParsePortRange(parts[0], from_start, from_end) ||
		    !ParsePortRange(parts[1], to_start, to_end)) {
			LOG_MSG("port remap: invalid %s ports: %s", protocol_name, rule.c_str());
			continue;
		}
		if (from_end - from_start != to_end - to_start) {
			LOG_MSG("port remap: %s ranges differ in length: %s", protocol_name, rule.c_str());
			continue;
		}
		if (from_start == to_start) {
			LOG_MSG("port remap: %s port %d maps to itself, ignored", protocol_name, (int)from_start);
			continue;
		}

		parsed.from_start = from_start;
		parsed.from_end = from_end;
		parsed.to_start = to_start;
		rules.push_back(parsed);
		LOG_MSG("port remap: %s port %d-%d to %d-%d", protocol_name, (int)from_start, (int)from_end,
		        (int)to_start, (int)(to_start + (from_end - from_start)));
	}

	/* Longest prefix first, then in the order the rules were written */
	std::stable_sort(rules.begin(), rules.end(), [](const RemapRule& a, const RemapRule& b) {
		return a.dst_prefix > b.dst_prefix;
	});

	/* A mapped port that is itself remapped makes the origin of a reply
	 * ambiguous, warn once about it. */
	bool warned = false;
	for (size_t i = 0; !warned && i < rules.size(); i++) {
		const uint16_t mapped_end = (uint16_t)(rules[i].to_start + (rules[i].from_end - rules[i].from_start));
		for (size_t j = 0; j < rules.size(); j++) {
			if (i == j || rules[i].protocol != rules[j].protocol)
				continue;
			if (rules[i].to_start <= rules[j].from_end && mapped_end >= rules[j].from_start) {
				LOG_MSG("port remap: warning: rules overlap, replies may be ambiguous");
				warned = true;
				break;
			}
		}
	}
}

void PortRemapper::Clear(void)
{
	rules.clear();
	connections.clear();
	last_expire = 0;
	ambiguity_warnings = 0;
}

const PortRemapper::RemapRule* PortRemapper::FindRule(uint8_t protocol, uint32_t dst_ip, uint16_t dport) const
{
	for (size_t i = 0; i < rules.size(); i++) {
		const RemapRule& rule = rules[i];
		if (rule.protocol != protocol)
			continue;
		if (dport < rule.from_start || dport > rule.from_end)
			continue;
		if (rule.dst_prefix == 0)
			return &rule;
		if (rule.dst_prefix == 32) {
			if (dst_ip == rule.dst)
				return &rule;
			continue;
		}
		const uint32_t mask = 0xffffffffu << (32 - rule.dst_prefix);
		if ((dst_ip & mask) == rule.dst)
			return &rule;
	}
	return nullptr;
}

void PortRemapper::Remember(const PacketView& view, uint16_t mapped_port)
{
	ConnectionEntry entry;
	entry.original_port = view.dport;
	entry.mapped_port = mapped_port;
	entry.last_seen = Now();

	ConnectionKey outgoing;
	outgoing.protocol = view.protocol;
	outgoing.guest_ip = view.src_ip;
	outgoing.guest_port = view.sport;
	outgoing.remote_ip = view.dst_ip;
	outgoing.port = view.dport;
	connections[outgoing] = entry;

	ConnectionKey incoming = outgoing;
	incoming.port = mapped_port;
	/* A guest port that also talks to the mapped port directly makes the origin
	 * of the replies ambiguous, the later mapping wins. */
	const auto existing = connections.find(incoming);
	if (existing != connections.end() && existing->second.original_port != entry.original_port &&
	    ambiguity_warnings < 10) {
		LOG_MSG("port remap: ambiguity: guest port %d is already mapped to port %d",
		        (int)view.sport, (int)existing->second.original_port);
		++ambiguity_warnings;
	}
	connections[incoming] = entry;

	if (connections.size() > MaxRemapConnections * 2)
		EvictOldest();
}

bool PortRemapper::LookupOriginalPort(const PacketView& view, uint16_t& original_port)
{
	ConnectionKey key;
	key.protocol = view.protocol;
	key.guest_ip = view.dst_ip;
	key.guest_port = view.dport;
	key.remote_ip = view.src_ip;
	key.port = view.sport;

	const auto it = connections.find(key);
	if (it == connections.end())
		return false;
	it->second.last_seen = Now();
	original_port = it->second.original_port;
	return true;
}

void PortRemapper::EvictOldest(void)
{
	while (connections.size() > MaxRemapConnections * 2) {
		auto oldest = connections.begin();
		for (auto it = connections.begin(); it != connections.end(); ++it) {
			if (it->second.last_seen < oldest->second.last_seen)
				oldest = it;
		}
		ConnectionKey outgoing = oldest->first;
		outgoing.port = oldest->second.original_port;
		ConnectionKey incoming = oldest->first;
		incoming.port = oldest->second.mapped_port;
		const size_t before = connections.size();
		connections.erase(outgoing);
		connections.erase(incoming);
		if (connections.size() == before)
			break;
	}
}

void PortRemapper::Expire(void)
{
	if (connections.empty())
		return;
	const uint64_t now = Now();
	/* This runs on every poll tick, no need to scan the table more often */
	if (last_expire != 0 && now > last_expire && now - last_expire < 10ULL * 1000 * 1000 * 1000)
		return;
	last_expire = now;
	for (auto it = connections.begin(); it != connections.end();) {
		const uint64_t timeout = it->first.protocol == ProtocolTCP ? TcpRemapTimeout : UdpRemapTimeout;
		if (now > it->second.last_seen && now - it->second.last_seen > timeout)
			it = connections.erase(it);
		else
			++it;
	}
}

bool PortRemapper::RemapOutbound(const uint8_t* ip, size_t len, std::vector<uint8_t>& copy)
{
	PacketView view;
	if (!ParsePacket(ip, len, view))
		return false;
	const RemapRule* rule = FindRule(view.protocol, view.dst_ip, view.dport);
	if (rule == nullptr)
		return false;

	const uint16_t mapped_port = (uint16_t)(rule->to_start + (view.dport - rule->from_start));
	copy.assign(ip, ip + len);
	uint8_t* l4 = copy.data() + view.l4_offset;
	const size_t checksum_offset = ChecksumOffset(view.protocol);
	const uint16_t checksum = ReadBE16(l4 + checksum_offset);
	WriteBE16(l4 + 2, mapped_port);
	if (view.protocol != ProtocolUDP || checksum != 0) {
		uint16_t updated = ReplaceChecksumWord(checksum, view.dport, mapped_port);
		if (view.protocol == ProtocolUDP && updated == 0)
			updated = 0xffff;
		WriteBE16(l4 + checksum_offset, updated);
	}
	Remember(view, mapped_port);
	return true;
}

bool PortRemapper::RemapInbound(const uint8_t* ip, size_t len, std::vector<uint8_t>& copy)
{
	PacketView view;
	if (!ParsePacket(ip, len, view))
		return false;
	uint16_t original_port;
	if (!LookupOriginalPort(view, original_port))
		return false;

	copy.assign(ip, ip + len);
	uint8_t* l4 = copy.data() + view.l4_offset;
	const size_t checksum_offset = ChecksumOffset(view.protocol);
	const uint16_t checksum = ReadBE16(l4 + checksum_offset);
	WriteBE16(l4, original_port);
	if (view.protocol != ProtocolUDP || checksum != 0) {
		uint16_t updated = ReplaceChecksumWord(checksum, view.sport, original_port);
		if (view.protocol == ProtocolUDP && updated == 0)
			updated = 0xffff;
		WriteBE16(l4 + checksum_offset, updated);
	}
	return true;
}

uint64_t PortRemapper::Now(void) const
{
	return clock_fn ? clock_fn() : MonotonicNs();
}
