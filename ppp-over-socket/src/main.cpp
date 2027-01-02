/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * pppispd - standalone PPP ISP server over a UNIX (or loopback TCP) socket.
 *
 * Accepts a raw PPP byte stream from an emulator serial port (for example
 * QEMU -serial unix:/path/pppisp.sock or DOSBox-X "serial1=modem" dialing
 * 127.0.0.1:<port>) and terminates PPP (LCP, PAP / CHAP-MD5, IPCP) on the
 * host. IP traffic is routed through a private libslirp instance, giving the
 * guest NAT access to the host network.
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <csignal>
#include <ctime>
#include <string>
#include <vector>

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "ppp_server.h"
#include "terminal_login.h"
#include "ppp_log.h"

extern void PPP_SelfTest(void);

struct RuntimeConfig {
	PppConfig ppp;
	std::string socket_path; /* empty = do not listen on a UNIX socket */
	int socket_mode = 0600;
	std::string tcp_bind = "127.0.0.1";
	int tcp_port = 0; /* 0 = disabled */
	std::string log_file; /* empty = log to stderr */
	bool verbose = false;
	bool quiet = false; /* suppress log messages written to stderr */
	bool terminal_login = false; /* text login before PPP */
	TerminalLoginConfig login;
};

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int)
{
	g_stop = 1;
}

static uint64_t monotonic_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static std::string trim(const std::string& s)
{
	size_t b = 0, e = s.size();
	while (b < e && isspace((unsigned char)s[b])) b++;
	while (e > b && isspace((unsigned char)s[e - 1])) e--;
	return s.substr(b, e - b);
}

static std::string lower(std::string s)
{
	for (size_t i = 0; i < s.size(); i++) s[i] = (char)tolower((unsigned char)s[i]);
	return s;
}

static void add_users(RuntimeConfig& rc, const std::string& list)
{
	size_t i = 0;
	while (i < list.size()) {
		while (i < list.size() && (isspace((unsigned char)list[i]) || list[i] == ',' || list[i] == ';')) i++;
		size_t start = i;
		while (i < list.size() && !isspace((unsigned char)list[i]) && list[i] != ',' && list[i] != ';') i++;
		if (i == start) continue;
		std::string tok = list.substr(start, i - start);
		size_t colon = tok.find(':');
		if (colon == std::string::npos || colon == 0) {
			LOG_MSG("ignoring malformed user entry (expected user:password)");
			continue;
		}
		PppUserEntry e;
		e.name = tok.substr(0, colon);
		e.password = tok.substr(colon + 1);
		rc.ppp.users.push_back(e);
	}
}

/* Parse an auth list such as "chap,pap", "pap,chap", "pap" or "chap".
 * The first entry is the preferred protocol: it is proposed first during
 * LCP, the other one is only used as a fallback. */
static void set_auth_list(RuntimeConfig& rc, const std::string& v)
{
	std::string s = lower(v);
	size_t pp = s.find("pap");
	size_t pc = s.find("chap");
	bool pap = pp != std::string::npos;
	bool chap = pc != std::string::npos;
	if (!pap && !chap) return;
	rc.ppp.allow_pap = pap;
	rc.ppp.allow_chap = chap;
	rc.ppp.prefer_pap = pap && (!chap || pp <= pc);
}

static bool parse_bool(const std::string& v)
{
	std::string s = lower(trim(v));
	return s == "1" || s == "true" || s == "yes" || s == "on";
}

