/*
 *  Copyright (C) 2026  frank-deng
 */



#include <cstring>
#include <ctime>
#include "ppp_auth.h"
#include "ppp_defs.h"
#include "ppp_log.h"

/* ------------------------------------------------------------------ */
/* Self-contained MD5 (RFC 1321)                                      */
/* ------------------------------------------------------------------ */

namespace {

struct Md5Ctx {
	uint32_t state[4];
	uint32_t count[2];
	uint8_t buffer[64];
};

inline uint32_t md5_rol(uint32_t x, int n) {
	return (x << n) | (x >> (32 - n));
}

void md5_transform(uint32_t state[4], const uint8_t block[64]) {
	static const uint32_t K[64] = {
		0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
		0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
		0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
		0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
		0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
		0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
		0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
		0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
		0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
		0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
		0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
		0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
		0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
		0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
		0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
		0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
	};
	static const int S[64] = {
		7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
		5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
		4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
		6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
	};
	uint32_t M[16];
	for (int i = 0; i < 16; i++) {
		M[i] = (uint32_t)block[i*4] |
		       ((uint32_t)block[i*4+1] << 8) |
		       ((uint32_t)block[i*4+2] << 16) |
		       ((uint32_t)block[i*4+3] << 24);
	}
	uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
	for (int i = 0; i < 64; i++) {
		uint32_t f, g;
		if (i < 16) { f = (b & c) | (~b & d); g = (uint32_t)i; }
		else if (i < 32) { f = (d & b) | (~d & c); g = (uint32_t)((5*i + 1) % 16); }
		else if (i < 48) { f = b ^ c ^ d; g = (uint32_t)((3*i + 5) % 16); }
		else { f = c ^ (b | ~d); g = (uint32_t)((7*i) % 16); }
		uint32_t tmp = d;
		d = c;
		c = b;
		b = b + md5_rol(a + f + K[i] + M[g], S[i]);
		a = tmp;
	}
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
}

void md5_init(Md5Ctx* ctx) {
	ctx->state[0] = 0x67452301u;
	ctx->state[1] = 0xefcdab89u;
	ctx->state[2] = 0x98badcfeu;
	ctx->state[3] = 0x10325476u;
	ctx->count[0] = 0;
	ctx->count[1] = 0;
}

void md5_update(Md5Ctx* ctx, const uint8_t* data, size_t len) {
	size_t index = (ctx->count[0] >> 3) & 63;
	uint32_t bits = (uint32_t)(len << 3);
	ctx->count[0] += bits;
	if (ctx->count[0] < bits) ctx->count[1]++;
	ctx->count[1] += (uint32_t)(len >> 29);
	size_t partlen = 64 - index;
	size_t i = 0;
	if (len >= partlen) {
		memcpy(&ctx->buffer[index], data, partlen);
		md5_transform(ctx->state, ctx->buffer);
		for (i = partlen; i + 63 < len; i += 64)
			md5_transform(ctx->state, &data[i]);
		index = 0;
	}
	if (len > i) memcpy(&ctx->buffer[index], &data[i], len - i);
}

void md5_final(Md5Ctx* ctx, uint8_t out[16]) {
	static const uint8_t PADDING[64] = { 0x80 };
	uint8_t bits[8];
	for (int i = 0; i < 4; i++) {
		bits[i] = (uint8_t)((ctx->count[0] >> (i * 8)) & 0xff);
		bits[i+4] = (uint8_t)((ctx->count[1] >> (i * 8)) & 0xff);
	}
	size_t index = (ctx->count[0] >> 3) & 63;
	size_t padlen = (index < 56) ? (56 - index) : (120 - index);
	md5_update(ctx, PADDING, padlen);
	md5_update(ctx, bits, 8);
	for (int i = 0; i < 4; i++) {
		out[i*4] = (uint8_t)(ctx->state[i] & 0xff);
		out[i*4+1] = (uint8_t)((ctx->state[i] >> 8) & 0xff);
		out[i*4+2] = (uint8_t)((ctx->state[i] >> 16) & 0xff);
		out[i*4+3] = (uint8_t)((ctx->state[i] >> 24) & 0xff);
	}
}

uint32_t rng_state = 0;

uint32_t NextRandom(void) {
	if (rng_state == 0) {
		rng_state = (uint32_t)time(NULL) ^ (uint32_t)(uintptr_t)&rng_state;
		if (rng_state == 0) rng_state = 0x12345678u;
	}
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

void FillRandom(uint8_t* buf, size_t len) {
	for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)(NextRandom() & 0xff);
}

bool ConstantTimeEqual(const uint8_t* a, const uint8_t* b, size_t len) {
	uint8_t diff = 0;
	for (size_t i = 0; i < len; i++) diff |= (uint8_t)(a[i] ^ b[i]);
	return diff == 0;
}

bool ConstantTimeEqualStr(const std::string& a, const std::string& b) {
	if (a.size() != b.size()) return false;
	uint8_t diff = 0;
	for (size_t i = 0; i < a.size(); i++) diff |= (uint8_t)(a[i] ^ b[i]);
	return diff == 0;
}

} // namespace

