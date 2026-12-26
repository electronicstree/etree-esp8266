/*
 * etree-rom: MD5, SHA-1, HMAC, PBKDF2, RC4, AES (key setup, decrypt), base64. Written from the public standards
 * (RFC 1321, RFC 3174, RFC 2104, RFC 2898, IEEE 802.11i, FIPS 197); the function names are those of the ROM.
 * Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: MIT
 */
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;
void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
size_t strlen(const char *);
#define ROL(x, n) ((x) << (n) | (x) >> (32 - (n)))
static u32 be(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void put_be(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

/* ---- MD5 ---- */
typedef struct { u32 state[4], count[2]; u8 buf[64]; } md5_t;
extern const u32 md5_k[64];                     /* made by build.py */
static void md5_block(u32 *st, const u8 *p)
{
    static const u8 sh[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
    u32 w[16], a = st[0], b = st[1], c = st[2], d = st[3];
    memcpy(w, p, 64);
    for (int i = 0; i < 64; i++) {
        u32 f; int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
        else { f = c ^ (b | ~d); g = (7 * i) & 15; }
        f += a + md5_k[i] + w[g]; a = d; d = c; c = b;
        int s = sh[(i >> 4) * 4 + (i & 3)];
        b += ROL(f, s);
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
}
void MD5Init(md5_t *c)
{
    c->state[0] = 0x67452301; c->state[1] = 0xefcdab89; c->state[2] = 0x98badcfe; c->state[3] = 0x10325476;
    c->count[0] = c->count[1] = 0;
}
void MD5Update(md5_t *c, const u8 *p, u32 n)
{
    u32 k = (c->count[0] >> 3) & 63, old = c->count[0];
    c->count[0] += n << 3; c->count[1] += (n >> 29) + (c->count[0] < old);
    while (n) {
        u32 m = 64 - k; if (m > n) m = n;
        memcpy(c->buf + k, p, m); k += m; p += m; n -= m;
        if (k == 64) { md5_block(c->state, c->buf); k = 0; }
    }
}
void MD5Final(u8 *out, md5_t *c)
{
    u32 k = (c->count[0] >> 3) & 63;
    c->buf[k++] = 0x80;
    if (k > 56) { memset(c->buf + k, 0, 64 - k); md5_block(c->state, c->buf); k = 0; }
    memset(c->buf + k, 0, 56 - k); memcpy(c->buf + 56, c->count, 8);
    md5_block(c->state, c->buf); memcpy(out, c->state, 16);
}
int md5_vector(u32 n, const u8 *a[], const u32 *len, u8 *mac)
{
    md5_t c; MD5Init(&c);
    for (u32 i = 0; i < n; i++) MD5Update(&c, a[i], len[i]);
    MD5Final(mac, &c); return 0;
}

/* ---- SHA-1 ---- */
typedef struct { u32 state[5], count[2]; u8 buf[64]; } sha1_t;
void SHA1Transform(u32 *st, const u8 *p)
{
    u32 w[16], a = st[0], b = st[1], c = st[2], d = st[3], e = st[4];
    for (int i = 0; i < 16; i++) w[i] = be(p + 4 * i);
    for (int i = 0; i < 80; i++) {
        u32 f, t;
        if (i >= 16) { t = w[(i + 13) & 15] ^ w[(i + 8) & 15] ^ w[(i + 2) & 15] ^ w[i & 15]; w[i & 15] = ROL(t, 1); }
        if (i < 20) f = ((b & c) | (~b & d)) + 0x5a827999;
        else if (i < 40) f = (b ^ c ^ d) + 0x6ed9eba1;
        else if (i < 60) f = ((b & c) | (b & d) | (c & d)) + 0x8f1bbcdc;
        else f = (b ^ c ^ d) + 0xca62c1d6;
        t = ROL(a, 5) + f + e + w[i & 15]; e = d; d = c; c = ROL(b, 30); b = a; a = t;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d; st[4] += e;
}
void SHA1Init(sha1_t *c)
{
    c->state[0] = 0x67452301; c->state[1] = 0xefcdab89; c->state[2] = 0x98badcfe; c->state[3] = 0x10325476; c->state[4] = 0xc3d2e1f0;
    c->count[0] = c->count[1] = 0;
}
void SHA1Update(sha1_t *c, const void *data, u32 n)
{
    const u8 *p = data; u32 k = (c->count[0] >> 3) & 63, old = c->count[0];
    c->count[0] += n << 3; c->count[1] += (n >> 29) + (c->count[0] < old);
    while (n) {
        u32 m = 64 - k; if (m > n) m = n;
        memcpy(c->buf + k, p, m); k += m; p += m; n -= m;
        if (k == 64) { SHA1Transform(c->state, c->buf); k = 0; }
    }
}
void SHA1Final(u8 *out, sha1_t *c)
{
    u32 k = (c->count[0] >> 3) & 63;
    c->buf[k++] = 0x80;
    if (k > 56) { memset(c->buf + k, 0, 64 - k); SHA1Transform(c->state, c->buf); k = 0; }
    memset(c->buf + k, 0, 56 - k); put_be(c->buf + 56, c->count[1]); put_be(c->buf + 60, c->count[0]);
    SHA1Transform(c->state, c->buf);
    for (int i = 0; i < 5; i++) put_be(out + 4 * i, c->state[i]);
}
int sha1_vector(u32 n, const u8 *a[], const u32 *len, u8 *mac)
{
    sha1_t c; SHA1Init(&c);
    for (u32 i = 0; i < n; i++) SHA1Update(&c, a[i], len[i]);
    SHA1Final(mac, &c); return 0;
}

/* ---- HMAC ---- */
typedef int (*vector_t)(u32, const u8 **, const u32 *, u8 *);
static int hmac(vector_t h, u32 hl, const u8 *key, u32 kl, u32 n, const u8 *a[], const u32 *len, u8 *mac)
{
    u8 pad[64], tk[20]; const u8 *v[8]; u32 l[8];
    if (n > 7) return -1;
    if (kl > 64) { h(1, &key, &kl, tk); key = tk; kl = hl; }
    memset(pad, 0x36, 64); for (u32 i = 0; i < kl; i++) pad[i] ^= key[i];
    v[0] = pad; l[0] = 64; for (u32 i = 0; i < n; i++) { v[i + 1] = a[i]; l[i + 1] = len[i]; }
    h(n + 1, v, l, mac);
    memset(pad, 0x5c, 64); for (u32 i = 0; i < kl; i++) pad[i] ^= key[i];
    v[1] = mac; l[1] = hl;
    return h(2, v, l, mac);
}
int hmac_md5_vector(const u8 *k, u32 kl, u32 n, const u8 *a[], const u32 *len, u8 *mac) { return hmac(md5_vector, 16, k, kl, n, a, len, mac); }
int hmac_md5(const u8 *k, u32 kl, const u8 *d, u32 dl, u8 *mac) { return hmac_md5_vector(k, kl, 1, &d, &dl, mac); }
int hmac_sha1_vector(const u8 *k, u32 kl, u32 n, const u8 *a[], const u32 *len, u8 *mac) { return hmac(sha1_vector, 20, k, kl, n, a, len, mac); }
int hmac_sha1(const u8 *k, u32 kl, const u8 *d, u32 dl, u8 *mac) { return hmac_sha1_vector(k, kl, 1, &d, &dl, mac); }
int sha1_prf(const u8 *key, u32 kl, const char *label, const u8 *data, u32 dl, u8 *buf, u32 bl)
{
    u8 n = 0, h[20]; const u8 *a[3] = { (const u8 *)label, data, &n }; u32 l[3] = { strlen(label) + 1, dl, 1 };
    while (bl) {
        u32 m = bl > 20 ? 20 : bl;
        if (hmac_sha1_vector(key, kl, 3, a, l, h)) return -1;
        memcpy(buf, h, m); buf += m; bl -= m; n++;
    }
    return 0;
}
int pbkdf2_sha1(const char *pass, const char *ssid, u32 sl, int iter, u8 *buf, u32 bl)
{
    u32 pl = strlen(pass); u8 u[20], t[20], cnt[4];
    for (u32 i = 1; bl; i++) {
        const u8 *a[2] = { (const u8 *)ssid, cnt }; u32 l[2] = { sl, 4 }, m = bl > 20 ? 20 : bl;
        put_be(cnt, i); hmac_sha1_vector((const u8 *)pass, pl, 2, a, l, u); memcpy(t, u, 20);
        for (int k = 1; k < iter; k++) { hmac_sha1((const u8 *)pass, pl, u, 20, u); for (int j = 0; j < 20; j++) t[j] ^= u[j]; }
        memcpy(buf, t, m); buf += m; bl -= m;
    }
    return 0;
}

/* ---- RC4 ---- */
int rc4_skip(const u8 *key, u32 kl, u32 skip, u8 *data, u32 len)
{
    u8 s[256]; u32 i, j = 0, k = 0;
    for (i = 0; i < 256; i++) s[i] = i;
    for (i = 0; i < 256; i++) { u8 t = s[i]; j = (j + t + key[k]) & 255; if (++k >= kl) k = 0; s[i] = s[j]; s[j] = t; }
    for (i = j = 0; skip + len;) {
        u8 t; i = (i + 1) & 255; t = s[i]; j = (j + t) & 255; s[i] = s[j]; s[j] = t;
        if (skip) skip--; else { *data++ ^= s[(s[i] + t) & 255]; len--; }
    }
    return 0;
}

/* ---- AES-128 (tables Te0, Td0, Td4s: build.py) ---- */
#define Te0 ((const u32 *)0x3fffccf0)
#define rcons ((const u8 *)0x3fffd0f0)
#define Td0 ((const u32 *)0x3fffd100)
#define Td4s ((const u8 *)0x3fffd500)
#define SB(x) ((u8)(Te0[(x) & 255] >> 8))
#define ROR(x, n) ((x) >> (n) | (x) << (32 - (n)))
void rijndaelKeySetupEnc(u32 *rk, const u8 *key)
{
    for (int i = 0; i < 4; i++) rk[i] = be(key + 4 * i);
    for (int i = 0; i < 10; i++, rk += 4) {
        u32 t = rk[3];
        rk[4] = rk[0] ^ (u32)SB(t >> 16) << 24 ^ (u32)SB(t >> 8) << 16 ^ (u32)SB(t) << 8 ^ SB(t >> 24) ^ (u32)rcons[i] << 24;
        rk[5] = rk[1] ^ rk[4]; rk[6] = rk[2] ^ rk[5]; rk[7] = rk[3] ^ rk[6];
    }
}
static u32 inv_mix(u32 v) { return Td0[SB(v >> 24)] ^ ROR(Td0[SB(v >> 16)], 8) ^ ROR(Td0[SB(v >> 8)], 16) ^ ROR(Td0[SB(v)], 24); }
void rijndaelKeySetupDec(u32 *rk, const u8 *key)
{
    rijndaelKeySetupEnc(rk, key);
    for (int i = 0, j = 40; i < j; i += 4, j -= 4) for (int k = 0; k < 4; k++) { u32 t = rk[i + k]; rk[i + k] = rk[j + k]; rk[j + k] = t; }
    for (int i = 4; i < 40; i++) rk[i] = inv_mix(rk[i]);
}
void aes_decrypt(const u32 *rk, const u8 *in, u8 *out)
{
    u32 s[4], t[4];
    for (int i = 0; i < 4; i++) s[i] = be(in + 4 * i) ^ rk[i];
    for (int r = 1; r < 10; r++) {
        rk += 4;
        for (int i = 0; i < 4; i++)
            t[i] = Td0[s[i] >> 24] ^ ROR(Td0[(s[(i + 3) & 3] >> 16) & 255], 8) ^ ROR(Td0[(s[(i + 2) & 3] >> 8) & 255], 16) ^
                   ROR(Td0[s[(i + 1) & 3] & 255], 24) ^ rk[i];
        memcpy(s, t, 16);
    }
    rk += 4;
    for (int i = 0; i < 4; i++)
        put_be(out + 4 * i, ((u32)Td4s[s[i] >> 24] << 24 | (u32)Td4s[(s[(i + 3) & 3] >> 16) & 255] << 16 |
                             (u32)Td4s[(s[(i + 2) & 3] >> 8) & 255] << 8 | Td4s[s[(i + 1) & 3] & 255]) ^ rk[i]);
}
/* contexts for the libraries that ask for one (WPA2 key, ESP-NOW): two fixed places instead of a heap */
static struct { u32 used, rk[44]; } ctx[2];
void *aes_decrypt_init(const u8 *key, u32 len)
{
    if (len != 16) return NULL;
    for (int i = 0; i < 2; i++) if (!ctx[i].used) { ctx[i].used = 1; rijndaelKeySetupDec(ctx[i].rk, key); return ctx[i].rk; }
    return NULL;
}
void aes_decrypt_deinit(void *c) { for (int i = 0; i < 2; i++) if (c == ctx[i].rk) { memset(&ctx[i], 0, sizeof(ctx[i])); } }
int aes_unwrap(const u8 *kek, int n, const u8 *in, u8 *out)
{
    u32 rk[44]; u8 a[8], b[16];
    rijndaelKeySetupDec(rk, kek); memcpy(a, in, 8); memcpy(out, in + 8, 8 * n);
    for (int j = 5; j >= 0; j--)
        for (int i = n; i >= 1; i--) {
            memcpy(b, a, 8); b[7] ^= n * j + i; memcpy(b + 8, out + 8 * (i - 1), 8);
            aes_decrypt(rk, b, b); memcpy(a, b, 8); memcpy(out + 8 * (i - 1), b + 8, 8);
        }
    for (int i = 0; i < 8; i++) if (a[i] != 0xa6) return -1;
    return 0;
}