static void load_config_file(RuntimeConfig& rc, const std::string& path)
{
	FILE* f = fopen(path.c_str(), "r");
	if (!f) {
		fprintf(stderr, "pppispd: cannot open config file %s: %s\n", path.c_str(), strerror(errno));
		return;
	}
	char line[1024];
	while (fgets(line, sizeof(line), f)) {
		char* hash = strchr(line, '#');
		if (hash) *hash = 0;
		std::string l = trim(line);
		if (l.empty()) continue;
		size_t eq = l.find('=');
		if (eq == std::string::npos) continue;
		std::string k = lower(trim(l.substr(0, eq)));
		std::string v = trim(l.substr(eq + 1));
		if (k == "socket") rc.socket_path = v;
		else if (k == "socket_mode") {
			char* end = nullptr;
			long m = strtol(v.c_str(), &end, 8);
			if (end != v.c_str() && *end == 0 && m >= 0 && m <= 0777)
				rc.socket_mode = (int)m;
			else
				LOG_MSG("invalid socket_mode '%s' (expected octal mode)", v.c_str());
		}
		else if (k == "tcp_bind") rc.tcp_bind = v;
		else if (k == "tcp_port") rc.tcp_port = atoi(v.c_str());
		else if (k == "users") add_users(rc, v);
		else if (k == "auth") set_auth_list(rc, v);
		else if (k == "require_auth") rc.ppp.require_auth = parse_bool(v);
		else if (k == "name") rc.ppp.server_name = v;
		else if (k == "echo_interval") rc.ppp.echo_interval_sec = (uint32_t)atoi(v.c_str());
		else if (k == "echo_failure") rc.ppp.echo_failure = atoi(v.c_str());
		else if (k == "log") rc.ppp.log = parse_bool(v);
		else if (k == "log_file") rc.log_file = v;
		else if (k == "network") rc.ppp.network = v;
		else if (k == "netmask") rc.ppp.netmask = v;
		else if (k == "host") rc.ppp.host_addr = v;
		else if (k == "dns") rc.ppp.dns_addr = v;
		else if (k == "dhcp_start") rc.ppp.dhcp_start = v;
		else if (k == "mtu") rc.ppp.mtu = atoi(v.c_str());
		else if (k == "tcp_port_remaps") rc.ppp.tcp_port_remaps = v;
		else if (k == "udp_port_remaps") rc.ppp.udp_port_remaps = v;
		else if (k == "terminal_login") rc.terminal_login = parse_bool(v);
		else if (k == "terminal_login_timeout") {
			int t = atoi(v.c_str());
			if (t > 0) rc.login.timeout_ms = (uint32_t)t * 1000u;
			else LOG_MSG("invalid terminal_login_timeout '%s'", v.c_str());
		}
		else if (k == "terminal_login_retries") {
			int n = atoi(v.c_str());
			if (n > 0) rc.login.max_attempts = n;
			else LOG_MSG("invalid terminal_login_retries '%s'", v.c_str());
		}
		else if (k == "terminal_login_banner") rc.login.banner = v;
		else if (k == "terminal_login_ok") rc.login.ok_msg = v;
		else LOG_MSG("unknown config key '%s'", k.c_str());
	}
	fclose(f);
}

static void usage(const char* prog)
{
	printf("Usage: %s [options]\n"
	       "  -c, --config <file>       read configuration file (socket, tcp_bind\n"
	       "                            and tcp_port are set there)\n"
	       "      --user <name:pass>    add a PAP/CHAP user (repeatable)\n"
	       "      --auth <chap,pap>     allowed auth protocols, first is preferred\n"
	       "                            (chap,pap | pap,chap | pap | chap)\n"
	       "      --no-auth             do not require authentication\n"
	       "      --terminal-login      text login (login:/Password:) before PPP\n"
	       "      --no-terminal-login   start PPP immediately (default)\n"
	       "      --name <name>         server name for CHAP/PAP\n"
	       "      --echo-interval <sec> LCP echo interval (0 disables)\n"
	       "      --echo-failure <n>    lost echo limit\n"
	       "      --tcp-port-remaps <rules> remap guest TCP destination ports\n"
	       "      --udp-port-remaps <rules> remap guest UDP destination ports\n"
	       "      --log                 log PPP packets (implies verbose)\n"
	       "      --log-file <path>     append log messages to <path> (default stderr)\n"
	       "      --selftest            run MD5/FCS self test and exit\n"
	       "  -v, --verbose             verbose logging\n"
	       "  -q, --quiet               suppress log messages on stderr\n"
	       "  -h, --help                show this help\n", prog);
}

