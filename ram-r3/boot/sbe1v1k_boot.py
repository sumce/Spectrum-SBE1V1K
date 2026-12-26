#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Spectrum / Askey SBE1V1K R3 RAM boot (Windows 10/11, Python 3.9+).
Connect just this PC and the router's 2.5G LAN. No installed packages needed.
Recovery format: https://github.com/OneNAS-space/Askey_Spectrum_SBE1V1K/blob/main/README_SBE1V1K_cn.md
"""
import argparse
import ctypes as ct
import errno
import hashlib
import http.client
import ipaddress
import os
from pathlib import Path
import select
import socket
import struct
import subprocess
import sys
import time
import uuid
from contextlib import ExitStack
from struct import pack, unpack_from

FIRST = "rtq7300t_boot_auto_upgrade_fw.img"
SECOND = "initramfs.itb"
R3_SIZE = 16268380
R3_SHA = "a1939fa1b024a89862be98fa5f69f9453714879141553aba2bec69f19ed49884"
PC = "192.168.8.2"
LAN = "192.168.8.1"
# (prefix, one short lease, SHA-256 of the mkimage-built reference launcher)
PROFILES = {
    PC: (24, "192.168.8.10", "d9f4020514f7c50cfa387d056707f49eed92a3ec4677fd6699334345ca6a8a1b"),
    "172.16.252.252": (16, "172.16.252.10", "997bbdb9e373fe5d803e7aa8cbf75931607fd9b18c79d929f388752121bb43b2"),
}
COOKIE = b"\x63\x82\x53\x63"


def log(text):
    print(time.strftime("[%H:%M:%S]"), text, flush=True)


def launcher(server):
    """Deterministic inline FIT, byte-identical to the two mkimage references."""
    command = (f"setenv serverip {server}\n"
               "tftpboot 0x80000000 initramfs.itb\n"
               "bootm 0x80000000\n").encode("ascii")
    names = b"description\0#address-cells\0data\0type\0arch\0compression\0algo\0timestamp\0value\0"
    tree = bytearray()

    def padded(data):
        tree.extend(data + bytes(-len(data) % 4))

    def node(name):
        tree.extend(pack(">I", 1))
        padded(name.encode() + b"\0")

    def prop(name, data):
        if isinstance(data, str):
            data = data.encode() + b"\0"
        tree.extend(pack(">III", 3, len(data), names.index(name.encode() + b"\0")))
        padded(data)

    node("")
    prop("timestamp", pack(">I", 1798215600))
    prop("description", "SBE1V1K recovery launcher")
    prop("#address-cells", pack(">I", 1))
    node("images")
    for name, desc, kind, payload in (
        ("RTQ7300T", "model marker", "firmware", b"\0"),
        ("script", "boot OpenWrt initramfs", "script", command)
    ):
        node(name)
        prop("description", desc)
        prop("data", payload)
        prop("type", kind)
        prop("arch", "arm")
        prop("compression", "none")
        node("hash-1")
        prop("value", hashlib.sha256(payload).digest())
        prop("algo", "sha256")
        tree.extend(pack(">II", 2, 2))
    tree.extend(pack(">III", 2, 2, 9))
    offset = 56 + len(tree)
    header = pack(">10I", 0xd00dfeed, offset + len(names) + 136, 56, offset,
                  40, 17, 16, 0, len(names), len(tree))
    image = header + bytes(16) + tree + names + bytes(136)
    if hashlib.sha256(image).hexdigest() != PROFILES[server][2]:
        raise ValueError("第一阶段引导文件校验失败，已停止。")
    return image


def load_files(server):
    path = Path(__file__).resolve().with_name(SECOND)
    if not path.is_file():
        raise ValueError(f"请将 R3 的 {SECOND} 放在脚本旁边。没有找到 {path}")
    if path.stat().st_size != R3_SIZE:
        raise ValueError(f"文件大小不匹配。需要 R3 原文件 {R3_SIZE:,} 字节。")
    image = path.read_bytes()
    if hashlib.sha256(image).hexdigest() != R3_SHA:
        raise ValueError("R3 SHA-256 不符。请重新下载，不能使用其他版本或升级包。")
    first = launcher(server)
    log(f"校验通过。第一阶段 {len(first)} 字节，R3 {len(image):,} 字节。")
    return {FIRST: first, SECOND: image}


def dhcp_options(data):
    options = {}
    pos = 240
    while pos < len(data):
        code = data[pos]
        pos += 1
        if code == 255:
            return options
        if code == 0:
            continue
        if pos >= len(data):
            return {}
        size = data[pos]
        pos += 1
        if pos + size > len(data):
            return {}
        options[code] = data[pos:pos + size]
        pos += size
    return options


def dhcp_response(data, server, locked_mac):
    """Only local Ethernet DISCOVER/REQUEST. No relay, gateway, DNS or renewals."""
    if (len(data) < 244 or data[:4] != b"\x01\x01\x06\x00"
            or data[24:28] != bytes(4) or data[236:240] != COOKIE):
        return
    mac = data[28:34]
    if (mac[0] & 1 or mac == bytes(6) or
            (locked_mac is not None and locked_mac != mac)):
        return
    prefix, client, _ = PROFILES[server]
    local = socket.inet_aton(server)
    lease = socket.inet_aton(client)
    mask = ipaddress.ip_interface(f"{server}/{prefix}").netmask.packed
    opts = dhcp_options(data)
    kind = opts.get(53)
    if kind == b"\x01":
        reply = 2
    elif kind == b"\x03":
        if opts.get(54, local) != local or opts.get(50, lease) != lease:
            return
        if data[12:16] not in (bytes(4), lease):
            return
        reply = 5
    else:
        return
    buf = bytearray(236)
    buf[:4] = b"\x02\x01\x06\x00"
    buf[4:8] = data[4:8]
    buf[10:12] = b"\x80\x00"
    buf[16:20] = lease
    buf[20:24] = local
    buf[28:34] = mac
    buf[108:108 + len(FIRST)] = FIRST.encode()
    buf.extend(COOKIE)
    for code, val in [(53, bytes([reply])), (54, local), (51, pack("!I", 300)),
                      (1, mask), (43, b"askey"), (66, server.encode()), (67, FIRST.encode())]:
        buf.extend(bytes([code, len(val)]) + val)
    buf.append(255)
    return mac, ("OFFER" if reply == 2 else "ACK"), bytes(buf).ljust(300, b"\0")


def wired_index(server):
    """Read IPv4 settings. PersistentStore covers a powered-off LAN adapter."""
    prefix = PROFILES[server][0]
    script = r"""
