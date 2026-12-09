"""'+42 -7 in 3 files' style summary of uncommitted changes."""
from __future__ import annotations

import asyncio


async def _git(cwd: str, *args: str) -> str | None:
    try:
        proc = await asyncio.create_subprocess_exec(
            "git", *args, cwd=cwd,
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL)
        out, _ = await asyncio.wait_for(proc.communicate(), 10)
    except (OSError, asyncio.TimeoutError):
        return None
    return out.decode(errors="replace") if proc.returncode == 0 else None


async def diff_stats(cwd: str | None) -> dict:
    files = add = dele = 0
    if not cwd:
        return {"files": 0, "add": 0, "del": 0}
    numstat = await _git(cwd, "diff", "--numstat", "HEAD")
    if numstat is None:  # not a repo, or no commits yet
        numstat = await _git(cwd, "diff", "--numstat") or ""
    for line in numstat.splitlines():
        parts = line.split("\t")
        if len(parts) >= 3:
            files += 1
            add += int(parts[0]) if parts[0].isdigit() else 0
            dele += int(parts[1]) if parts[1].isdigit() else 0
    untracked = await _git(cwd, "ls-files", "--others", "--exclude-standard") or ""
    files += len([u for u in untracked.splitlines() if u])
    return {"files": files, "add": add, "del": dele}
