"""aiohttp server: /ws for the device, /hook for Claude Code http hooks (loopback only)."""
from __future__ import annotations

import asyncio
import hmac
import json
import logging
import os
import re
import socket

from aiohttp import WSMsgType, web

from . import crypto
from .config import Config, DeviceStore
from .gitstats import diff_stats
from .hub import DeviceConn, Hub
from .sdk_runner import SdkRunner
from .summarize import clip, tool_detail, tool_summary

log = logging.getLogger("vibe.server")

DEV_RE = re.compile(r"^[A-Za-z0-9_-]{1,32}$")
HEX_RE = re.compile(r"^[0-9a-f]+$")
LOOPBACK = {"127.0.0.1", "::1", "::ffff:127.0.0.1"}


def _hex(v, n: int) -> str | None:
    return v if isinstance(v, str) and len(v) == n and HEX_RE.match(v) else None


class Bridge:
    def __init__(self, cfg: Config, pair_on_start: bool) -> None:
        self.cfg = cfg
        self.devices = DeviceStore()
        self.hub = Hub()
        self.sdk = SdkRunner(cfg, self.hub)
        self.pairing = crypto.PairingWindow(self._announce_code)
        if pair_on_start or not self.devices.devices:
            self.pairing.open()

    @staticmethod
    def _announce_code(code: str) -> None:
        bar = "=" * 44
        print(f"\n{bar}\n  PAIRING CODE:  {code[:3]} {code[3:]}\n  Enter it on the device. Valid 10 min.\n{bar}\n",
              flush=True)

    def conf_msg(self) -> dict:
        return {"t": "conf", "bridge": socket.gethostname(),
                "macros": [{"id": m["id"], "l": clip(m["l"], 22)} for m in self.cfg.macros][:12],
                "projects": [clip(p["name"], 22) for p in self.cfg.projects][:16],
                "proj": self.sdk.proj_idx, "sess": self.sdk.session_id or ""}

    # ------------------------------------------------------------------ device socket
    async def ws_handler(self, request: web.Request) -> web.WebSocketResponse:
        ws = web.WebSocketResponse(heartbeat=20, max_msg_size=8192)
        await ws.prepare(request)
        peer = request.remote
        try:
            conn = await asyncio.wait_for(self._handshake(ws), 60)
        except (asyncio.TimeoutError, ValueError, KeyError, json.JSONDecodeError) as e:
            log.warning("handshake from %s failed: %s", peer, e)
            await ws.close()
            return ws
        if conn is None:
            await ws.close()
            return ws
        log.info("device %s connected from %s", conn.dev, peer)
        print(f"[+] device {conn.dev} connected ({peer})", flush=True)
        await self.hub.add(conn, self.conf_msg())
        try:
            async for m in ws:
                if m.type != WSMsgType.TEXT:
                    continue
                try:
                    msg = conn.channel.open(m.data)
                except (crypto.FrameError, json.JSONDecodeError) as e:
                    log.warning("dropping %s: %s", conn.dev, e)
                    break  # any tampering -> hang up; the device reconnects and re-auths
                await self._on_device_msg(conn, msg)
        finally:
            self.hub.remove(conn)
            print(f"[-] device {conn.dev} disconnected", flush=True)
        return ws

    async def _recv_json(self, ws) -> dict:
        m = await ws.receive()
        if m.type != WSMsgType.TEXT:
            raise ValueError("expected text frame")
        return json.loads(m.data)

    async def _handshake(self, ws) -> DeviceConn | None:
        nonce = crypto.rand_hex(16)
        pkey = crypto.PairingKey() if self.pairing.is_open else None
        hello = {"t": "hello", "v": 1, "bridge": socket.gethostname(), "nonce": nonce}
        if pkey:
            hello["pub"] = pkey.pub_hex
        await ws.send_json(hello)

        msg = await self._recv_json(ws)
        if msg.get("t") == "pair":
            dev, pub, proof = msg.get("dev"), _hex(msg.get("pub"), 64), _hex(msg.get("proof"), 64)
            if not (pkey and self.pairing.is_open and dev and DEV_RE.match(dev) and pub and proof):
                await ws.send_json({"t": "auth_fail", "why": "pairing_closed"})
                return None
            shared = pkey.shared(pub)
            code = self.pairing.code
            if not hmac.compare_digest(crypto.pair_proof(shared, code, dev).hex(), proof):
                self.pairing.record_fail()
                print(f"[!] wrong pairing code from {dev}", flush=True)
                await ws.send_json({"t": "auth_fail", "why": "bad_code"})
                return None
            self.devices.add(dev, crypto.pair_token(shared, code))
            self.pairing.close()
            print(f"[*] paired device {dev}", flush=True)
            await ws.send_json({"t": "paired"})
            msg = await self._recv_json(ws)

        if msg.get("t") != "auth":
            return None
        dev, cnonce, mac = msg.get("dev"), _hex(msg.get("cnonce"), 32), _hex(msg.get("mac"), 64)
        token = self.devices.token(dev) if isinstance(dev, str) else None
        if not token:
            await ws.send_json({"t": "auth_fail", "why": "unknown_device"})
            return None
        if not (cnonce and mac and hmac.compare_digest(crypto.auth_mac(token, nonce, cnonce, dev).hex(), mac)):
            await ws.send_json({"t": "auth_fail", "why": "bad_mac"})
            return None
        conn = DeviceConn(ws, dev, crypto.SignedChannel(crypto.session_key(token, nonce, cnonce)))
        await conn.send({"t": "auth_ok", "bridge": socket.gethostname()})
        return conn

    async def _on_device_msg(self, conn: DeviceConn, msg: dict) -> None:
        t = msg.get("t")
        if t == "decide":
            self.hub.decide(str(msg.get("id")), str(msg.get("d")), conn.dev)
        elif t == "prompt":
            txt = str(msg.get("txt", "")).strip()[:2000]
            if txt:
                await self.sdk.prompt(txt)
        elif t == "macro":
            m = next((m for m in self.cfg.macros if m["id"] == msg.get("id")), None)
            if m:
                await self.sdk.prompt(m["prompt"])
        elif t == "stop":
            await self.sdk.interrupt()
        elif t == "project":
            i = msg.get("i")
            if isinstance(i, int):
                await self.sdk.select_project(i)
                await self.hub.broadcast(self.conf_msg())
        elif t == "sess_list":
            items = await asyncio.to_thread(self.sdk.sessions)
            await conn.send({"t": "sessions", "items": items})
        elif t == "sess":
            sid = str(msg.get("id", "new"))
            await self.sdk.select_session(sid)
            await self.hub.broadcast(self.conf_msg())

    # ------------------------------------------------------------------ Claude Code hooks
    async def hook_handler(self, request: web.Request) -> web.Response:
        if request.remote not in LOOPBACK:
            return web.Response(status=403)
        try:
            ev = await request.json()
        except json.JSONDecodeError:
            return web.json_response({})
        # Hooks also fire inside our own Agent SDK session; that one reports through the SDK stream.
        if request.headers.get("X-Vibe-Origin") == "sdk" or ev.get("session_id") in self.sdk.known_session_ids:
            return web.json_response({})
        out = await self._on_hook(ev)
        return web.json_response(out or {})

    async def _on_hook(self, ev: dict) -> dict | None:
        name = ev.get("hook_event_name")
        cwd = ev.get("cwd") or ""
        proj = os.path.basename(cwd.rstrip("/")) or "?"
        tool, inp = ev.get("tool_name", ""), ev.get("tool_input") or {}
        h = self.hub
        if name == "SessionStart":
            await h.log("info", f"[{proj}] session {ev.get('source', 'start')}")
            await h.set_state("idle", "Session started", "term", proj)
        elif name == "UserPromptSubmit":
            await h.log("user", f"> {ev.get('prompt', '')}")
            await h.set_state("work", "Thinking...", "term", proj)
        elif name == "PreToolUse":
            s = tool_summary(tool, inp, cwd)
            await h.log("tool", s)
            await h.set_state("work", s, "term", proj)
        elif name == "PostToolUseFailure":
            if not ev.get("is_interrupt"):
                await h.log("err", f"{tool} failed: {ev.get('error', '')}")
        elif name == "PermissionRequest":
            return await self._permission(ev, proj, cwd, tool, inp)
        elif name == "Notification":
            if ev.get("notification_type") == "idle_prompt":
                await h.set_state("wait", "Waiting for you", "term", proj)
        elif name == "Stop":
            last = ev.get("last_assistant_message")
            if isinstance(last, str) and last.strip():
                await h.log("text", last)
            await h.set_state("done", "Done", "term", proj)
            await h.set_stats(await diff_stats(cwd))
        elif name == "StopFailure":
            await h.set_state("err", "API error", "term", proj)
            await h.log("err", f"Turn failed: {ev.get('error', '')}")
        elif name == "SessionEnd":
            await h.log("info", f"[{proj}] session ended")
            await h.set_state("idle", "Session ended", "term", proj)
        return None

    async def _permission(self, ev, proj, cwd, tool, inp) -> dict | None:
        if not self.hub.has_device:
            return None  # normal terminal dialog
        await self.hub.set_state("wait", f"Approve {tool}?", "term", proj)
        d = await self.hub.ask(tool, tool_summary(tool, inp, cwd), tool_detail(tool, inp, cwd),
                               "term", proj, self.cfg.approval_timeout_s)
        if d == "allow":
            await self.hub.set_state("work", tool_summary(tool, inp, cwd), "term", proj)
            return {"hookSpecificOutput": {"hookEventName": "PermissionRequest",
                                           "decision": {"behavior": "allow"}}}
        if d == "deny":
            await self.hub.log("err", f"Denied: {tool}")
            return {"hookSpecificOutput": {"hookEventName": "PermissionRequest",
                                           "decision": {"behavior": "deny",
                                                        "message": "The user denied this from the remote device."}}}
        await self.hub.set_state("wait", "Answer in terminal", "term", proj)
        return None  # 'pc' / timeout -> fall through to the terminal dialog

    # ------------------------------------------------------------------ app
    def app(self) -> web.Application:
        app = web.Application()
        app.router.add_get("/ws", self.ws_handler)
        app.router.add_post("/hook", self.hook_handler)
        app.router.add_get("/", lambda r: web.Response(text="vibe-bridge ok\n"))
        return app
