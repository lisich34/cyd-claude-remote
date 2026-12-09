"""vibe-bridge: connect a CYD remote to Claude Code.

  python -m vibe_bridge run [--pair]            start the bridge
  python -m vibe_bridge add-project DIR         make DIR selectable on the device (Level 2)
  python -m vibe_bridge install-hooks [--user | --project DIR]
  python -m vibe_bridge uninstall-hooks [--user | --project DIR]
  python -m vibe_bridge devices | unpair DEV
"""
from __future__ import annotations

import argparse
import asyncio
import json
import logging
import sys
from pathlib import Path

from .config import CONFIG_FILE, Config, DeviceStore

HOOK_EVENTS = {  # event -> timeout (s)
    "SessionStart": 5, "UserPromptSubmit": 5, "PreToolUse": 5, "PostToolUseFailure": 5,
    "PermissionRequest": 600, "Notification": 5, "Stop": 10, "StopFailure": 5, "SessionEnd": 2,
}


def _settings_path(args) -> Path:
    if args.project:
        return Path(args.project).expanduser().resolve() / ".claude" / "settings.local.json"
    return Path.home() / ".claude" / "settings.json"


def _is_ours(group: dict, url: str) -> bool:
    return any(h.get("type") == "http" and h.get("url") == url for h in group.get("hooks", []))


def cmd_install_hooks(args, cfg: Config, remove: bool = False) -> None:
    path = _settings_path(args)
    url = f"http://127.0.0.1:{cfg.port}/hook"
    settings = json.loads(path.read_text()) if path.exists() else {}
    hooks = settings.setdefault("hooks", {})
    for ev, timeout in HOOK_EVENTS.items():
        groups = [g for g in hooks.get(ev, []) if not _is_ours(g, url)]
        if not remove:
            groups.append({"hooks": [{
                "type": "http", "url": url, "timeout": timeout,
                "headers": {"X-Vibe-Origin": "$VIBE_ORIGIN"}, "allowedEnvVars": ["VIBE_ORIGIN"],
            }]})
        if groups:
            hooks[ev] = groups
        else:
            hooks.pop(ev, None)
    if not hooks:
        settings.pop("hooks")
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists():
        backup = path.with_suffix(path.suffix + ".bak")
        backup.write_text(path.read_text())
        print(f"backup: {backup}")
    path.write_text(json.dumps(settings, indent=2) + "\n")
    print(f"{'removed' if remove else 'installed'} vibe-bridge hooks in {path}")


async def run_bridge(args, cfg: Config) -> None:
    from aiohttp import web

    from .mdns import Advertiser
    from .server import Bridge

    if not cfg.projects:
        i = cfg.add_project(Path.cwd())
        print(f"no projects configured: added {cfg.projects[i]['path']}")
    bridge = Bridge(cfg, pair_on_start=args.pair)
    bridge.sdk.start()
    runner = web.AppRunner(bridge.app(), shutdown_timeout=2.0)
    await runner.setup()
    await web.TCPSite(runner, "0.0.0.0", cfg.port).start()
    adv = Advertiser(cfg.port, args.ip)
    try:
        await adv.start()
        mdns_note = "mDNS: _vibebridge._tcp"
    except Exception as e:  # noqa: BLE001
        mdns_note = f"mDNS failed ({e}); enter the IP on the device"
    print(f"vibe-bridge on ws://{adv.ip}:{cfg.port}/ws  ({mdns_note})")
    print(f"config: {CONFIG_FILE}")
    print("projects: " + ", ".join(p["name"] for p in cfg.projects))
    try:
        await asyncio.Event().wait()
    finally:
        print("shutting down...", flush=True)
        for conn in list(bridge.hub.conns):  # tell the board right away; it will reconnect later
            await conn.ws.close()
        await bridge.sdk.shutdown()
        await adv.stop()
        await runner.cleanup()


def main() -> None:
    ap = argparse.ArgumentParser(prog="vibe-bridge")
    ap.add_argument("-v", "--verbose", action="store_true")
    sub = ap.add_subparsers(dest="cmd")
    r = sub.add_parser("run")
    r.add_argument("--pair", action="store_true", help="open pairing even if devices are already paired")
    r.add_argument("--ip", help="LAN IP to advertise over mDNS (auto-detected by default)")
    a = sub.add_parser("add-project")
    a.add_argument("dir")
    a.add_argument("--name")
    for name in ("install-hooks", "uninstall-hooks"):
        h = sub.add_parser(name)
        g = h.add_mutually_exclusive_group()
        g.add_argument("--user", action="store_true", help="~/.claude/settings.json (default)")
        g.add_argument("--project", metavar="DIR", help="DIR/.claude/settings.local.json")
    sub.add_parser("devices")
    u = sub.add_parser("unpair")
    u.add_argument("dev")
    args = ap.parse_args()

    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO,
                        format="%(asctime)s %(name)s %(levelname)s %(message)s", datefmt="%H:%M:%S")
    cfg = Config.load()
    if args.cmd in (None, "run"):
        if args.cmd is None:
            args = ap.parse_args(["run", *sys.argv[1:]])
        try:
            asyncio.run(run_bridge(args, cfg))
        except KeyboardInterrupt:
            pass
    elif args.cmd == "add-project":
        i = cfg.add_project(args.dir, args.name)
        print(f"project {i}: {cfg.projects[i]}")
    elif args.cmd == "install-hooks":
        cmd_install_hooks(args, cfg)
    elif args.cmd == "uninstall-hooks":
        cmd_install_hooks(args, cfg, remove=True)
    elif args.cmd == "devices":
        for dev, d in DeviceStore().devices.items():
            print(dev, d.get("paired_at"))
    elif args.cmd == "unpair":
        print("removed" if DeviceStore().remove(args.dev) else "no such device")


if __name__ == "__main__":
    main()
