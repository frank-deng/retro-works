### NE2000配置

需要准备DOS下的NE2000驱动和WINPKT驱动，以保证Windows 3.x下的Trumpet Winsock能正常使用NE2000网卡。

DOSBox-X需要在`dosbox-x.conf`中将NE2000的`backend`设置为`slirp`，然后在`[ethernet, slirp]`小节中进行以下设置：

	mtu                   = 1500
	mru                   = 1500
	ipv4_network          = 10.0.2.0
	ipv4_netmask          = 255.255.255.0
	ipv4_host             = 10.0.2.2
	ipv4_nameserver       = 8.8.8.8
	ipv4_dhcp_start       = 10.0.2.15

`AUTOEXEC.BAT`中添加以下命令：

	LH NE2000.COM 0x60 3 0x300
	LH WINPKT.COM 0x60

Trumpet Winsock中进行以下设置：

* 设置`IP address`为`10.0.2.15`
* 设置`Netmask`为`255.255.255.0`
* 设置`Default gateway`为`10.0.2.2`
* 设置`Packet vector`为`60`
* 设置`MTU`为`1500`
* 设置`TCP RWIN`和`TCP RSS`为`1460`

之后通过 `10.0.2.2`+端口号 即可访问DOSBox-X模拟器所在主机上的服务（主机上的服务可绑定`127.0.0.1`以限制仅本机可访问）。

### DNS配置

Linux主机端DNSmasq可使用以下配置：

	bind-interfaces
	no-resolv
	no-hosts
	server=8.8.8.8
	listen-address=10.0.2.15
	address=/mysite.com/10.0.2.2
	address=/www.mysite.com/10.0.2.2

使用`ppp-over-socket`（如Termux/Android环境，非root无法绑定53端口）时，可在主机端运行unbound并监听`127.0.0.1@8053`：

	server:
	    interface: 127.0.0.1@8053
	    access-control: 127.0.0.0/8 allow
	    local-zone: "mysite.com." redirect
	    local-data: "mysite.com. 300 IN A 10.0.2.2"

	forward-zone:
	    name: "."
	    forward-addr: 223.5.5.5
	    forward-addr: 8.8.8.8

`pppisp.conf`中设置`dns = 10.0.2.2`（既通过IPCP下发给客户端，也作为libslirp的虚拟DNS地址），并保留把`10.0.2.2:53`映射到宿主`8053`的`udp_port_remaps`/`tcp_port_remaps`规则。Trumpet Winsock在`File -> Setup -> Name server`中填`10.0.2.2`（`TRUMPWSK.INI`中为`dns=10.0.2.2`）。详见[ppp-over-socket/README.md](ppp-over-socket/README.md)的DNS server小节。

Termux环境下，`unbound`和`pppispd`可以交给`retro-servers`托管（`retroservers:SubprocessServer`模块，见`retro-servers.example.toml`的`[[SubprocessServer.servers]]`配置段），随`retro-servers`一起启停；此时`dns-ctl.sh`仅作应急独立启动工具使用。详见[ppp-over-socket/README.md](ppp-over-socket/README.md)的Running under retro-servers小节。