static int set_nonblock(int fd)
{
	int flags = fcntl(fd, F_GETFL, 0);
	if (flags < 0) return -1;
	return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static int listen_unix(const std::string& path, int mode)
{
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		fprintf(stderr, "pppispd: socket(AF_UNIX): %s\n", strerror(errno));
		return -1;
	}
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (path.size() >= sizeof(addr.sun_path)) {
		fprintf(stderr, "pppispd: UNIX socket path too long: %s\n", path.c_str());
		close(fd);
		return -1;
	}
	strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
	unlink(path.c_str());
	if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
		fprintf(stderr, "pppispd: bind(%s): %s\n", path.c_str(), strerror(errno));
		close(fd);
		return -1;
	}
	chmod(path.c_str(), (mode_t)mode);
	if (listen(fd, 8) < 0) {
		fprintf(stderr, "pppispd: listen(%s): %s\n", path.c_str(), strerror(errno));
		close(fd);
		unlink(path.c_str());
		return -1;
	}
	set_nonblock(fd);
	return fd;
}

static int listen_tcp(int port, const std::string& bind_addr)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) {
		fprintf(stderr, "pppispd: socket(AF_INET): %s\n", strerror(errno));
		return -1;
	}
	int yes = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	if (inet_pton(AF_INET, bind_addr.c_str(), &addr.sin_addr) != 1) {
		fprintf(stderr, "pppispd: invalid tcp_bind address: %s\n", bind_addr.c_str());
		close(fd);
		return -1;
	}
	addr.sin_port = htons((uint16_t)port);
	if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
		fprintf(stderr, "pppispd: bind(%s:%d): %s\n", bind_addr.c_str(), port, strerror(errno));
		close(fd);
		return -1;
	}
	if (listen(fd, 8) < 0) {
		fprintf(stderr, "pppispd: listen(%s:%d): %s\n", bind_addr.c_str(), port, strerror(errno));
		close(fd);
		return -1;
	}
	set_nonblock(fd);
	return fd;
}

struct Session {
	int fd = -1;
	PppServer server;
	TerminalLogin login;
	std::vector<uint8_t> out;
	uint64_t last_tick = 0;
	bool want_close = false;
	bool ppp_started = false;

	/* Move pending login text into the outgoing queue (keeps ordering: login
	 * text is appended before any PPP bytes of the same loop iteration). */
	void DrainLogin(void)
	{
		uint8_t buf[512];
		size_t n;
		while ((n = login.TakeBytes(buf, sizeof(buf))) > 0)
			out.insert(out.end(), buf, buf + n);
	}
};

static void close_session(Session* s)
{
	LOG_MSG("closing client connection");
	if (s->fd >= 0) close(s->fd);
	delete s;
}

