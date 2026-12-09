// Crypto for the bridge protocol (see PROTOCOL.md). Mirrors bridge/vibe_bridge/crypto.py.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void proto_init(void);
void vr_hmac_sha256(const uint8_t *key, size_t key_len, const void *msg, size_t msg_len, uint8_t out[32]);
void vr_hmac_sha256_str(const uint8_t *key, size_t key_len, const char *msg, uint8_t out[32]);
void to_hex(const uint8_t *in, size_t n, char *out);   // out needs 2n+1
bool from_hex(const char *in, uint8_t *out, size_t n); // exactly 2n hex chars
void random_hex(char *out, size_t nbytes);             // out needs 2*nbytes+1

// X25519 pairing: generate an ephemeral key, export pub (32 bytes), derive the shared secret.
bool x25519_pair(const uint8_t peer_pub[32], uint8_t my_pub[32], uint8_t shared[32]);

// Signed channel. sign: 'D' frames out; verify: 'B' frames in with strictly increasing "s".
typedef struct {
    uint8_t  key[32];
    uint32_t tx_seq;
    uint32_t rx_seq;
} channel_t;

// Seals JSON body `json` (must already contain "s":<seq>) into "sig.json" in out. Returns length or -1.
int  channel_sign(channel_t *ch, const char *json, char *out, size_t out_len);
// Verifies the signature; on success returns pointer to the JSON body inside frame, else NULL.
// The caller must check the body's "s" against rx_seq.
const char *channel_verify(channel_t *ch, char *frame, size_t len);
