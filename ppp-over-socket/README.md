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
- `--name`, `--echo-interval`, `--echo-failure`, `--log`, `--log-file <path>`, `--selftest`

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

## Notes

- The server speaks raw PPP over the socket. If the emulator does not provide
  an AT modem front-end (for example a raw QEMU serial socket), add a small AT
  shim (`AT` -> `OK`, `ATD...` -> `CONNECT 57600`) or use an emulator-side modem
  like DOSBox-X's `serial1=modem`.
- Only CHAP-MD5 and PAP are implemented. Peers that only offer MS-CHAP/EAP
  are asked (Configure-Nak) to use CHAP-MD5 or PAP.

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
- This software is provided "as is", without warranty of any kind. The
  authors and licensor are not liable for any damage or security incident
  resulting from its use.

## License

This code is part of the retro-works repository; see the `LICENSE` file in
the repository root.
