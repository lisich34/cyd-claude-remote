"""Connected devices, pending approval requests, and the state that gets replayed to new devices."""
from __future__ import annotations

import asyncio
import logging
import secrets
from collections import deque
from dataclasses import dataclass, field

from aiohttp import web

from .crypto import SignedChannel
from .summarize import clip

log = logging.getLogger("vibe.hub")


class DeviceConn:
    def __init__(self, ws: web.WebSocketResponse, dev: str, channel: SignedChannel) -> None:
        self.ws = ws
        self.dev = dev
        self.channel = channel
        self._lock = asyncio.Lock()

    async def send(self, msg: dict) -> None:
        async with self._lock:  # seal+send atomically so seq order matches wire order
            if self.ws.closed:
                return
            await self.ws.send_str(self.channel.seal(msg))


@dataclass
class Ask:
    id: str
    msg: dict
    future: asyncio.Future = field(repr=False)


class Hub:
    def __init__(self) -> None:
        self.conns: set[DeviceConn] = set()
        self.asks: dict[str, Ask] = {}
        self.feed: deque[dict] = deque(maxlen=40)
        self.state: dict = {"t": "state", "st": "idle", "txt": "Ready", "src": "", "proj": ""}
        self.stats: dict | None = None

    @property
    def has_device(self) -> bool:
        return bool(self.conns)

    async def broadcast(self, msg: dict) -> None:
        dead = []
        for c in list(self.conns):
            try:
                await c.send(msg)
            except Exception as e:  # noqa: BLE001
                log.warning("send to %s failed: %s", c.dev, e)
                dead.append(c)
        for c in dead:
            self.conns.discard(c)

    async def add(self, conn: DeviceConn, conf: dict) -> None:
        self.conns.add(conn)
        await conn.send(conf)
        await conn.send(self.state)
        for item in self.feed:
            await conn.send(item)
        if self.stats:
            await conn.send(self.stats)
        for a in self.asks.values():
            await conn.send(a.msg)

    def remove(self, conn: DeviceConn) -> None:
        self.conns.discard(conn)

    # ---- outgoing helpers -------------------------------------------------
    async def set_state(self, st: str, txt: str, src: str = "", proj: str = "") -> None:
        self.state = {"t": "state", "st": st, "txt": clip(txt, 60), "src": src, "proj": clip(proj, 24)}
        await self.broadcast(self.state)

    async def log(self, kind: str, txt: str) -> None:
        item = {"t": "log", "k": kind, "txt": clip(txt, 160)}
        self.feed.append(item)
        await self.broadcast(item)

    async def set_stats(self, stats: dict) -> None:
        self.stats = {"t": "stats", **stats}
        await self.broadcast(self.stats)

    # ---- approvals ------------------------------------------------------------
    async def ask(self, tool: str, summary: str, detail: str, src: str, proj: str,
                  timeout: float) -> str:
        """Returns 'allow' | 'deny' | 'pc' | 'timeout' | 'nodevice'."""
        if not self.has_device:
            return "nodevice"
        aid = secrets.token_hex(4)
        msg = {"t": "ask", "id": aid, "tool": clip(tool, 24), "sum": clip(summary, 110),
               "det": detail, "src": src, "proj": clip(proj, 24)}
        fut: asyncio.Future = asyncio.get_running_loop().create_future()
        self.asks[aid] = Ask(aid, msg, fut)
        await self.broadcast(msg)
        try:
            result = await asyncio.wait_for(asyncio.shield(fut), timeout)
            why = "answered"
        except asyncio.TimeoutError:
            result, why = "timeout", "timeout"
        except asyncio.CancelledError:
            result, why = "deny", "cancelled"
            self.asks.pop(aid, None)
            await self.broadcast({"t": "ask_end", "id": aid, "why": why})
            raise
        self.asks.pop(aid, None)
        await self.broadcast({"t": "ask_end", "id": aid, "why": why})
        return result

    def decide(self, aid: str, decision: str, dev: str) -> None:
        a = self.asks.get(aid)
        if not a or a.future.done():
            return
        if decision not in ("allow", "deny", "pc"):
            decision = "deny"
        if decision == "pc" and a.msg.get("src") != "term":
            decision = "deny"  # SDK asks have no terminal to fall back to
        log.info("device %s: %s -> %s", dev, a.msg.get("sum"), decision)
        a.future.set_result(decision)

    async def cancel_all(self, src: str) -> None:
        for a in list(self.asks.values()):
            if a.msg.get("src") == src and not a.future.done():
                a.future.set_result("deny")
