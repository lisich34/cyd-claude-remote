"""Pairing (X25519 + 6-digit code), challenge-response auth and per-frame HMAC signing.

See PROTOCOL.md. Every construction here must match firmware/main/proto.c byte for byte.
"""
from __future__ import annotations

import hashlib
import hmac
import json
import secrets
import time

from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives import serialization


def hm(key: bytes, msg: str | bytes) -> bytes:
    if isinstance(msg, str):
        msg = msg.encode()
    return hmac.new(key, msg, hashlib.sha256).digest()


def rand_hex(nbytes: int = 16) -> str:
    return secrets.token_hex(nbytes)


class PairingWindow:
    """A 6-digit code that lets one new device pair. Regenerated after too many bad attempts."""

    MAX_FAILS = 5
    LIFETIME_S = 600

    def __init__(self, on_new_code) -> None:
        self._on_new_code = on_new_code
        self.code: str | None = None
        self.expires = 0.0
        self.fails = 0

    def open(self) -> None:
        self.code = f"{secrets.randbelow(1_000_000):06d}"
        self.expires = time.monotonic() + self.LIFETIME_S
        self.fails = 0
        self._on_new_code(self.code)

    def close(self) -> None:
        self.code = None

    @property
    def is_open(self) -> bool:
        if self.code and time.monotonic() > self.expires:
            self.code = None
        return self.code is not None

    def record_fail(self) -> None:
        self.fails += 1
        if self.fails >= self.MAX_FAILS:
            self.open()  # new code; brute force has to start over


class PairingKey:
    def __init__(self) -> None:
        self._priv = X25519PrivateKey.generate()
        self.pub_hex = self._priv.public_key().public_bytes(
            serialization.Encoding.Raw, serialization.PublicFormat.Raw).hex()

    def shared(self, peer_pub_hex: str) -> bytes:
        return self._priv.exchange(X25519PublicKey.from_public_bytes(bytes.fromhex(peer_pub_hex)))


def pair_proof(shared: bytes, code: str, dev: str) -> bytes:
    return hm(shared, f"pair|{code}|{dev}")


def pair_token(shared: bytes, code: str) -> bytes:
    return hm(shared, f"token|{code}")


def auth_mac(token: bytes, nonce: str, cnonce: str, dev: str) -> bytes:
    return hm(token, f"auth|{nonce}|{cnonce}|{dev}")


def session_key(token: bytes, nonce: str, cnonce: str) -> bytes:
    return hm(token, f"sess|{nonce}|{cnonce}")


class FrameError(Exception):
    pass


class SignedChannel:
    """Signs outgoing frames ('B') and verifies incoming ones ('D') with strictly increasing seq."""

    def __init__(self, key: bytes) -> None:
        self.key = key
        self.tx_seq = 0
        self.rx_seq = 0

    def seal(self, msg: dict) -> str:
        self.tx_seq += 1
        body = json.dumps({**msg, "s": self.tx_seq}, separators=(",", ":"), ensure_ascii=True)
        sig = hm(self.key, b"B" + body.encode()).hex()
        return f"{sig}.{body}"

    def open(self, frame: str) -> dict:
        if len(frame) < 66 or frame[64] != ".":
            raise FrameError("malformed frame")
        sig, body = frame[:64], frame[65:]
        want = hm(self.key, b"D" + body.encode()).hex()
        if not hmac.compare_digest(sig, want):
            raise FrameError("bad signature")
        msg = json.loads(body)
        seq = msg.get("s")
        if not isinstance(seq, int) or seq <= self.rx_seq:
            raise FrameError("replayed or reordered frame")
        self.rx_seq = seq
        return msg
