"""Discover local UPnP devices and query Samsung TV identity fields only."""
import argparse
import ipaddress
import json
import socket
import time
import urllib.request
from concurrent.futures import ThreadPoolExecutor


def identify(host):
    try:
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        with opener.open(f"http://{host}:8001/api/v2/", timeout=3) as response:
            data = json.load(response)
        device = data.get("device", {})
        fields = ("model", "modelName", "type", "OS", "firmwareVersion", "developerMode")
        result = {key: device[key] for key in fields if key in device}
        if result:
            result["ip"] = host
            return result
    except (OSError, ValueError):
        pass
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--subnet', help='Explicit local private IPv4 subnet, /24 or smaller; queries port 8001 only')
    args = parser.parse_args()
    if args.subnet:
        network = ipaddress.ip_network(args.subnet)
        if network.version != 4 or not network.is_private or network.prefixlen < 24:
            parser.error('Expected a local private IPv4 subnet /24 or smaller')
        with ThreadPoolExecutor(max_workers=32) as pool:
            for result in pool.map(identify, map(str, network.hosts())):
                if result:
                    print(json.dumps(result))
        return
    hosts = set()
    message = (
        'M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n'
        'MAN: "ssdp:discover"\r\nMX: 2\r\nST: ssdp:all\r\n\r\n'
    ).encode("ascii")
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP) as sock:
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 2)
        sock.settimeout(0.5)
        for _ in range(2):
            sock.sendto(message, ("239.255.255.250", 1900))
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            try:
                _, address = sock.recvfrom(65535)
                hosts.add(address[0])
            except socket.timeout:
                continue
    print(f"UPnP responders: {len(hosts)}")
    with ThreadPoolExecutor(max_workers=8) as pool:
        for result in pool.map(identify, sorted(hosts)):
            if result:
                print(json.dumps(result))


if __name__ == "__main__":
    main()
