# Vibe Remote: Claude Code on a Cheap Yellow Display

A pocket remote for Claude Code on the ESP32-2432S028 ("CYD"). Use it to approve or deny tool calls, watch what
Claude is doing, and send prompts or macros, all over WiFi.

```
[CYD: LVGL touch UI] ⇄ signed WebSocket (LAN) ⇄ [bridge: Python on your PC] ⇄ Claude Code
                                                     │ Level 1: http hooks from your normal terminal session
                                                     │ Level 2: its own Agent SDK session, driven from the board
```

* **Level 1 (pager + approvals):** your normal `claude` terminal session sends hook events to the bridge.
  The board shows what Claude is doing, beeps and blinks yellow when it needs permission, and you tap
  **Allow / Deny / PC** ("PC" sends the question back to the terminal dialog).
* **Level 2 (full remote):** the bridge runs Claude through the Agent SDK in a configured project.
  From the board you can send macros ("Run tests & fix", "Commit", …), type short prompts, stop a turn,
  switch projects and resume sessions.

## Layout

| Path | What |
|---|---|
| `firmware/` | ESP-IDF 6.1 project (LVGL 9, esp_lvgl_port, ILI9341, own XPT2046 driver, websocket client, mDNS, PSA crypto) |
| `bridge/` | Python bridge: aiohttp server, hooks, Agent SDK runner, pairing, mDNS (zeroconf) |
| `bridge/tools/fake_device.py` | A terminal stand-in for the board, for bridge development |
| `PROTOCOL.md` | Wire protocol and security design |

## 1. Flash the board

```bash
source ~/.espressif/tools/activate_idf_v6.1.sh
cd firmware && idf.py -p /dev/ttyUSB0 flash monitor
```

On first boot the board walks you through:

1. **Touch calibration:** tap three crosses. A fingernail or stylus works best on the resistive panel.
   To calibrate again later, use ⚙ → Calibrate, or hold **BOOT** for 2 s while the app is running.
   Holding BOOT during reset starts the ROM download mode instead.
2. **WiFi:** pick a 2.4 GHz network. Personal networks ask for a password. Networks that need a login are marked
   `[login]` (WPA2/WPA3-Enterprise, PEAP/TTLS + MSCHAPv2, e.g. eduroam or a company network). They ask for a
   username, a password and an optional *server domain*. When the domain is set, the board checks the RADIUS
   server certificate against the built-in CA bundle and that name. When it is empty, the board skips the check.
3. **Pairing:** type the 6-digit code that the bridge prints (next step).

**Board variant:** `idf.py menuconfig` → *Vibe Remote* → *Board variant*. The default is the "2USB" board
(micro-USB + USB-C, ST7789, inverted colours). Pick "original" for the micro-USB-only ILI9341 board. With the wrong
choice the screen shows noise. If the picture is upside down, use ⚙ → Rotate 180. If it is mirrored, or red and
blue are swapped, toggle *mirror X* or *BGR* in the same menu.

## 2. Run the bridge

```bash
cd bridge
python -m venv .venv && .venv/bin/pip install -e .
.venv/bin/vibe-bridge add-project ~/code/my-project      # projects selectable on the board (Level 2)
.venv/bin/vibe-bridge run                                # prints the pairing code on first run
```

* Config: `~/.config/vibe-bridge/config.json` (port, approval timeout, projects, macro prompts, SDK model/permission mode).
* Paired devices: `~/.config/vibe-bridge/devices.json` (mode 600). Use `vibe-bridge devices` / `vibe-bridge unpair cyd-xxxx`.
* To pair another board later, run `vibe-bridge run --pair`.
* The board finds the bridge through mDNS (`_vibebridge._tcp`). If your network blocks multicast,
  set the IP by hand: ⚙ → Bridge IP.
* The firewall must allow TCP 8765 from the LAN, plus UDP 5353 for mDNS.

## 3. Level 1: hook up your terminal Claude Code

```bash
.venv/bin/vibe-bridge install-hooks            # ~/.claude/settings.json (all projects), a .bak is written
# or: .venv/bin/vibe-bridge install-hooks --project ~/code/my-project   (.claude/settings.local.json)
```

This adds `http` hooks for `SessionStart`, `UserPromptSubmit`, `PreToolUse`, `PostToolUseFailure`,
`PermissionRequest`, `Notification`, `Stop`, `StopFailure` and `SessionEnd`. They post to `http://127.0.0.1:8765/hook`.

* `PermissionRequest` waits for the board (up to `approval_timeout_s`, default 180 s). On timeout, on **PC**,
  or when no board is connected, Claude Code shows its normal terminal dialog.
* When the bridge isn't running, the hooks fail open and Claude Code works as usual. It may print a short
  "hook failed" notice. Run `vibe-bridge uninstall-hooks` to remove them.

## Security

* The bridge holds your Claude login. The board never sees any credentials.
* **Pairing:** an X25519 key exchange is confirmed by the 6-digit code shown in the PC terminal. The token is derived on
  both sides and never sent over the network. Five wrong codes generate a new code.
* **Every session:** mutual challenge-response, then every frame carries an HMAC-SHA256 signature and a sequence
  number, so a device on the LAN can't inject, replay or alter approvals. A bad frame drops the connection.
* The hook endpoint only accepts loopback. There is no "approve all": each request shows the actual command or diff,
  and the buttons arm 0.8 s after the dialog appears, so a stray tap can't approve.
* Not encrypted: someone sniffing the LAN can read the feed text, but can't act on it. See `PROTOCOL.md`.

## Troubleshooting

* `idf.py monitor` shows `crypto self-test PASS` at boot, then the WiFi, mDNS and websocket progress.
* `bridge/tools/fake_device.py` exercises the bridge without the board.
* If the bridge says "unknown_device" (for example after its config was wiped), the board drops its token and asks for a new code.
