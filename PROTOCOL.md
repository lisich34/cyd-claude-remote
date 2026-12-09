# Vibe Remote protocol (v1)

Board (ESP32-2432S028 "CYD") ⇄ WebSocket `ws://<bridge>:8765/ws` ⇄ bridge (Python, on the PC).
The bridge is found through mDNS, service `_vibebridge._tcp`.

All frames are UTF-8 text. Text shown on the device is ASCII only, because the bridge sanitizes it.

## 1. Handshake (unsigned JSON)

```
bridge → {"t":"hello","v":1,"bridge":"<hostname>","nonce":"<32 hex>","pub":"<64 hex>"?}
```
`pub` (an ephemeral X25519 public key) is present only while pairing is open.

### Pairing (device has no token yet)
The user types the 6-digit code that the bridge prints in its terminal.
```
device → {"t":"pair","dev":"cyd-b0d0","pub":"<64 hex>","proof":"<64 hex>"}
    S     = X25519(own_priv, peer_pub)                      (32 bytes, RFC 7748 encoding)
    proof = HMAC-SHA256(S, "pair|" + code + "|" + dev)
bridge → {"t":"paired"}                (or {"t":"auth_fail","why":"bad_code"} and close)
    token = HMAC-SHA256(S, "token|" + code)                 (both sides derive it; it never crosses the wire)
```
The device stores `token` in NVS and continues with auth on the same connection.
A passive sniffer can't get the token: it would need an X25519 private key.

### Auth
```
device → {"t":"auth","dev":"cyd-b0d0","cnonce":"<32 hex>","mac":"<64 hex>"}
    mac = HMAC-SHA256(token, "auth|" + nonce + "|" + cnonce + "|" + dev)
    K   = HMAC-SHA256(token, "sess|" + nonce + "|" + cnonce)  (session key)
```
On success the bridge's first **signed** frame is `{"t":"auth_ok",...}`. The device checks its signature,
which proves that the bridge also knows the token (mutual auth). On failure the bridge sends
`{"t":"auth_fail","why":"..."}` and closes.

## 2. Signed frames (everything after auth)

```
<sig: 64 hex>.<json>
sig = HMAC-SHA256(K, dir + json_bytes)     dir = "B" bridge→device, "D" device→bridge
```
Each JSON payload carries `"s": <seq>`. Seq starts at 1 and must increase strictly in each direction,
so replayed, reordered, reflected or injected frames are rejected and the connection is closed.

## 3. Bridge → device

| t | fields | meaning |
|---|---|---|
| `auth_ok` | `bridge` | session established |
| `conf` | `macros:[{id,l}]`, `projects:[name]`, `proj`, `sess` | config/state dump |
| `state` | `st` (idle/work/wait/done/err), `txt`, `src` (term/sdk), `proj` | status bar |
| `log` | `k` (tool/text/ok/err/info/user), `txt` | one feed line |
| `ask` | `id`, `tool`, `sum`, `det`, `src`, `proj` | permission request: show it, beep, LED yellow |
| `ask_end` | `id`, `why` | request resolved elsewhere or timed out: dismiss it |
| `stats` | `files`, `add`, `del`, `cost`, `secs` | diff and turn summary |
| `sessions` | `items:[{id,title,ago}]` | session picker list |

## 4. Device → bridge

| t | fields | meaning |
|---|---|---|
| `decide` | `id`, `d` ("allow"/"deny"/"pc") | answer an ask. `pc` = show the prompt in the terminal instead (terminal asks only) |
| `prompt` | `txt` | send a prompt to the Agent SDK session (Level 2) |
| `macro` | `id` | run a macro prompt defined in the bridge config |
| `stop` | | interrupt the SDK session |
| `project` | `i` | switch the active project |
| `sess_list` | | request the sessions of the active project |
| `sess` | `id` ("new", "last" or a session id) | start a new session, continue the last one, or resume one |

## 5. Hooks (Level 1)

Claude Code `http` hooks POST event JSON to `http://127.0.0.1:8765/hook`. That endpoint only accepts
loopback connections. `PermissionRequest` blocks until the device answers or the timeout expires.
On timeout, on "pc", or when no device is connected, the bridge returns `{}` and the normal
terminal dialog appears.