int main(int argc, char** argv)
{
	RuntimeConfig rc;
	const char* tmp = getenv("TMPDIR");
	if (!tmp || !*tmp) tmp = "/tmp";
	rc.socket_path = std::string(tmp) + "/pppisp.sock";

	std::string config_file;
	bool selftest = false;

	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		if ((a == "-c" || a == "--config") && i + 1 < argc) config_file = argv[++i];
		else if (a == "--user" && i + 1 < argc) add_users(rc, argv[++i]);
		else if (a == "--auth" && i + 1 < argc) set_auth_list(rc, argv[++i]);
		else if (a == "--no-auth") rc.ppp.require_auth = false;
		else if (a == "--terminal-login") rc.terminal_login = true;
		else if (a == "--no-terminal-login") rc.terminal_login = false;
		else if (a == "--name" && i + 1 < argc) rc.ppp.server_name = argv[++i];
		else if (a == "--echo-interval" && i + 1 < argc) rc.ppp.echo_interval_sec = (uint32_t)atoi(argv[++i]);
		else if (a == "--echo-failure" && i + 1 < argc) rc.ppp.echo_failure = atoi(argv[++i]);
		else if (a == "--tcp-port-remaps" && i + 1 < argc) rc.ppp.tcp_port_remaps = argv[++i];
		else if (a == "--udp-port-remaps" && i + 1 < argc) rc.ppp.udp_port_remaps = argv[++i];
		else if (a == "--log") { rc.ppp.log = true; rc.verbose = true; }
		else if (a == "--log-file" && i + 1 < argc) rc.log_file = argv[++i];
		else if (a == "--selftest") selftest = true;
		else if (a == "-v" || a == "--verbose") { rc.verbose = true; rc.quiet = false; }
		else if (a == "-q" || a == "--quiet") { rc.verbose = false; rc.quiet = true; }
		else if (a == "-h" || a == "--help") { usage(argv[0]); return 0; }
		else {
			fprintf(stderr, "pppispd: unknown option '%s' (try --help)\n", a.c_str());
			return 1;
		}
	}
	ppp_log_quiet_stderr() = rc.quiet ? 1 : 0;
	if (!config_file.empty()) load_config_file(rc, config_file);

	ppp_log_enabled = 1;
	if (selftest) {
		PPP_SelfTest();
		return 0;
	}

	if (!rc.log_file.empty() && !ppp_log_set_file(rc.log_file.c_str())) {
		fprintf(stderr, "pppispd: cannot open log file %s: %s\n", rc.log_file.c_str(), strerror(errno));
		return 1;
	}

	if ((rc.ppp.require_auth || rc.terminal_login) && rc.ppp.users.empty()) {
		fprintf(stderr, "pppispd: authentication required but no users configured (use --user name:pass or 'users =')\n");
		return 1;
	}

	int unix_fd = -1, tcp_fd = -1;
	if (!rc.socket_path.empty()) {
		unix_fd = listen_unix(rc.socket_path, rc.socket_mode);
		if (unix_fd < 0) return 1;
		printf("pppispd: listening on unix:%s\n", rc.socket_path.c_str());
	}
	if (rc.tcp_port > 0) {
		tcp_fd = listen_tcp(rc.tcp_port, rc.tcp_bind);
		if (tcp_fd < 0) return 1;
		printf("pppispd: listening on %s:%d\n", rc.tcp_bind.c_str(), rc.tcp_port);
	}
	if (unix_fd < 0 && tcp_fd < 0) {
		fprintf(stderr, "pppispd: no listener configured\n");
		return 1;
	}
	fflush(stdout);

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	std::vector<Session*> sessions;

	while (!g_stop) {
		std::vector<struct pollfd> pfds;
		std::vector<Session*> pfd_sessions;
		struct pollfd p;
		if (unix_fd >= 0) {
			p.fd = unix_fd; p.events = POLLIN; p.revents = 0;
			pfds.push_back(p);
		}
		if (tcp_fd >= 0) {
			p.fd = tcp_fd; p.events = POLLIN; p.revents = 0;
			pfds.push_back(p);
		}
		size_t first_session = pfds.size();
		for (size_t i = 0; i < sessions.size(); i++) {
			p.fd = sessions[i]->fd;
			p.events = POLLIN | (sessions[i]->out.empty() ? 0 : POLLOUT);
			p.revents = 0;
			pfds.push_back(p);
			pfd_sessions.push_back(sessions[i]);
		}
		int timeout_ms = sessions.empty() ? 200 : 2;
		int ret = poll(pfds.empty() ? NULL : pfds.data(), pfds.size(), timeout_ms);
		if (ret < 0) {
			if (errno == EINTR) continue;
			fprintf(stderr, "pppispd: poll: %s\n", strerror(errno));
			break;
		}
		/* accept new connections */
		for (size_t i = 0; i < first_session && ret > 0; i++) {
			if (!(pfds[i].revents & POLLIN)) continue;
			for (;;) {
				int cfd = accept(pfds[i].fd, NULL, NULL);
				if (cfd < 0) {
					if (errno == EAGAIN || errno == EWOULDBLOCK) break;
					break;
				}
				set_nonblock(cfd);
				Session* s = new Session();
				s->fd = cfd;
				s->last_tick = monotonic_ms();
				if (rc.verbose) LOG_MSG("accepted client connection");
				if (rc.terminal_login) {
					s->login.Start(rc.login, rc.ppp.users);
				} else {
					s->server.Start(rc.ppp);
					s->ppp_started = true;
				}
				sessions.push_back(s);
			}
		}
		/* service sessions */
		uint64_t now = monotonic_ms();
		for (size_t idx = 0; idx < sessions.size(); ) {
			Session* s = sessions[idx];
			/* find revents of this session */
			int revents = 0;
			for (size_t j = 0; j < pfd_sessions.size(); j++) {
				if (pfd_sessions[j] == s) { revents = pfds[first_session + j].revents; break; }
			}
			uint64_t elapsed = now >= s->last_tick ? now - s->last_tick : 0;
			if (elapsed > 1000) elapsed = 1000;
			s->last_tick = now;
			if (s->ppp_started) {
				s->server.Tick((uint32_t)elapsed);
			} else {
				s->login.Tick((uint32_t)elapsed);
				s->DrainLogin();
				if (s->login.GetResult() == TerminalLogin::LOGIN_REJECTED)
					s->want_close = true;
			}

			if (revents & (POLLIN | POLLHUP | POLLERR)) {
				uint8_t buf[4096];
				for (;;) {
					ssize_t n = recv(s->fd, buf, sizeof(buf), 0);
					if (n > 0) {
						if (s->ppp_started) {
							s->server.FeedBytes(buf, (size_t)n);
						} else {
							size_t off = 0;
							TerminalLogin::Result r = s->login.FeedBytes(buf, (size_t)n, &off);
							s->DrainLogin();
							if (r == TerminalLogin::LOGIN_OK) {
								s->server.Start(rc.ppp);
								s->ppp_started = true;
								if (off < (size_t)n)
									s->server.FeedBytes(buf + off, (size_t)n - off);
							} else if (r == TerminalLogin::LOGIN_REJECTED) {
								s->want_close = true;
							}
						}
					} else if (n == 0) {
						s->want_close = true;
						break;
					} else {
						if (errno == EAGAIN || errno == EWOULDBLOCK) break;
						if (errno == EINTR) continue;
						s->want_close = true;
						break;
					}
				}
			}
			/* pull bytes from the PPP server */
			{
				uint8_t buf[4096];
				size_t n = s->server.TakeBytes(buf, sizeof(buf));
				if (n > 0) s->out.insert(s->out.end(), buf, buf + n);
			}
			/* write pending bytes */
			if (!s->out.empty()) {
				for (;;) {
					ssize_t n = send(s->fd, s->out.data(), s->out.size(), MSG_NOSIGNAL);
					if (n > 0) {
						s->out.erase(s->out.begin(), s->out.begin() + n);
						if (s->out.empty()) break;
					} else if (n < 0) {
						if (errno == EAGAIN || errno == EWOULDBLOCK) break;
						if (errno == EINTR) continue;
						s->want_close = true;
						break;
					} else {
						break;
					}
				}
			}
			if (s->server.IsClosed() && s->out.empty()) s->want_close = true;
			if (s->want_close && s->out.empty()) {
				close_session(s);
				sessions.erase(sessions.begin() + idx);
				continue;
			}
			idx++;
		}
	}

	for (size_t i = 0; i < sessions.size(); i++) {
		close(sessions[i]->fd);
		delete sessions[i];
	}
	if (unix_fd >= 0) {
		close(unix_fd);
		unlink(rc.socket_path.c_str());
	}
	if (tcp_fd >= 0) close(tcp_fd);
	return 0;
}
