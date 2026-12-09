"""Bridge configuration and paired-device storage (~/.config/vibe-bridge)."""
from __future__ import annotations

import json
import os
from dataclasses import dataclass, field
from pathlib import Path

CONFIG_DIR = Path(os.environ.get("VIBE_BRIDGE_HOME", Path.home() / ".config" / "vibe-bridge"))
CONFIG_FILE = CONFIG_DIR / "config.json"
DEVICES_FILE = CONFIG_DIR / "devices.json"

DEFAULT_MACROS = [
    {"id": "tests", "l": "Run tests & fix",
     "prompt": "Run the project's test suite. If anything fails, find the root cause and fix it, then run the tests again."},
    {"id": "commit", "l": "Commit",
     "prompt": "Review the uncommitted changes and create a git commit with a clear, conventional commit message. Do not push."},
    {"id": "explain", "l": "Explain last change",
     "prompt": "Explain the most recent change you made in 3-4 short sentences."},
    {"id": "continue", "l": "Continue",
     "prompt": "Continue."},
    {"id": "build", "l": "Build & fix",
     "prompt": "Build the project. If the build fails, fix the errors and build again."},
    {"id": "status", "l": "Status",
     "prompt": "Summarise the current state of the work in 2-3 sentences: what is done and what is left."},
]


@dataclass
class Config:
    port: int = 8765
    approval_timeout_s: int = 180
    projects: list[dict] = field(default_factory=list)   # [{"name": str, "path": str}]
    macros: list[dict] = field(default_factory=lambda: list(DEFAULT_MACROS))
    sdk_model: str | None = None
    sdk_permission_mode: str = "default"   # default | acceptEdits | plan
    # The SDK reports an API-equivalent $ cost per turn. With a Claude subscription nothing is billed per
    # token, so it is hidden by default; set true if the bridge runs on a pay-as-you-go API key.
    show_cost: bool = False

    @classmethod
    def load(cls) -> "Config":
        CONFIG_DIR.mkdir(parents=True, exist_ok=True)
        if CONFIG_FILE.exists():
            data = json.loads(CONFIG_FILE.read_text())
            known = {k: v for k, v in data.items() if k in cls.__dataclass_fields__}
            cfg = cls(**known)
        else:
            cfg = cls()
            cfg.save()
        return cfg

    def save(self) -> None:
        CONFIG_DIR.mkdir(parents=True, exist_ok=True)
        data = {k: getattr(self, k) for k in self.__dataclass_fields__}
        CONFIG_FILE.write_text(json.dumps(data, indent=2) + "\n")

    def add_project(self, path: str, name: str | None = None) -> int:
        path = str(Path(path).expanduser().resolve())
        for i, p in enumerate(self.projects):
            if p["path"] == path:
                return i
        self.projects.append({"name": name or Path(path).name, "path": path})
        self.save()
        return len(self.projects) - 1


class DeviceStore:
    """device id -> token (hex). File is chmod 600: the token is what authorizes approvals."""

    def __init__(self) -> None:
        self.devices: dict[str, dict] = {}
        if DEVICES_FILE.exists():
            self.devices = json.loads(DEVICES_FILE.read_text())

    def save(self) -> None:
        CONFIG_DIR.mkdir(parents=True, exist_ok=True)
        tmp = DEVICES_FILE.with_suffix(".tmp")
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w") as f:
            json.dump(self.devices, f, indent=2)
        os.replace(tmp, DEVICES_FILE)

    def token(self, dev: str) -> bytes | None:
        d = self.devices.get(dev)
        return bytes.fromhex(d["token"]) if d else None

    def add(self, dev: str, token: bytes) -> None:
        import time
        self.devices[dev] = {"token": token.hex(), "paired_at": int(time.time())}
        self.save()

    def remove(self, dev: str) -> bool:
        if self.devices.pop(dev, None) is not None:
            self.save()
            return True
        return False
