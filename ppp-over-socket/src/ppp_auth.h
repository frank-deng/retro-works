/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * PPP authentication: PAP (RFC 1334) and CHAP-MD5 (RFC 1994) server side.
 */

#ifndef PPP_AUTH_H
#define PPP_AUTH_H

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

struct PppUserEntry {
	std::string name;
	std::string password;
};

struct PppAuthConfig {
	bool allow_pap;
	bool allow_chap;
	bool require_auth;
	std::vector<PppUserEntry> users;
	std::string server_name;
};

class PppAuth {
public:
	typedef void (*SendFn)(void* ctx, uint16_t protocol, const uint8_t* data, int len);
	typedef void (*ResultFn)(void* ctx, bool ok);

	PppAuth();

	void SetConfig(const PppAuthConfig* cfg) { config = cfg; }
	void SetSender(void* ctx, SendFn fn) { send_ctx = ctx; send = fn; }
	void SetResultCallback(void* ctx, ResultFn fn) { result_ctx = ctx; result_cb = fn; }
	void Reset();

	/* PAP server: wait for an Authenticate-Request */
	void PapStart();
	void PapInput(const uint8_t* data, int len);

	/* CHAP-MD5 server: send a Challenge, wait for Response */
	void ChapStart();
	void ChapInput(const uint8_t* data, int len);
	void Tick(uint32_t ms);

	bool IsChapActive(void) const { return chap_active; }

private:
	void SendCp(uint16_t protocol, uint8_t code, uint8_t id,
	            const uint8_t* payload, size_t payload_len);
	bool CheckUser(const std::string& user, const std::string& password) const;
	const PppUserEntry* FindUser(const std::string& name) const;
	void ReportResult(bool ok);

	const PppAuthConfig* config;
	void* send_ctx;
	SendFn send;
	void* result_ctx;
	ResultFn result_cb;
	bool reported;		/* result_cb already called */
	bool reported_ok;

	/* PAP cached response for retransmitted requests */
	bool pap_has_result;
	uint8_t pap_last_id;
	bool pap_last_ok;
	std::string pap_last_msg;

	/* CHAP state */
	bool chap_active;
	uint8_t chap_id;
	uint8_t chap_challenge[24];
	size_t chap_challenge_len;
	uint32_t chap_timeout_ms;
	int chap_retries;
	bool chap_has_result;
	uint8_t chap_result_id;
	bool chap_result_ok;
};

/* One-shot MD5 helper (RFC 1321), used for CHAP-MD5. */
void ppp_md5_buffer(const uint8_t* data, size_t len, uint8_t out[16]);

/* Credential check shared by PppAuth (PAP/CHAP) and the pre-PPP terminal login. */
bool ppp_check_user(const std::vector<PppUserEntry>& users,
                    const std::string& name, const std::string& password);

#endif /* PPP_AUTH_H */