$ErrorActionPreference = 'Stop'
$ip = 'SERVER_IP'
$rows = @(Get-NetIPAddress -AddressFamily IPv4 -PolicyStore ActiveStore |
  Where-Object { $_.IPAddress -eq $ip })
if ($rows.Count -eq 0) {
  $rows = @(Get-NetIPAddress -AddressFamily IPv4 -PolicyStore PersistentStore |
    Where-Object { $_.IPAddress -eq $ip })
}
if ($rows.Count -ne 1 -or $rows[0].PrefixLength -ne PREFIX_LEN) { exit 11 }
if ($rows[0].AddressState -eq 'Duplicate') { exit 12 }
$i = $rows[0].InterfaceIndex
$nic = Get-NetAdapter -InterfaceIndex $i -IncludeHidden
if (-not $nic.HardwareInterface -or
    ($nic.InterfaceType -ne 6 -and $nic.ifType -ne 6)) { exit 13 }
Write-Output $i
""".replace("SERVER_IP", server).replace("PREFIX_LEN", str(prefix))
    ps = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    result = subprocess.run([str(ps), "-NoProfile", "-NonInteractive", "-Command", script],
                            capture_output=True, timeout=25)
    if result.returncode == 11:
        raise ValueError(f"没有找到唯一的 {server}/{prefix}。请将有线网卡设为该静态地址，"
                         "先让路由器正常通电，等网口亮起再启动脚本。")
    if result.returncode == 12:
        raise ValueError(f"系统报告 {server} 地址冲突。请先隔离两台设备。")
    if result.returncode == 13:
        raise ValueError("此地址没有绑定到物理以太网卡，已停止。请检查网线与有线 IPv4。")
    if result.returncode or not result.stdout.strip().isdigit():
        raise ValueError("读取有线网卡失败。请在 Windows 10/11 的管理员 PowerShell 中重试。")
    return int(result.stdout.strip())


class _Buffer(ct.Structure):
    _fields_ = [("len", ct.c_uint32), ("buf", ct.c_void_p)]


class _Msg(ct.Structure):
    _fields_ = [("name", ct.c_void_p), ("namelen", ct.c_int),
                ("bufs", ct.POINTER(_Buffer)), ("count", ct.c_uint32),
                ("control", _Buffer), ("flags", ct.c_uint32)]


class WiredDHCP:
    """Winsock IP_PKTINFO: check the input interface and pin the reply to it."""
    PKTINFO = 19
    CH = struct.Struct("@Nii")     # WSACMSGHDR (native SIZE_T, INT, INT)
    PKT = struct.Struct("@4sI")    # IN_PKTINFO (network IPv4, native ifIndex)

    def __init__(self, sock, server, idx):
        self.sock, self.server, self.idx, self.mac = sock, server, idx, None
        sock.setsockopt(socket.IPPROTO_IP, self.PKTINFO, 1)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.ws = ws = ct.WinDLL("ws2_32.dll")
        handle, ptr, dword = ct.c_size_t, ct.c_void_p, ct.c_uint32
        self.fd = handle(sock.fileno())
        ws.WSAIoctl.argtypes = (handle, dword, ptr, dword, ptr, dword, ptr, ptr, ptr)
        # SIO_GET_EXTENSION_FUNCTION_POINTER, WSAID_WSARECVMSG
        guid = ct.create_string_buffer(uuid.UUID("f689d7c8-6f1f-436b-8a53-e54fe351c322").bytes_le)
        address, got = ptr(), dword()
        if ws.WSAIoctl(self.fd, 0xc8000006, guid, 16, ct.byref(address),
                       ct.sizeof(address), ct.byref(got), None, None) != 0:
            raise ct.WinError(ws.WSAGetLastError())
        self.recvmsg = ct.WINFUNCTYPE(ct.c_int, handle, ptr, ptr, ptr, ptr)(address.value)
        ws.WSASendMsg.argtypes = (handle, ptr, dword, ptr, ptr, ptr)

    @staticmethod
    def message(peer, data, control):
        b = _Buffer(len(data), ct.addressof(data))
        c = _Buffer(len(control), ct.addressof(control))
        return _Msg(ct.addressof(peer), len(peer), ct.pointer(b), 1, c, 0)

    def handle(self):
        peer = ct.create_string_buffer(16)
        data = ct.create_string_buffer(4096)
        control = ct.create_string_buffer(256)
        msg = self.message(peer, data, control)
        size = ct.c_uint32()
        if self.recvmsg(self.fd, ct.byref(msg), ct.byref(size), None, None) != 0:
            code = self.ws.WSAGetLastError()
            if code in (10035, 10040, 10054):
                return
            raise ct.WinError(code)
        if peer.raw[2:4] != pack("!H", 68) or msg.flags & 0x300:
            return
        pos, index = 0, None
        while pos + self.CH.size <= msg.control.len:
            length, level, kind = self.CH.unpack_from(control, pos)
            if length < self.CH.size or pos + length > msg.control.len:
                return
            if level == socket.IPPROTO_IP and kind == self.PKTINFO:
                if length < self.CH.size + self.PKT.size:
                    return
                _, index = self.PKT.unpack_from(control, pos + self.CH.size)
                break
            align = ct.sizeof(ct.c_size_t)
            pos += (length + align - 1) & -align
        if index != self.idx:
            return
        response = dhcp_response(data.raw[:size.value], self.server, self.mac)
        if not response:
            return
        mac, kind, payload = response
        # One broadcast reply on the wired interface only, never on Wi-Fi.
        peer.raw = pack("=H", socket.AF_INET) + pack("!H", 68) + b"\xff" * 4 + bytes(8)
        info = self.PKT.pack(socket.inet_aton(self.server), self.idx)
        raw = self.CH.pack(self.CH.size + len(info), socket.IPPROTO_IP, self.PKTINFO) + info
        control = ct.create_string_buffer(raw, len(raw))
        data = ct.create_string_buffer(payload, len(payload))
        msg = self.message(peer, data, control)
        if self.ws.WSASendMsg(self.fd, ct.byref(msg), 0, ct.byref(size), None, None) != 0:
            code = self.ws.WSAGetLastError()
            if code in (10049, 10050, 10051):
                log("有线地址还未就绪，等待下一次 DHCP 请求。")
                return
            raise ct.WinError(code)
        self.mac = mac
        log(f"DHCP {kind} → {PROFILES[self.server][1]}，选项 43 = askey")


def tftp_request(request, files):
    if request[:2] != b"\0\1" or not request.endswith(b"\0"):
        return
    fields = request[2:-1].split(b"\0")
    if len(fields) < 2 or len(fields) % 2 or fields[1].lower() != b"octet":
        return
    name = fields[0].lstrip(b"/").decode("ascii", "replace")
    if name not in files:
        return
    options = {}
    for opt, val in zip(fields[2::2], fields[3::2]):
        key = opt.lower()
        if not val.isdigit() or len(val) > 9:
            continue
        n = int(val)
        if key == b"blksize" and 8 <= n <= 65464:
            options[key] = min(n, 1468)
        elif key == b"tsize" and n == 0:
            options[key] = len(files[name])
        elif key == b"timeout" and 1 <= n <= 10:
            options[key] = n
    return name, options


def transmit(server, peer, data, options):
    block = options.get(b"blksize", 512)
    interval = options.get(b"timeout", 1.5)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind((server, 0))
        sock.connect(peer)

        def exchange(packet, number):
            ack = pack("!HH", 4, number & 65535)
            for _ in range(5):
                sock.send(packet)
                end = time.monotonic() + interval
                while time.monotonic() < end:
                    sock.settimeout(max(0.001, end - time.monotonic()))
                    try:
                        result = sock.recv(2048)
                    except socket.timeout:
                        break
                    if result == ack:
                        return
                    if result[:2] == b"\0\5":
                        raise OSError("客户端中止了 TFTP 传输。")
            raise TimeoutError(f"TFTP 等待第 {number} 块确认超时。")

        if options:
            exchange(b"\0\6" + b"".join(k + b"\0" + str(v).encode() + b"\0"
                                       for k, v in options.items()), 0)
        progress = 10
        for start in range(0, len(data) + 1, block):
            part = data[start:start + block]
            number = start // block + 1
            exchange(pack("!HH", 3, number & 65535) + part, number)
            if len(data) > 100000 and (start + len(part)) * 100 >= progress * len(data):
                log(f"TFTP {progress}%")
                progress += 10


def udp(stack, ip, port):
    sock = stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
    if os.name == "nt":
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
    try:
        sock.bind((ip, port))
    except OSError as exc:
        sock.close()
        if exc.errno in (errno.EADDRNOTAVAIL, 10049):
            raise ValueError(f"有线地址 {ip} 暂不可用。先让网口连上，检查静态 IP 后再运行。") from exc
        raise ValueError(f"无法监听 UDP {port}。请退出其他 TFTP/DHCP 软件，用管理员权限重试。{exc}") from exc
    return sock


def serve(server, files, tftp_only):
    prefix, lease, _ = PROFILES[server]
    subnet = ipaddress.ip_interface(f"{server}/{prefix}").network
    with ExitStack() as stack:
        dhcp = None
        if not tftp_only:
            if os.name != "nt":
                raise ValueError("内置 DHCP 适用于 Windows 10/11。已有独立 DHCP 可使用 --tftp-only。")
            idx = wired_index(server)
            log(f"已选有线网卡 #{idx}，电脑 {server}/{prefix}。")
            dhcp = WiredDHCP(udp(stack, "", 67), server, idx)
        listener = udp(stack, server, 69)
        sockets = [listener] + ([dhcp.sock] if dhcp else [])
        log("服务已就绪。沿用原来的内存启动方法。原厂恢复模式请断电 5 秒，按住 Reset 上电约 12 秒后松开。")
        log("等待请求，3 分钟无请求会退出。Ctrl+C 可随时停止。")
        deadline = time.monotonic() + 180
        device = None
        while time.monotonic() < deadline:
            ready = select.select(sockets, [], [], 0.5)[0]
            if dhcp and dhcp.sock in ready:
                dhcp.handle()
            if listener not in ready:
                continue
            try:
                request, peer = listener.recvfrom(4096)
            except ConnectionResetError:
                continue
            if ipaddress.ip_address(peer[0]) not in subnet or peer[0] == server:
                continue
            if device and peer[0] != device:
                continue
            if dhcp and dhcp.mac and peer[0] != lease:
                continue
            rrq = tftp_request(request, files)
            if not rrq:
                listener.sendto(b"\0\5\0\2Read only: SBE1V1K R3\0", peer)
                continue
            name, options = rrq
            device = peer[0]
            log(f"{device} 请求 {name}，块大小 {options.get(b'blksize', 512)}。")
            try:
                transmit(server, peer, files[name], options)
            except OSError as exc:
                log(f"传输未确认完成，等待重试。{exc}")
                continue
            log(f"已确认传输 {name}，共 {len(files[name]):,} 字节。")
            if name == SECOND:
                return
            deadline = time.monotonic() + 120
        raise TimeoutError("未收到完整的固件传输确认。检查 2.5G LAN1、Python 的防火墙权限和 Reset 时机。")


def check_lan():
    log(f"传输服务已关闭。等待 http://{LAN}/ ，最多 120 秒。传输成功不代表系统已启动。")
    end = time.monotonic() + 120
    while time.monotonic() < end:
        conn = http.client.HTTPConnection(LAN, 80, timeout=2, source_address=(PC, 0))
        try:
            conn.request("GET", "/cgi-bin/luci/")
            reply = conn.getresponse()
            body = reply.read(32768).lower()
            if b"luci" in body or b"openwrt" in body or "luci" in reply.getheader("Location", "").lower():
                log(f"检测到 LuCI / OpenWrt 页面。请打开 http://{LAN}/ 核对版本，登录 root 并设置密码。")
                return True
            log(f"管理地址已返回 HTTP {reply.status}，请手动确认是否为 R3。")
        except (OSError, http.client.HTTPException):
            pass
        finally:
            conn.close()
        time.sleep(3)
    log("未确认 LuCI。请记录正面灯色，保持电脑 192.168.8.2/24，试试其他 LAN 口。")
    return False


def main():
    ap = argparse.ArgumentParser(description="SBE1V1K R3 专用内存启动工具")
    ap.add_argument("--check", action="store_true", help="只校验文件，不打开端口")
    ap.add_argument("--tftp-only", action="store_true", help="外部 DHCP 已配置 askey 时只开 TFTP")
    ap.add_argument("--server", choices=list(PROFILES), default=PC, help="有线网卡 IPv4，默认 192.168.8.2")
    args = ap.parse_args()
    files = load_files(args.server)
    if args.check:
        return 0
    print("仅适用于 SBE1V1K 原厂恢复或已确认的 RAM 启动流程。禁止在自动写入模式下使用。")
    print("先退出其他 TFTP 软件。请只用网线直连电脑与 2.5G LAN1，拔掉 WAN 和其他网线。")
    if not args.tftp_only:
        input("确认直连后按回车，开启临时 DHCP 和只读 TFTP。")
    serve(args.server, files, args.tftp_only)
    if args.server != PC:
        log(f"传输服务已关闭。请把有线 IPv4 改回 {PC}/24，等待 1–2 分钟后打开 http://{LAN}/")
        return 0
    return 0 if check_lan() else 2


if __name__ == "__main__":
    try:
        status = main()
    except (KeyboardInterrupt, EOFError):
        print("\n已停止。")
        status = 130
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        log(f"已停止。{exc}")
        status = 1
    if os.name == "nt" and len(sys.argv) == 1 and sys.stdin.isatty():
        try:
            input("按回车退出。")
        except (KeyboardInterrupt, EOFError):
            pass
    sys.exit(status)
