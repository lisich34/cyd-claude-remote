"""Turn Claude tool calls and text into short ASCII lines that fit a 320x240 screen."""
from __future__ import annotations

import json
import os
import unicodedata

_REPL = {
    "‘": "'", "’": "'", "“": '"', "”": '"', "–": "-", "—": "-",
    "…": "...", "→": "->", "←": "<-", "•": "*", " ": " ", "✓": "v",
    "✔": "v", "✅": "[ok]", "❌": "[x]", "⚠": "!", "×": "x", "−": "-",
}


def ascii_only(s: str) -> str:
    out = []
    for ch in s:
        if ch in _REPL:
            out.append(_REPL[ch])
        elif ch == "\t":
            out.append("  ")
        elif ch == "\n" or 32 <= ord(ch) < 127:
            out.append(ch)
        else:
            dec = unicodedata.normalize("NFKD", ch).encode("ascii", "ignore").decode()
            out.append(dec if dec else "?")
    return "".join(out)


def clip(s: str, n: int, one_line: bool = True) -> str:
    s = ascii_only(s or "")
    if one_line:
        s = " ".join(s.split())
    return s if len(s) <= n else s[: n - 3] + "..."


def _rel(path: str, cwd: str | None) -> str:
    if not path:
        return "?"
    if cwd:
        try:
            r = os.path.relpath(path, cwd)
            if not r.startswith(".."):
                return r
        except ValueError:
            pass
    return path


def tool_summary(tool: str, inp: dict, cwd: str | None = None) -> str:
    """One line, e.g. 'Bash: npm test' / 'Edit src/main.c'."""
    inp = inp or {}
    if tool == "Bash":
        return clip(f"$ {inp.get('command', '')}", 110)
    if tool in ("Edit", "MultiEdit", "Write", "Read", "NotebookEdit"):
        verb = {"Read": "Reading", "Write": "Writing", "NotebookEdit": "Editing"}.get(tool, "Editing")
        return clip(f"{verb} {_rel(inp.get('file_path') or inp.get('notebook_path', ''), cwd)}", 110)
    if tool in ("Glob", "Grep"):
        return clip(f"{tool} {inp.get('pattern', '')}", 110)
    if tool == "WebFetch":
        return clip(f"Fetch {inp.get('url', '')}", 110)
    if tool == "WebSearch":
        return clip(f"Search: {inp.get('query', '')}", 110)
    if tool in ("Task", "Agent"):
        return clip(f"Agent: {inp.get('description', '')}", 110)
    if tool == "TodoWrite":
        return "Updating todo list"
    return clip(f"{tool} {json.dumps(inp, ensure_ascii=True)}", 110)


def tool_detail(tool: str, inp: dict, cwd: str | None = None) -> str:
    """Multi-line detail for the approval dialog. Shows the actual command or change."""
    inp = inp or {}
    if tool == "Bash":
        d = inp.get("command", "")
        if inp.get("description"):
            d += f"\n\n# {inp['description']}"
        return clip(d, 700, one_line=False)
    if tool == "Edit":
        old = (inp.get("old_string") or "")[:250]
        new = (inp.get("new_string") or "")[:250]
        return clip(f"{_rel(inp.get('file_path', ''), cwd)}\n- {old}\n+ {new}", 700, one_line=False)
    if tool == "MultiEdit":
        n = len(inp.get("edits") or [])
        return clip(f"{_rel(inp.get('file_path', ''), cwd)}\n{n} edit(s)", 700, one_line=False)
    if tool == "Write":
        content = inp.get("content") or ""
        lines = content.count("\n") + 1
        return clip(f"{_rel(inp.get('file_path', ''), cwd)} ({lines} lines)\n{content[:400]}", 700, one_line=False)
    if tool == "WebFetch":
        return clip(f"{inp.get('url', '')}\n{inp.get('prompt', '')}", 700, one_line=False)
    return clip(json.dumps(inp, indent=1, ensure_ascii=True), 700, one_line=False)
