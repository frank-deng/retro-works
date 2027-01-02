# ppp-over-socket

Standalone PPP ISP server that talks PPP over a UNIX socket (or TCP)
and routes IPv4 through a private [libslirp](https://gitlab.freedesktop.org/slirp/libslirp)
instance. Any emulator that can attach its serial port to a socket / PTY can
use it as a dial-up ISP:

- **QEMU**: `-serial unix:/tmp/pppisp.sock,server=off`
- **DOSBox-X**: `serial1=modem` then `ATD127.0.0.1:5555` (set `tcp_port = 5555` in the config file)
- **86Box / PCem / other**: serial-to-socket bridge (socat, etc.)

Implemented protocols:

- RFC 1662 HDLC framing (0x7e flags, byte stuffing, FCS-16)
- RFC 1661 LCP: MRU, ACCM (0xffffffff), Authentication-Protocol, Magic-Number,
  Echo-Request/Reply keepalive; PFC/ACFC and all other options rejected
- RFC 1334 PAP (server side)
- RFC 1994 CHAP-MD5 (server side; MS-CHAP/EAP not supported)
- RFC 1332 IPCP: assigns a fixed IPv4 address (default 10.0.2.15) and DNS
  (default 10.0.2.3), rejects VJ/WINS/old-style address options

## Build

Requirements: C++11 compiler, `pkg-config`, `libslirp` (includes glib).

```sh
make            # builds ./pppispd
make test       # host-side protocol tests (HDLC/LCP/PAP/CHAP-MD5/IPCP)
```

On Termux: `pkg install libslirp`.

## Run

```sh
./pppispd --user alice:secret
./pppispd -c pppisp.conf.example
```

Listening sockets are configured in the config file (see `pppisp.conf.example`);
the UNIX socket and the TCP listener are independent and can be enabled at
the same time:

- `socket`: UNIX listening socket path (default `$TMPDIR/pppisp.sock`, empty
  string disables the UNIX socket)
- `socket_mode`: UNIX socket permissions, octal (default `0600`)
- `tcp_bind`: IPv4 address to bind the TCP listener to (default `127.0.0.1`)
- `tcp_port`: TCP listener port; disabled unless set

Command line options (see `./pppispd --help` and `pppisp.conf.example`):

- `-c/--config <file>`: read configuration file
- `--user user:pass` (repeatable), `--auth chap,pap`, `--no-auth`
- `--terminal-login` / `--no-terminal-login`: text login before PPP (see below)
- `--name`, `--echo-interval`, `--echo-failure`, `--log`, `--log-file <path>`, `--selftest`

`auth` (and `--auth`) is a comma separated list of allowed protocols; the
**first entry is the preferred one**, proposed first in the LCP
Configure-Request, the other entries are only fallbacks when the peer
rejects or NAKs it:

- `auth = chap,pap` — CHAP-MD5 preferred, PAP fallback (default)
- `auth = pap,chap` — PAP preferred, CHAP-MD5 fallback (peer sees the
  password in clear text; only use on a trusted link)
- `auth = pap` / `auth = chap` — one protocol only

### Terminal (text) login

With `terminal_login = true` (or `--terminal-login`) the server first runs a
plain-text login on the raw stream — like a dial-up ISP — and only starts PPP
after it succeeded. This lets text-only clients (Trumpet Winsock login
script, the Windows 95 "post-dial terminal window") authenticate before any
PPP frame is exchanged. Credentials are the same `users` list as PAP/CHAP:

```
\r\nWelcome to ppp-over-socket\r\n\r\nlogin: <username>\r\nPassword: \r\n
Succeed\r\n~..}(first LCP Configure-Request)...
```

- Username characters are echoed (plus `\b \b` for backspace), the password is
  not echoed. Lines end with `\r`, `\n` or `\r\n`; max 64 characters; control
  and 8-bit bytes are dropped. An empty username re-prompts `login:` without
  consuming an attempt.
- Unknown users are prompted for a password as well (no user enumeration).
- `terminal_login_retries` (default 3) failed attempts, then
  `Login incorrect` + disconnect; `terminal_login_timeout` (default 60 s)
  covers the whole login (`Login timed out` + disconnect).
- The `terminal_login_ok` marker (default `Succeed`) is sent once, right
  before the first PPP frame, and doubles as a synchronisation point for
  client scripts (`input 10 Succeed`). It must not contain `~` (0x7e is the
  HDLC flag). It is queued ahead of the LCP Configure-Request, so the byte
  order on the wire is always text-then-PPP.
- A client that skips the login and sends a PPP frame (`0x7e` flag) directly
  is logged as `PPP frame received before login` and disconnected. A literal
  `~` typed as the first character of a line is still accepted (the flag is
  only assumed when `0x7e` is followed by `0xff` or another `0x7e`).
- `terminal_login` is independent of `require_auth`: enable both for
  text login followed by CHAP/PAP, or `terminal_login = true` with
  `require_auth = false` for text login only.

Client side:

- Trumpet Winsock `LOGIN.CMD`: after the CONNECT match, wait for `login:`,
  send the username, wait for `Password:`, send the password, wait for
  `Succeed`, then let Trumpet start PPP. Disable local echo in the terminal
  (the server echoes the username itself).
- Windows 95 dial-up networking: tick "Bring up terminal window after
  dialing" and type the username/password there.
- DOSBox-X `serial1=modem` (TCP) works the same way; `telnet 127.0.0.1 <port>`
  is handy for testing the prompt.

Log messages (`PPP: ...`) go to stderr by default; `log_file` in the config
file (or `--log-file <path>`) appends them to a file instead. The file is
opened in append mode and created if missing. `-q/--quiet` suppresses the
log messages written to stderr; a log file (if configured) still receives
everything.
- `--tcp-port-remaps`, `--udp-port-remaps`: rewrite the destination port of
  TCP/UDP connections the guest opens:
  `[destination[/prefix]:]guest_port:mapped_port`, space separated,
  e.g. `80:8080`, `8000-8010:9000-9010`, `10.0.2.2:80:8080`,
  `192.168.0.0/16:80:8080`. The source port of replies is rewritten back
  transparently. Only IPv4 first fragments are handled; ports embedded in
  protocol payloads (FTP PASV, SIP, ...) are not rewritten.

The PPP peer gets an address from `dhcp_start` (10.0.2.15), gateway
`host` (10.0.2.2) and DNS `dns` (10.0.2.3); all are configurable and are
handed out via IPCP. Each accepted connection gets its own libslirp instance.

### Running under retro-servers

`pppispd` can be started and stopped together with `retro-servers` through its
generic `SubprocessServer` module, so `retro-servers stop` also tears down the
PPP server (and e.g. a local `unbound`). Add to `~/.retro-servers.toml`:

```toml
modules=[
# ... other modules ...
"retroservers:SubprocessServer"
]

# started in list order, stopped in reverse order
[[SubprocessServer.servers]]
name="unbound"
command="/data/data/com.termux/files/usr/bin/unbound"
args=["-d","-c","~/.config/opendesk-dns/unbound.conf"]
ready_check="127.0.0.1:8053"
restart="on-failure"

[[SubprocessServer.servers]]
name="pppispd"
command="/data/data/com.termux/files/usr/bin/pppispd"
args=["-c","~/pppisp.conf"]
ready_pattern="listening on"
restart="on-failure"
```

The configuration file path stays in `args` (the module expands `~` and
`$VAR`); the contents of `pppisp.conf` / `unbound.conf` are not inlined into
the TOML. The child's stdout/stderr is forwarded to `~/.retro-servers.log`
with a `[name]` prefix. `ready_check` is probed before start (must be free)
and after start (waits until it accepts connections); `ready_pattern` watches
the child's output. Do not point `ready_check` at pppispd's TCP port: every
accepted connection creates a PPP session.

Notes:

- Prefer setting `socket =` (empty) in `pppisp.conf`: `pppispd` unlinks the
  UNIX socket path before binding, so a second instance would delete the
  running one's socket. The TCP listener used by emulators is unaffected.
- If an instance is already running (e.g. started via `dns-ctl.sh` or by
  hand), the module logs a "already in use" error and backs off instead of
  killing it; stop the old instance first.
- If `retro-servers` itself is killed with `SIGKILL`, the children survive
  (they run in their own session). Clean them up before restarting:
  `pkill -f pppispd`, `dns-ctl.sh stop`.

### DNS server

`dns` is handed to the peer via IPCP and is also passed to libslirp as its
virtual nameserver (`vnameserver`). The default `10.0.2.3` uses libslirp's
built-in DNS: queries to `vnameserver:53` are rewritten to the first
`nameserver` in the host `resolv.conf` (port 53 only). It has no support for
custom zones/hosts and cannot target a resolver listening on another port.

To serve custom names from a local resolver such as unbound:

1. Run the resolver on a host loopback port, e.g. unbound on
   `127.0.0.1@8053` (non-root Termux cannot bind port 53).
2. Set `dns` to the virtual host address (`10.0.2.2`) and remap port 53 of
   that address to the resolver port, e.g.:
   ```ini
   dns = 10.0.2.2
   udp_port_remaps = 10.0.2.2:1-53:8001-8053
   tcp_port_remaps = 10.0.2.2:1-1023:8001-9023
   ```
3. libslirp treats `vnameserver` specially: only port 53 is allowed (and
   rewritten to the host resolver), other ports fail with `EPERM`. When
   `dns` equals `host`, `SlirpBackend::Init()` therefore sets
   `SlirpConfig.disable_dns = true` (requires `SlirpConfig` version 3,
   available in libslirp 4.x). Traffic to `10.0.2.2` is then translated to
   host loopback with the remapped port unchanged.
4. Clients that set DNS manually (e.g. Trumpet Winsock: `File -> Setup ->
   Name server`, stored as `dns=` in `TRUMPWSK.INI`) must point to the same
   address (`10.0.2.2`).

Example unbound local zone:

```
local-zone: "mysite.com." redirect
local-data: "mysite.com. 300 IN A 10.0.2.2"
```

`redirect` answers all subdomains (including `www.mysite.com`); use `static`
with explicit `local-data` lines for only the listed names.

## Notes

- The server speaks raw PPP over the socket. If the emulator does not provide
  an AT modem front-end (for example a raw QEMU serial socket), add a small AT
  shim (`AT` -> `OK`, `ATD...` -> `CONNECT 57600`) or use an emulator-side modem
  like DOSBox-X's `serial1=modem`.
- Only CHAP-MD5 and PAP are implemented. Peers that only offer MS-CHAP/EAP
  are asked (Configure-Nak) to use CHAP-MD5 or PAP; which one is suggested
  follows the `auth` preference order.

## Security

This is a network service: once a PPP peer completes the handshake it gets
NAT access to the host network through libslirp, and the PPP session itself
has no encryption or integrity protection (PAP sends passwords in clear
text; CHAP-MD5 is weak by modern standards).

- By default the server only listens on a `0600` UNIX socket; the TCP
  listener is disabled unless `tcp_port` is set. Keep `tcp_bind` on a
  loopback address unless you really know what you are doing.
- Do not expose the TCP listener to untrusted networks. If you bind it to a
  non-loopback address, you are responsible for isolating the service
  (firewall, access controls, strong credentials).
- Use throwaway credentials; never reuse real passwords.
- The optional terminal login (if enabled) sends the password in clear text as
  well, and the failure log records only the username and the remaining
  attempt count, never the password.
- This software is provided "as is", without warranty of any kind. The
  authors and licensor are not liable for any damage or security incident
  resulting from its use.

## License

This code is part of the retro-works repository; see the `LICENSE` file in
the repository root.
