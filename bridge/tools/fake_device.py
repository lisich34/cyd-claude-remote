"""A terminal stand-in for the CYD: pairs, authenticates and answers asks. Useful for bridge development.

  python tools/fake_device.py --pair 123456      # first time
  python tools/fake_device.py                    # afterwards (token in ~/.config/vibe-bridge/fake_device.json)
  python tools/fake_device.py --auto allow       # auto-answer every ask
"""
from __future__ import annotations

import argparse
import asyncio
import json
import os
import sys
from pathlib import Path

import aiohttp

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from vibe_bridge import crypto  # noqa: E402
from vibe_bridge.config import CONFIG_DIR  # noqa: E402

STATE = CONFIG_DIR / "fake_device.json"


class Channel(crypto.SignedChannel):
    """Device side: signs with 'D', verifies 'B'."""

    def seal(self, msg):
        self.tx_seq += 1
        body = json.dumps({**msg, "s": self.tx_seq}, separators=(",", ":"))
        return crypto.hm(self.key, b"D" + body.encode()).hex() + "." + body

    def open(self, frame):
        sig, body = frame[:64], frame[65:]
        if crypto.hm(self.key, b"B" + body.encode()).hex() != sig:
            raise crypto.FrameError("bad bridge signature")
        msg = json.loads(body)
        if msg["s"] <= self.rx_seq:
            raise crypto.FrameError("replay")
        self.rx_seq = msg["s"]
        return msg


async def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default="ws://127.0.0.1:8765/ws")
    ap.add_argument("--dev", default="fake-dev")
    ap.add_argument("--pair", metavar="CODE")
    ap.add_argument("--auto", choices=["allow", "deny", "pc"])
    ap.add_argument("--send", action="append", default=[], help="JSON message to send after auth")
    ap.add_argument("--exit-after", type=float, default=0)
    args = ap.parse_args()

    async with aiohttp.ClientSession() as s, s.ws_connect(args.url) as ws:
        hello = await ws.receive_json()
        token = None
        if args.pair:
            from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
            from cryptography.hazmat.primitives import serialization
            if "pub" not in hello:
                sys.exit("bridge is not in pairing mode")
            priv = X25519PrivateKey.generate()
            pub = priv.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
            shared = priv.exchange(X25519PublicKey.from_public_bytes(bytes.fromhex(hello["pub"])))
            await ws.send_json({"t": "pair", "dev": args.dev, "pub": pub.hex(),
                                "proof": crypto.pair_proof(shared, args.pair, args.dev).hex()})
            r = await ws.receive_json()
            if r.get("t") != "paired":
                sys.exit(f"pairing failed: {r}")
            token = crypto.pair_token(shared, args.pair)
            STATE.write_text(json.dumps({"dev": args.dev, "token": token.hex()}))
            os.chmod(STATE, 0o600)
            print("paired")
        else:
            token = bytes.fromhex(json.loads(STATE.read_text())["token"])
        cnonce = crypto.rand_hex(16)
        await ws.send_json({"t": "auth", "dev": args.dev, "cnonce": cnonce,
                            "mac": crypto.auth_mac(token, hello["nonce"], cnonce, args.dev).hex()})
        ch = Channel(crypto.session_key(token, hello["nonce"], cnonce))
        first = await ws.receive()
        if not first.data.startswith("{") or True:
            try:
                msg = ch.open(first.data)
            except Exception:
                sys.exit(f"auth failed: {first.data}")
        print("<", msg)
        for raw in args.send:
            await ws.send_str(ch.seal(json.loads(raw)))

        async def reader():
            async for m in ws:
                msg = ch.open(m.data)
                print("<", json.dumps(msg), flush=True)
                if msg["t"] == "ask" and args.auto:
                    await ws.send_str(ch.seal({"t": "decide", "id": msg["id"], "d": args.auto}))
                    print(">", "decide", args.auto, flush=True)

        if args.exit_after:
            try:
                await asyncio.wait_for(reader(), args.exit_after)
            except asyncio.TimeoutError:
                pass
        else:
            await reader()


if __name__ == "__main__":
    asyncio.run(main())