void ppp_md5_buffer(const uint8_t* data, size_t len, uint8_t out[16])
{
	Md5Ctx ctx;
	md5_init(&ctx);
	md5_update(&ctx, data, len);
	md5_final(&ctx, out);
}

bool ppp_check_user(const std::vector<PppUserEntry>& users,
                    const std::string& name, const std::string& password)
{
	for (size_t i = 0; i < users.size(); i++) {
		if (users[i].name == name)
			return ConstantTimeEqualStr(users[i].password, password);
	}
	return false;
}

/* ------------------------------------------------------------------ */
/* PppAuth                                                            */
/* ------------------------------------------------------------------ */

PppAuth::PppAuth()
	: config(NULL), send_ctx(NULL), send(NULL), result_ctx(NULL), result_cb(NULL),
	  reported(false), reported_ok(false),
	  pap_has_result(false), pap_last_id(0), pap_last_ok(false),
	  chap_active(false), chap_id(0), chap_challenge_len(0),
	  chap_timeout_ms(0), chap_retries(0),
	  chap_has_result(false), chap_result_id(0), chap_result_ok(false)
{
	memset(chap_challenge, 0, sizeof(chap_challenge));
}

void PppAuth::Reset()
{
	reported = false;
	reported_ok = false;
	pap_has_result = false;
	pap_last_id = 0;
	pap_last_ok = false;
	pap_last_msg.clear();
	chap_active = false;
	chap_retries = 0;
	chap_timeout_ms = 0;
	chap_has_result = false;
	memset(chap_challenge, 0, sizeof(chap_challenge));
	chap_challenge_len = 0;
}

void PppAuth::SendCp(uint16_t protocol, uint8_t code, uint8_t id,
                     const uint8_t* payload, size_t payload_len)
{
	uint8_t pkt[600];
	if (payload_len + 4 > sizeof(pkt)) return;
	pkt[0] = code;
	pkt[1] = id;
	ppp_put16(pkt + 2, (uint16_t)(payload_len + 4));
	if (payload_len) memcpy(pkt + 4, payload, payload_len);
	if (send) send(send_ctx, protocol, pkt, (int)(payload_len + 4));
}

const PppUserEntry* PppAuth::FindUser(const std::string& name) const
{
	if (!config) return NULL;
	for (size_t i = 0; i < config->users.size(); i++) {
		if (config->users[i].name == name) return &config->users[i];
	}
	return NULL;
}

bool PppAuth::CheckUser(const std::string& user, const std::string& password) const
{
	if (!config) return false;
	return ppp_check_user(config->users, user, password);
}

void PppAuth::ReportResult(bool ok)
{
	if (reported) return;
	reported = true;
	reported_ok = ok;
	if (result_cb) result_cb(result_ctx, ok);
}

/* ------------------------------------------------------------------ */
/* PAP                                                                */
/* ------------------------------------------------------------------ */

void PppAuth::PapStart()
{
	/* Nothing to send; wait for Authenticate-Request */
	pap_has_result = false;
}

