/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * Text (terminal) login performed on the raw byte stream before PPP starts:
 * sends "login:" / "Password:" prompts, checks the credentials against the
 * same user list as PAP/CHAP and only then hands the stream over to PPP.
 */

#ifndef TERMINAL_LOGIN_H
#define TERMINAL_LOGIN_H

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

#include "ppp_auth.h"

struct TerminalLoginConfig {
	std::string banner = "Welcome to ppp-over-socket";
	std::string login_prompt = "login: ";
	std::string password_prompt = "Password: ";
	/* Sent once, right before PPP starts (also a synchronisation marker for
	 * client login scripts). Must not contain '~' (0x7e, HDLC flag). */
	std::string ok_msg = "Succeed";
	uint32_t timeout_ms = 60000;	/* the whole login must finish within this */
	int max_attempts = 3;		/* username/password attempts */
};

class TerminalLogin {
public:
	enum Result {
		LOGIN_BUSY = 0,		/* still prompting */
		LOGIN_OK,		/* authenticated, PPP may start */
		LOGIN_REJECTED		/* gave up (bad credentials, timeout, PPP frame) */
	};

	TerminalLogin();

	void Start(const TerminalLoginConfig& cfg,
	           const std::vector<PppUserEntry>& users);

	/* Consume bytes received from the socket. On return *leftover_off is the
	 * offset of the first byte that is not login input (anything after the
	 * line that completed a successful login); those bytes belong to PPP. */
	Result FeedBytes(const uint8_t* data, size_t len, size_t* leftover_off);
	size_t TakeBytes(uint8_t* out, size_t maxlen);
	void Tick(uint32_t ms);

	Result GetResult(void) const { return result; }
	bool IsFinished(void) const { return result != LOGIN_BUSY; }
	const std::string& User(void) const { return username; }

private:
	enum Phase { PHASE_USERNAME = 0, PHASE_PASSWORD };

	void Put(const std::string& s);
	void LineDone(void);

	TerminalLoginConfig cfg;
	std::vector<PppUserEntry> users;
	Phase phase;
	Result result;
	std::string line;
	std::string username;
	std::vector<uint8_t> out;
	size_t out_pos;
	uint32_t timeout_ms;
	int attempts_left;
	bool pending_lf;	/* last byte was CR: swallow a directly following LF */
	bool pending_7e;	/* saw a lone 0x7e at line start: PPP flag or '~'? */
};

#endif /* TERMINAL_LOGIN_H */
