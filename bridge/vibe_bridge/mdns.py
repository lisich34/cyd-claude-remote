"""Advertise the bridge as _vibebridge._tcp so the device finds it without a hard-coded IP."""
from __future__ import annotations

import socket

from zeroconf import IPVersion
from zeroconf.asyncio import AsyncServiceInfo, AsyncZeroconf

SERVICE = "_vibebridge._tcp.local."


def lan_ip() -> str:
    """IP of the interface that routes to the internet (no packets are sent)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("10.255.255.255", 1))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


class Advertiser:
    def __init__(self, port: int, ip: str | None = None) -> None:
        self.ip = ip or lan_ip()
        host = socket.gethostname().split(".")[0]
        self.info = AsyncServiceInfo(
            SERVICE, f"{host}.{SERVICE}",
            addresses=[socket.inet_aton(self.ip)], port=port,
            properties={"v": "1"}, server=f"{host}-vibe.local.")
        self.zc: AsyncZeroconf | None = None

    async def start(self) -> None:
        self.zc = AsyncZeroconf(ip_version=IPVersion.V4Only)
        await self.zc.async_register_service(self.info, allow_name_change=True)

    async def stop(self) -> None:
        if self.zc:
            await self.zc.async_unregister_service(self.info)
            await self.zc.async_close()
