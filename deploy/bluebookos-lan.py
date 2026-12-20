"""Keep nginx bound to the configured private LANs as interface addresses rotate."""

import ipaddress
import json
import os
from pathlib import Path
import re
import signal
import subprocess

CONFIG = Path.home() / ".config/bluebookos/lan"
PRIVATE = tuple(map(ipaddress.ip_network, ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16", "fc00::/7")))


def lan_config(settings, links):
    host, *prefixes = settings.split()
    if not re.fullmatch(r"[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.local", host):
        raise ValueError("expected a .local hostname")
    networks = [ipaddress.ip_network(prefix) for prefix in prefixes]
    if not networks or any(not any(net.version == block.version and net.subnet_of(block)
                                   for block in PRIVATE) for net in networks):
        raise ValueError("configure trusted RFC 1918 or IPv6 ULA subnets")

    addresses = set()
    for link in links:
        for info in link["addr_info"]:
            if not info.get("local") or info.get("tentative") or info.get("dadfailed"):
                continue
            addr = ipaddress.ip_address(info["local"])
            if any(addr in net for net in networks):
                addresses.add(f"[{addr}]" if addr.version == 6 else str(addr))
    if not addresses:
        raise RuntimeError("no active addresses on the configured LANs")

    directives = [f"listen {addr}:9601 ssl;" for addr in sorted(addresses)]
    directives.extend(f"allow {net};" for net in networks)
    return host, "\n        ".join(directives)


def main():
    runtime = Path(os.environ["RUNTIME_DIRECTORY"])
    nginx = [Path.home() / ".local/bin/bluebookos-nginx", "-e", "stderr",
             "-p", runtime, "-c", "nginx.conf"]
    template = Path(__file__).with_suffix(".conf").read_text()
    # Paths in nginx.conf are relative to the private runtime directory.
    (runtime / "tls").symlink_to(CONFIG, target_is_directory=True)
    process = None
    previous = None
    while True:
        links = json.loads(subprocess.check_output(["ip", "-j", "addr", "show", "up", "scope", "global"]))
        host, rules = lan_config((CONFIG / "network").read_text(), links)
        config = template.replace("@HOST@", host).replace("@LAN@", rules)
        current = (config, (CONFIG / "server.crt").stat().st_mtime_ns,
                   (CONFIG / "server.key").stat().st_mtime_ns)
        if current != previous:
            (runtime / "nginx.conf").write_text(config)
            subprocess.run([*nginx, "-t", "-q"], check=True)
            if process is None:
                process = subprocess.Popen(nginx)
            else:
                process.send_signal(signal.SIGHUP)
            previous = current
        try:
            return process.wait(timeout=60)
        except subprocess.TimeoutExpired:
            pass


if __name__ == "__main__":
    raise SystemExit(main())