void PppAuth::PapInput(const uint8_t* data, int len)
{
	if (len < 4) return;
	uint8_t code = data[0];
	uint8_t id = data[1];
	int plen = ppp_get16(data + 2);
	if (plen < 4 || plen > len) return;
	const uint8_t* p = data + 4;
	int rem = plen - 4;

	if (code == PAP_AUTHACK || code == PAP_AUTHNAK) {
		/* Client-side responses; as a server we ignore these. */
		return;
	}
	if (code != PAP_AUTHREQ) return;

	/* Duplicate request: return the same answer as before */
	if (pap_has_result && id == pap_last_id) {
		uint8_t msg[256];
		size_t mlen = pap_last_msg.size();
		if (mlen > 255) mlen = 255;
		msg[0] = (uint8_t)mlen;
		if (mlen) memcpy(msg + 1, pap_last_msg.data(), mlen);
		SendCp(PPP_PROTO_PAP, pap_last_ok ? PAP_AUTHACK : PAP_AUTHNAK, id, msg, 1 + mlen);
		return;
	}
	if (reported && !reported_ok) {
		uint8_t msg[1] = { 0 };
		SendCp(PPP_PROTO_PAP, PAP_AUTHNAK, id, msg, 1);
		return;
	}

	if (rem < 1) return;
	uint8_t ulen = p[0];
	p++; rem--;
	if (rem < (int)ulen + 1) return;
	const char* user = (const char*)p;
	p += ulen; rem -= ulen;
	uint8_t pwlen = p[0];
	p++; rem--;
	if (rem < (int)pwlen) return;
	const char* pass = (const char*)p;

	std::string suser(user, ulen);
	std::string spass(pass, pwlen);
	bool ok = CheckUser(suser, spass);
	/* Scrub the password copy */
	if (pwlen) memset((void*)pass, 0, pwlen);

	std::string msg = ok ? "" : "Authentication failed";
	pap_has_result = true;
	pap_last_id = id;
	pap_last_ok = ok;
	pap_last_msg = msg;

	uint8_t msgpkt[256];
	size_t mlen = msg.size();
	if (mlen > 255) mlen = 255;
	msgpkt[0] = (uint8_t)mlen;
	if (mlen) memcpy(msgpkt + 1, msg.data(), mlen);
	SendCp(PPP_PROTO_PAP, ok ? PAP_AUTHACK : PAP_AUTHNAK, id, msgpkt, 1 + mlen);

	if (ok) LOG_MSG("PAP authentication succeeded for user '%s'", suser.c_str());
	else LOG_MSG("PAP authentication failed for user '%s'", suser.c_str());
	ReportResult(ok);
}

/* ------------------------------------------------------------------ */
/* CHAP-MD5                                                           */
/* ------------------------------------------------------------------ */

void PppAuth::ChapStart()
{
	chap_active = true;
	chap_retries = 10;
	chap_has_result = false;
	reported = false;
	chap_id = (uint8_t)(NextRandom() & 0xff);
	chap_challenge_len = 16 + (NextRandom() % 9); /* 16..24 bytes */
	FillRandom(chap_challenge, chap_challenge_len);

	uint8_t payload[24 + 1 + 256];
	size_t pos = 0;
	payload[pos++] = (uint8_t)chap_challenge_len;
	memcpy(payload + pos, chap_challenge, chap_challenge_len);
	pos += chap_challenge_len;
	const std::string& name = config ? config->server_name : std::string();
	size_t nlen = name.size();
	if (nlen > 255) nlen = 255;
	if (nlen) memcpy(payload + pos, name.data(), nlen);
	pos += nlen;
	SendCp(PPP_PROTO_CHAP, CHAP_CHALLENGE, chap_id, payload, pos);
	chap_timeout_ms = 3000;
}

