#!/usr/bin/env python3
"""Find OnePrint bridges on the LAN and use the installed usbip-win2 client."""
import argparse
from dataclasses import dataclass
import ipaddress
import os
from pathlib import Path
import subprocess
import sys
import threading
import time
import unicodedata

SERVICE = "_oneprint-usbip._tcp.local."
PORT = 3240
BUS_ID = "1-1"
MAX_BRIDGES = 24


@dataclass(frozen=True)
class Bridge:
    name: str
    address: str


def local_networks(adapters):
    interfaces = set()
    for adapter in adapters:
        for ip in adapter.ips:
            if isinstance(ip.ip, str) and 0 < ip.network_prefix < 32:
                iface = ipaddress.IPv4Interface((ip.ip, ip.network_prefix))
                if not (iface.ip.is_loopback or iface.ip.is_unspecified or iface.ip.is_multicast):
                    interfaces.add(iface)
    return interfaces


def display_name(name):
    # mDNS labels are untrusted. Strip control characters, incl. terminal and
    # bidi escapes, and never use a discovered name as a command argument.
    label = name.removesuffix("." + SERVICE)
    return "".join(c for c in label if unicodedata.category(c)[0] != "C")[:80] or "OnePrint"


def resolved_bridges(info, interfaces):
    if (info is None or info.port != PORT or info.properties.get(b"v") != b"1" or
            info.properties.get(b"busid") != BUS_ID.encode() or not info.name.endswith("." + SERVICE)):
        return []
    own = {iface.ip for iface in interfaces}
    bridges = []
    for raw in info.addresses:
        if len(raw) != 4:
            continue
        ip = ipaddress.IPv4Address(raw)
        if (ip.packed[0] in (0, 127) or ip.packed[0] >= 224 or ip in own or
                not any(ip in iface.network and ip not in (iface.network.network_address,
                           iface.network.broadcast_address) for iface in interfaces)):
            continue
        bridges.append(Bridge(display_name(info.name), str(ip)))
    return bridges


def discover(zc, browser_class, interfaces, duration):
    names = set()
    lock = threading.Lock()

    def changed(zeroconf, service_type, name, state_change):
        if service_type != SERVICE:
            return
        with lock:
            if state_change.name == "Removed":
                names.discard(name)
            elif len(names) < MAX_BRIDGES:
                names.add(name)

    browser = browser_class(zc, SERVICE, handlers=[changed])
    try:
        time.sleep(duration)
    finally:
        browser.cancel()
    by_address = {}
    for name in sorted(names):
        info = zc.get_service_info(SERVICE, name, timeout=250)
        for bridge in resolved_bridges(info, interfaces):
            by_address.setdefault(bridge.address, bridge)
    return sorted(by_address.values(), key=lambda b: (b.name.casefold(), b.address))[:MAX_BRIDGES]


def choose(bridges, ask=input, tell=print):
    for number, bridge in enumerate(bridges, 1):
        tell(f"  {number}. {bridge.name}  ({bridge.address}:{PORT})")
    choice = ask("请选择打印桥编号（回车退出）：").strip()
    if not choice:
        return None
    if not choice.isascii() or not choice.isdecimal() or len(choice) > 2 or not 1 <= int(choice) <= len(bridges):
        tell("编号无效，未连接任何设备。")
        return None
    return bridges[int(choice) - 1]


def connect(client, bridge, ask=input, tell=print, run=subprocess.run):
    # No shell and no port, bus ID or executable path from DNS-SD records.
    addr = str(ipaddress.IPv4Address(bridge.address))
    tell(f"已选择 {bridge.name}（{addr}）。局域网公告可能被冒充，请确认这是你的打印桥。")
    if ask("输入 y 列出这台打印桥的 USB 设备，其他键退出：").strip().lower() != "y":
        return 0
    result = run([client, "list", "-r", addr], timeout=15)
    if result.returncode:
        tell("列出设备失败。检查工作台状态及白名单，再试一次。")
        return result.returncode
    if ask(f"确认上方列表有 {BUS_ID} 且型号正确后，输入 y 挂载：").strip().lower() != "y":
        return 0
    result = run([client, "attach", "-r", addr, "-b", BUS_ID], timeout=105)
    if result.returncode:
        tell("挂载失败。请在 OnePrint 工作台查看最近故障或拒绝原因。")
    else:
        tell("已请求挂载。请在设备管理器核对型号，再使用原厂驱动。")
        tell("用完后：usbip.exe port 查看本机端口，再用 usbip.exe detach -p <本机端口号>。")
    return result.returncode


def installed_client():
    # Look only in the installer directory and explicitly configured absolute
    # PATH entries. Do not implicitly execute an exe in the working directory.
    default = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "USBip"
    directories = [default, *(Path(p.strip('"')) for p in os.environ.get("PATH", "").split(os.pathsep) if p)]
    for directory in directories:
        if directory.is_absolute() and (exe := directory / "usbip.exe").is_file():
            return str(exe)
    return None


def main():
    parser = argparse.ArgumentParser(description="按名称寻找并连接同一 IPv4 子网内的 OnePrint 打印桥")
    parser.add_argument("--list", action="store_true", help="仅显示发现结果，不运行 USB/IP 客户端")
    args = parser.parse_args()
    try:
        from ifaddr import get_adapters
        from zeroconf import IPVersion, ServiceBrowser, Zeroconf
    except ImportError:
        print("请先安装发现依赖：python -m pip install zeroconf", file=sys.stderr)
        return 2
    client = None if args.list else installed_client()
    if not args.list and not client:
        print("找不到 usbip.exe。请安装签名版 usbip-win2 并将其目录加入 PATH；可先用 --list 查找打印桥。", file=sys.stderr)
        return 2
    try:
        interfaces = local_networks(get_adapters())
        if not interfaces:
            print("没有可用的局域网 IPv4 接口。")
            return 1
        print("正在发现局域网内的 OnePrint 打印桥……", flush=True)
        with Zeroconf(interfaces=sorted({str(i.ip) for i in interfaces}), ip_version=IPVersion.V4Only) as zc:
            bridges = discover(zc, ServiceBrowser, interfaces, duration=3)
        if not bridges:
            print("未发现打印桥。确认已启用 USB/IP、电脑在同一子网且防火墙允许 mDNS；也可使用工作台的手动命令。")
            return 1
        if args.list:
            for b in bridges:
                print(f"{b.name}  ({b.address}:{PORT})")
            return 0
        bridge = choose(bridges)
        return connect(client, bridge) if bridge else 0
    except (EOFError, KeyboardInterrupt):
        print("\n已取消。")
        return 1
    except subprocess.TimeoutExpired:
        print("USB/IP 客户端超时。请查看工作台和本机端口状态，不要重复挂载。", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"发现或连接失败：{exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
