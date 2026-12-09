"""Level 2: run Claude through the Agent SDK so the device can send prompts and approve tools."""
from __future__ import annotations

import asyncio
import logging
import time
from pathlib import Path

from claude_agent_sdk import (
    AssistantMessage,
    ClaudeAgentOptions,
    ClaudeSDKClient,
    PermissionResultAllow,
    PermissionResultDeny,
    ResultMessage,
    SystemMessage,
    TextBlock,
    ToolPermissionContext,
    ToolResultBlock,
    ToolUseBlock,
    UserMessage,
    list_sessions,
)

from .config import Config
from .gitstats import diff_stats
from .hub import Hub
from .summarize import clip, tool_detail, tool_summary

log = logging.getLogger("vibe.sdk")


def _ago(ms: int | None) -> str:
    if not ms:
        return ""
    s = max(0, int(time.time() - ms / 1000))
    for unit, n in (("d", 86400), ("h", 3600), ("m", 60)):
        if s >= n:
            return f"{s // n}{unit}"
    return f"{s}s"


class SdkRunner:
    def __init__(self, cfg: Config, hub: Hub) -> None:
        self.cfg = cfg
        self.hub = hub
        self.proj_idx = 0
        self.client: ClaudeSDKClient | None = None
        self.session_id: str | None = None
        self._next_resume: str | None = "last"   # "last" | session id | None (= new)
        self._queue: asyncio.Queue = asyncio.Queue()
        self._worker: asyncio.Task | None = None
        self._running = False
        self._last_cost = 0.0
        self.known_session_ids: set[str] = set()  # hooks from these sessions are ignored

    # ---- project / session selection -------------------------------------------
    @property
    def project(self) -> dict | None:
        if 0 <= self.proj_idx < len(self.cfg.projects):
            return self.cfg.projects[self.proj_idx]
        return None

    @property
    def busy(self) -> bool:
        return self._running or not self._queue.empty()

    def start(self) -> None:
        # All ClaudeSDKClient connect/query/disconnect calls happen in this one task:
        # the SDK uses anyio task groups that must be exited by the task that entered them.
        self._worker = asyncio.create_task(self._work())

    async def _work(self) -> None:
        while True:
            cmd, arg = await self._queue.get()
            if cmd in ("close", "exit"):
                await self._close()
                if cmd == "exit":
                    return
                continue
            self._running = True
            try:
                await self._run(arg)
            finally:
                self._running = False

    async def select_project(self, i: int) -> None:
        if self.busy:
            await self.hub.log("err", "Busy: stop the current turn first")
            return
        if not (0 <= i < len(self.cfg.projects)):
            return
        self.proj_idx = i
        self._queue.put_nowait(("close", None))
        self._next_resume = "last"
        await self.hub.log("info", f"Project: {self.project['name']}")
        await self.hub.set_state("idle", "Ready", "sdk", self.project["name"])

    async def select_session(self, sid: str) -> None:
        if self.busy:
            await self.hub.log("err", "Busy: stop the current turn first")
            return
        self._queue.put_nowait(("close", None))
        self._next_resume = None if sid == "new" else sid
        label = {"new": "New session", "last": "Continue last session"}.get(sid, f"Resume {sid[:8]}")
        await self.hub.log("info", label)

    def sessions(self, limit: int = 12) -> list[dict]:
        p = self.project
        if not p:
            return []
        try:
            infos = list_sessions(directory=p["path"], limit=limit)
        except Exception as e:  # noqa: BLE001
            log.warning("list_sessions failed: %s", e)
            return []
        return [{"id": s.session_id,
                 "title": clip(s.custom_title or s.summary or s.first_prompt or "(untitled)", 48),
                 "ago": _ago(s.last_modified)} for s in infos]

    # ---- running prompts -------------------------------------------------------------
    async def prompt(self, text: str) -> None:
        if not self.project:
            await self.hub.log("err", "No project configured (run: vibe-bridge add-project DIR)")
            return
        if self.busy:
            await self.hub.log("err", "Busy: wait or press Stop")
            return
        self._queue.put_nowait(("prompt", text))

    async def interrupt(self) -> None:
        await self.hub.cancel_all("sdk")
        if self.client and self._running:
            try:
                await self.client.interrupt()
                await self.hub.log("info", "Interrupted")
            except Exception as e:  # noqa: BLE001
                log.warning("interrupt failed: %s", e)

    async def _ensure_client(self) -> ClaudeSDKClient:
        if self.client:
            return self.client
        p = self.project
        opts = ClaudeAgentOptions(
            cwd=p["path"],
            can_use_tool=self._can_use_tool,
            permission_mode=self.cfg.sdk_permission_mode,
            model=self.cfg.sdk_model,
            setting_sources=["user", "project", "local"],
            system_prompt={"type": "preset", "preset": "claude_code",
                           "append": "The user is driving this session from a tiny 320x240 remote "
                                     "screen. Keep chat replies short (a few sentences)."},
            env={"VIBE_ORIGIN": "sdk"},  # our own hooks see this header and stay quiet
        )
        if self._next_resume == "last":
            opts.continue_conversation = True
        elif self._next_resume:
            opts.resume = self._next_resume
        client = ClaudeSDKClient(options=opts)
        await client.connect()
        self.client = client
        return client

    async def _close(self) -> None:
        if self.client:
            try:
                await self.client.disconnect()
            except Exception as e:  # noqa: BLE001
                log.debug("disconnect: %s", e)
            self.client = None

    async def _run(self, text: str) -> None:
        p = self.project
        proj = p["name"]
        t0 = time.monotonic()
        await self.hub.log("user", f"> {text}")
        await self.hub.set_state("work", "Thinking...", "sdk", proj)
        try:
            try:
                client = await self._ensure_client()
            except Exception as e:  # noqa: BLE001
                # e.g. "continue last" in a project with no sessions yet: start fresh
                if self._next_resume == "last":
                    log.info("continue failed (%s), starting new session", e)
                    self.client, self._next_resume = None, None
                    client = await self._ensure_client()
                else:
                    raise
            await client.query(text)
            async for msg in client.receive_response():
                await self._handle(msg, p)
        except Exception as e:  # noqa: BLE001
            log.exception("SDK turn failed")
            await self.hub.log("err", f"Error: {e}")
            await self.hub.set_state("err", clip(str(e), 50), "sdk", proj)
            await self._close()
            return
        stats = await diff_stats(p["path"])
        stats["secs"] = int(time.monotonic() - t0)
        if self.cfg.show_cost:
            stats["cost"] = round(self._last_cost, 3)
        await self.hub.set_stats(stats)

    async def _handle(self, msg, p: dict) -> None:
        proj, cwd = p["name"], p["path"]
        if isinstance(msg, SystemMessage):
            sid = msg.data.get("session_id")
            if msg.subtype == "init" and sid:
                self.session_id = sid
                self.known_session_ids.add(sid)
                self._next_resume = sid
        elif isinstance(msg, AssistantMessage):
            for b in msg.content:
                if isinstance(b, TextBlock) and b.text.strip():
                    await self.hub.log("text", b.text)
                elif isinstance(b, ToolUseBlock):
                    s = tool_summary(b.name, b.input, cwd)
                    await self.hub.log("tool", s)
                    await self.hub.set_state("work", s, "sdk", proj)
        elif isinstance(msg, UserMessage) and isinstance(msg.content, list):
            for b in msg.content:
                if isinstance(b, ToolResultBlock) and b.is_error:
                    content = b.content if isinstance(b.content, str) else str(b.content)
                    await self.hub.log("err", content)
        elif isinstance(msg, ResultMessage):
            if msg.session_id:
                self.session_id = msg.session_id
                self.known_session_ids.add(msg.session_id)
                self._next_resume = msg.session_id
            cost = msg.total_cost_usd or 0.0
            if msg.is_error:
                await self.hub.set_state("err", f"Ended: {msg.subtype}", "sdk", proj)
            else:
                await self.hub.set_state("done", "Done", "sdk", proj)
            extra = f", ${cost:.3f}" if self.cfg.show_cost else ""
            await self.hub.log("ok" if not msg.is_error else "err", f"Turn done: {msg.num_turns} steps{extra}")
            self._last_cost = cost

    async def _can_use_tool(self, tool: str, inp: dict, ctx: ToolPermissionContext):
        p = self.project or {"name": "", "path": None}
        await self.hub.set_state("wait", f"Approve {tool}?", "sdk", p["name"])
        d = await self.hub.ask(tool, tool_summary(tool, inp, p["path"]), tool_detail(tool, inp, p["path"]),
                               "sdk", p["name"], self.cfg.approval_timeout_s)
        if d == "allow":
            await self.hub.set_state("work", tool_summary(tool, inp, p["path"]), "sdk", p["name"])
            return PermissionResultAllow()
        reason = {"nodevice": "No remote device is connected to approve this.",
                  "timeout": "Approval timed out on the remote device."}.get(d, "The user denied this from the remote device.")
        await self.hub.log("err", f"Denied: {tool}")
        return PermissionResultDeny(message=reason)

    async def shutdown(self) -> None:
        """Stop the Claude subprocess from the worker task that owns it, with a hard deadline."""
        if not self._worker or self._worker.done():
            return
        if self._running and self.client:
            try:
                await asyncio.wait_for(self.client.interrupt(), 2)
            except Exception:  # noqa: BLE001
                pass
        await self.hub.cancel_all("sdk")
        self._queue.put_nowait(("exit", None))
        try:
            await asyncio.wait_for(asyncio.shield(self._worker), 5)
        except (asyncio.TimeoutError, asyncio.CancelledError, Exception):  # noqa: BLE001
            self._worker.cancel()