void PppAuth::ChapInput(const uint8_t* data, int len)
{
	if (len < 4) return;
	uint8_t code = data[0];
	uint8_t id = data[1];
	int plen = ppp_get16(data + 2);
	if (plen < 4 || plen > len) return;
	const uint8_t* p = data + 4;
	int rem = plen - 4;

	if (code == CHAP_SUCCESS || code == CHAP_FAILURE) {
		/* Client side responses are not expected on a server */
		return;
	}
	if (code != CHAP_RESPONSE) return;
	if (rem < 2) return;

	/* Already answered for this id: resend the decision */
	if (chap_has_result && id == chap_result_id) {
		uint8_t msg[1] = { 0 };
		SendCp(PPP_PROTO_CHAP, chap_result_ok ? CHAP_SUCCESS : CHAP_FAILURE, id, msg, 0);
		return;
	}
	if (!chap_active) return;
	if (id != chap_id) return;
	if (reported && !reported_ok) {
		SendCp(PPP_PROTO_CHAP, CHAP_FAILURE, id, NULL, 0);
		return;
	}

	uint8_t rlen = p[0];
	p++; rem--;
	if (rlen != 16 || rem < (int)rlen) {
		/* Unsupported digest length (e.g. MS-CHAP) */
		chap_has_result = true;
		chap_result_id = id;
		chap_result_ok = false;
		const char msg[] = "Unsupported CHAP digest";
		SendCp(PPP_PROTO_CHAP, CHAP_FAILURE, id, (const uint8_t*)msg, sizeof(msg) - 1);
		ReportResult(false);
		return;
	}
	uint8_t response[16];
	memcpy(response, p, 16);
	const char* namep = (const char*)(p + 16);
	int namelen = rem - 16;
	if (namelen < 0) namelen = 0;
	if (namelen > 255) namelen = 255;
	std::string peer_name(namep, namelen);

	const PppUserEntry* user = FindUser(peer_name);
	bool ok = false;
	if (user) {
		/* MD5(id || secret || challenge) */
		Md5Ctx ctx;
		md5_init(&ctx);
		md5_update(&ctx, &id, 1);
		md5_update(&ctx, (const uint8_t*)user->password.data(), user->password.size());
		md5_update(&ctx, chap_challenge, chap_challenge_len);
		uint8_t digest[16];
		md5_final(&ctx, digest);
		ok = ConstantTimeEqual(digest, response, 16);
	}

	chap_has_result = true;
	chap_result_id = id;
	chap_result_ok = ok;
	chap_active = false;
	chap_timeout_ms = 0;

	if (ok) {
		LOG_MSG("CHAP authentication succeeded for user '%s'", peer_name.c_str());
		SendCp(PPP_PROTO_CHAP, CHAP_SUCCESS, id, NULL, 0);
	} else {
		LOG_MSG("CHAP authentication failed for user '%s'", peer_name.c_str());
		const char msg[] = "Authentication failed";
		SendCp(PPP_PROTO_CHAP, CHAP_FAILURE, id, (const uint8_t*)msg, sizeof(msg) - 1);
	}
	ReportResult(ok);
}

void PppAuth::Tick(uint32_t ms)
{
	if (!chap_active || !config) return;
	if (chap_timeout_ms == 0) return;
	if (ms >= chap_timeout_ms) {
		chap_timeout_ms = 0;
		if (chap_retries <= 0) {
			LOG_MSG("CHAP peer did not respond, failing authentication");
			chap_active = false;
			chap_has_result = true;
			chap_result_id = chap_id;
			chap_result_ok = false;
			ReportResult(false);
		} else {
			chap_retries--;
			/* Re-send the same challenge with the same id */
			uint8_t payload[24 + 1 + 256];
			size_t pos = 0;
			payload[pos++] = (uint8_t)chap_challenge_len;
			memcpy(payload + pos, chap_challenge, chap_challenge_len);
			pos += chap_challenge_len;
			const std::string& name = config->server_name;
			size_t nlen = name.size();
			if (nlen > 255) nlen = 255;
			if (nlen) memcpy(payload + pos, name.data(), nlen);
			pos += nlen;
			SendCp(PPP_PROTO_CHAP, CHAP_CHALLENGE, chap_id, payload, pos);
			chap_timeout_ms = 3000;
		}
	} else {
		chap_timeout_ms -= ms;
	}
}

