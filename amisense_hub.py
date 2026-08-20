#!/usr/bin/env python3
"""
AmiSense Hub (Python)
- Discovers ESP32 devices via mDNS (_amisense._tcp.local.)
- Sends TCP commands: "log", "on", "off"
- Works on Windows/macOS/Linux (requires: pip install zeroconf)

Usage:
  python amisense_hub.py list
  python amisense_hub.py log <device>         # device can be ".local name", IP, or partial match
  python amisense_hub.py on  <device>
  python amisense_hub.py off <device>
"""

import socket
import json
import sys
import time
from dataclasses import dataclass
from typing import List, Optional, Tuple

# ------------- Zeroconf discovery -------------
try:
    from zeroconf import ServiceBrowser, ServiceStateChange, Zeroconf
except ImportError:
    print("Missing dependency: zeroconf. Install with: pip install zeroconf")
    sys.exit(1)

SERVICE_TYPE = "_amisense._tcp.local."
DEFAULT_PORT = 5001
TCP_TIMEOUT = 3.0  # seconds


@dataclass
class AmiDevice:
    name: str           # e.g. AmiSense_Power_IoT-ABC123.local.
    addresses: List[str]  # IPv4 strings
    port: int
    properties: dict

    @property
    def shortname(self) -> str:
        # Strip the trailing .local.
        return self.name[:-7] if self.name.endswith(".local.") else self.name


class _Collector:
    def __init__(self):
        self.devices: List[AmiDevice] = []

    def _handle(self, zeroconf, service_type, name, state_change):
        if state_change not in (ServiceStateChange.Added, ServiceStateChange.Updated):
            return
        info = zeroconf.get_service_info(service_type, name, timeout=2000)
        if not info:
            return
        addrs = []
        for a in info.addresses:
            try:
                addrs.append(socket.inet_ntoa(a))
            except Exception:
                pass
        props = {k.decode("utf-8", "ignore"): v.decode("utf-8", "ignore") if isinstance(v, bytes) else v
                 for k, v in (info.properties or {}).items()}
        dev = AmiDevice(name=name, addresses=addrs, port=info.port or DEFAULT_PORT, properties=props)
        # replace if exists
        self.devices = [d for d in self.devices if d.name != dev.name]
        self.devices.append(dev)


def discover_devices(duration: float = 3.0) -> List[AmiDevice]:
    """Discover AmiSense devices via mDNS for `duration` seconds."""
    zc = Zeroconf()
    collector = _Collector()
    browser = ServiceBrowser(zc, SERVICE_TYPE, handlers=[collector._handle])
    try:
        time.sleep(duration)
    finally:
        zc.close()
    return collector.devices


# ------------- TCP helper -------------

def _send_tcp(ip: str, port: int, line: str, timeout: float = TCP_TIMEOUT) -> str:
    """
    Connect to (ip, port), send a single line (with newline),
    read one line of response, return raw string.
    """
    with socket.create_connection((ip, port), timeout=timeout) as s:
        s.settimeout(timeout)
        msg = (line.rstrip("\r\n") + "\n").encode("utf-8")
        s.sendall(msg)
        # read until \n
        chunks = []
        while True:
            b = s.recv(1)
            if not b:
                break
            chunks.append(b)
            if b == b"\n":
                break
        return b"".join(chunks).decode("utf-8", "ignore").strip()


# ------------- Public API -------------

def list_devices() -> List[Tuple[str, str, int]]:
    """
    Returns [(name, ip, port), ...]. If a device has multiple IPs, the first IPv4 is used.
    """
    devs = discover_devices()
    results = []
    for d in devs:
        ip = d.addresses[0] if d.addresses else ""
        results.append((d.shortname, ip, d.port))
    return results


def resolve_device(target: str) -> Tuple[str, int]:
    # IP direct?
    try:
        socket.inet_aton(target)
        return target, DEFAULT_PORT
    except OSError:
        pass

    # Try discovery twice with a longer window
    for attempt in (1, 2):
        devs = discover_devices(duration=3.0 if attempt == 1 else 5.0)
        if devs:
            # exact or partial match (case-insensitive)
            low = target.lower()
            # exact
            for d in devs:
                if d.shortname.lower() == low or d.name.lower() == low:
                    ip = d.addresses[0] if d.addresses else None
                    if ip: return ip, d.port
            # partial
            for d in devs:
                if low in d.shortname.lower() or low in d.name.lower():
                    ip = d.addresses[0] if d.addresses else None
                    if ip: return ip, d.port
        time.sleep(0.2)

    raise RuntimeError("No AmiSense devices discovered on the LAN.")


def get_log(target: str) -> dict:
    """
    Ask device for 'log' JSON (latest telemetry).
    `target` can be IP or name/partial name.
    """
    ip, port = resolve_device(target)
    raw = _send_tcp(ip, port, "log")
    try:
        return json.loads(raw)
    except json.JSONDecodeError:
        raise RuntimeError(f"Device returned non-JSON:\n{raw}")


def relay_on(target: str) -> dict:
    ip, port = resolve_device(target)
    raw = _send_tcp(ip, port, "on")
    try:
        return json.loads(raw)
    except json.JSONDecodeError:
        return {"ok": False, "raw": raw}


def relay_off(target: str) -> dict:
    ip, port = resolve_device(target)
    raw = _send_tcp(ip, port, "off")
    try:
        return json.loads(raw)
    except json.JSONDecodeError:
        return {"ok": False, "raw": raw}


# ------------- Tiny CLI -------------

def _print_devices():
    devs = list_devices()
    if not devs:
        print("No devices found.")
        return
    print("Devices:")
    for name, ip, port in devs:
        print(f"  - {name:30s}  {ip}:{port}")


def _print_usage():
    print(__doc__.strip())


def main(argv: List[str]) -> int:
    if len(argv) < 2:
        _print_usage()
        return 0
    cmd = argv[1].lower()
    if cmd == "list":
        _print_devices()
        return 0
    if len(argv) < 3:
        print("Missing <device>. Example: python amisense_hub.py log AmiSense_Power_IoT-ABC123")
        return 2

    target = argv[2]
    try:
        if cmd == "log":
            j = get_log(target)
            print(json.dumps(j, indent=2))
            return 0
        elif cmd == "on":
            print(relay_on(target))
            return 0
        elif cmd == "off":
            print(relay_off(target))
            return 0
        else:
            _print_usage()
            return 2
    except Exception as e:
        print(f"Error: {e}")
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
