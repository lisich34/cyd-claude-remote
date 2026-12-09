#include "proto.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "psa/crypto.h"

static const char *TAG = "proto";

static bool selftest(void);

void proto_init(void)
{
    psa_status_t st = psa_crypto_init();
    if (st != PSA_SUCCESS) {
        ESP_LOGE(TAG, "psa_crypto_init: %d", (int)st);
    }
    ESP_LOGI(TAG, "crypto self-test %s", selftest() ? "PASS" : "FAIL");
}

// HMAC-SHA256 (RFC 2104) on top of PSA hashing: no key objects to manage, works for any key bytes.
void vr_hmac_sha256(const uint8_t *key, size_t key_len, const void *msg, size_t msg_len, uint8_t out[32])
{
    uint8_t k[64] = {0}, pad[64], inner[32];
    size_t n;
    if (key_len > 64) {
        psa_hash_compute(PSA_ALG_SHA_256, key, key_len, k, 32, &n);
    } else {
        memcpy(k, key, key_len);
    }
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    for (int i = 0; i < 64; i++) {
        pad[i] = k[i] ^ 0x36;
    }
    psa_hash_setup(&op, PSA_ALG_SHA_256);
    psa_hash_update(&op, pad, 64);
    psa_hash_update(&op, msg, msg_len);
    psa_hash_finish(&op, inner, 32, &n);

    op = (psa_hash_operation_t)PSA_HASH_OPERATION_INIT;
    for (int i = 0; i < 64; i++) {
        pad[i] = k[i] ^ 0x5c;
    }
    psa_hash_setup(&op, PSA_ALG_SHA_256);
    psa_hash_update(&op, pad, 64);
    psa_hash_update(&op, inner, 32);
    psa_hash_finish(&op, out, 32, &n);
}

void vr_hmac_sha256_str(const uint8_t *key, size_t key_len, const char *msg, uint8_t out[32])
{
    vr_hmac_sha256(key, key_len, msg, strlen(msg), out);
}

void to_hex(const uint8_t *in, size_t n, char *out)
{
    static const char *d = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = d[in[i] >> 4];
        out[2 * i + 1] = d[in[i] & 15];
    }
    out[2 * n] = 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool from_hex(const char *in, uint8_t *out, size_t n)
{
    if (!in || strlen(in) != 2 * n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        int hi = hexval(in[2 * i]), lo = hexval(in[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (hi << 4) | lo;
    }
    return true;
}

void random_hex(char *out, size_t nbytes)
{
    uint8_t buf[32];
    if (nbytes > sizeof(buf)) {
        nbytes = sizeof(buf);
    }
    esp_fill_random(buf, nbytes);  // hardware RNG (WiFi is on, so it is a true RNG)
    to_hex(buf, nbytes, out);
}

bool x25519_pair(const uint8_t peer_pub[32], uint8_t my_pub[32], uint8_t shared[32])
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_MONTGOMERY));
    psa_set_key_bits(&attr, 255);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DERIVE);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDH);
    psa_key_id_t kid = 0;
    size_t n = 0;
    bool ok = false;
    psa_status_t st = psa_generate_key(&attr, &kid);
    if (st != PSA_SUCCESS) {
        ESP_LOGE(TAG, "generate_key: %d", (int)st);
        return false;
    }
    st = psa_export_public_key(kid, my_pub, 32, &n);
    if (st == PSA_SUCCESS && n == 32) {
        st = psa_raw_key_agreement(PSA_ALG_ECDH, kid, peer_pub, 32, shared, 32, &n);
        ok = st == PSA_SUCCESS && n == 32;
    }
    if (!ok) {
        ESP_LOGE(TAG, "x25519 failed: %d", (int)st);
    }
    psa_destroy_key(kid);
    return ok;
}

static void frame_mac(const uint8_t key[32], char dir, const char *body, size_t len, uint8_t out[32])
{
    // HMAC(K, dir || body) without copying the body
    uint8_t k[64] = {0}, pad[64], inner[32];
    size_t n;
    memcpy(k, key, 32);
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    psa_hash_setup(&op, PSA_ALG_SHA_256);
    psa_hash_update(&op, pad, 64);
    psa_hash_update(&op, (const uint8_t *)&dir, 1);
    psa_hash_update(&op, (const uint8_t *)body, len);
    psa_hash_finish(&op, inner, 32, &n);
    op = (psa_hash_operation_t)PSA_HASH_OPERATION_INIT;
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    psa_hash_setup(&op, PSA_ALG_SHA_256);
    psa_hash_update(&op, pad, 64);
    psa_hash_update(&op, inner, 32);
    psa_hash_finish(&op, out, 32, &n);
}

int channel_sign(channel_t *ch, const char *json, char *out, size_t out_len)
{
    size_t len = strlen(json);
    if (len + 66 > out_len) {
        return -1;
    }
    uint8_t mac[32];
    frame_mac(ch->key, 'D', json, len, mac);
    to_hex(mac, 32, out);
    out[64] = '.';
    memcpy(out + 65, json, len + 1);
    return (int)(len + 65);
}

static bool ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) {
        d |= a[i] ^ b[i];
    }
    return d == 0;
}

const char *channel_verify(channel_t *ch, char *frame, size_t len)
{
    if (len < 66 || frame[64] != '.') {
        return NULL;
    }
    uint8_t want[32], got[32];
    frame[64] = 0;
    bool hex_ok = from_hex(frame, got, 32);
    frame[64] = '.';
    if (!hex_ok) {
        return NULL;
    }
    frame_mac(ch->key, 'B', frame + 65, len - 65, want);
    if (!ct_equal(want, got, 32)) {
        return NULL;
    }
    return frame + 65;  // caller parses the JSON and enforces seq > rx_seq
}

// Known-answer tests: RFC 4231 case 2 (HMAC-SHA256) and RFC 7748 6.1 (X25519).
static bool selftest(void)
{
    uint8_t out[32], want[32];
    vr_hmac_sha256((const uint8_t *)"Jefe", 4, "what do ya want for nothing?", 28, out);
    from_hex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", want, 32);
    bool hmac_ok = ct_equal(out, want, 32);

    uint8_t priv[32], peer[32];
    from_hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", priv, 32);
    from_hex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", peer, 32);
    from_hex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", want, 32);
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_MONTGOMERY));
    psa_set_key_bits(&attr, 255);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DERIVE);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDH);
    psa_key_id_t kid = 0;
    size_t n = 0;
    bool x_ok = psa_import_key(&attr, priv, 32, &kid) == PSA_SUCCESS &&
                psa_raw_key_agreement(PSA_ALG_ECDH, kid, peer, 32, out, 32, &n) == PSA_SUCCESS &&
                n == 32 && ct_equal(out, want, 32);
    psa_destroy_key(kid);
    if (!hmac_ok || !x_ok) {
        ESP_LOGE(TAG, "self-test: hmac=%d x25519=%d", hmac_ok, x_ok);
    }
    return hmac_ok && x_ok;
}
