#include "uhidbridge/crypto.h"

#include <string.h>

#define ROTR32(x, n) (((x) >> (n)) | ((x) << (32u - (n))))
#define CH(x, y, z) (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define BSIG0(x) (ROTR32((x), 2) ^ ROTR32((x), 13) ^ ROTR32((x), 22))
#define BSIG1(x) (ROTR32((x), 6) ^ ROTR32((x), 11) ^ ROTR32((x), 25))
#define SSIG0(x) (ROTR32((x), 7) ^ ROTR32((x), 18) ^ ((x) >> 3))
#define SSIG1(x) (ROTR32((x), 17) ^ ROTR32((x), 19) ^ ((x) >> 10))

static const uint32_t sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static void sha256_transform(sha256_ctx *ctx, const uint8_t block[64])
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;

    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; i++) {
        w[i] = SSIG1(w[i - 2]) + w[i - 7] + SSIG0(w[i - 15]) + w[i - 16];
    }

    a = ctx->state[0];
    b = ctx->state[1];
    c = ctx->state[2];
    d = ctx->state[3];
    e = ctx->state[4];
    f = ctx->state[5];
    g = ctx->state[6];
    h = ctx->state[7];

    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + BSIG1(e) + CH(e, f, g) + sha256_k[i] + w[i];
        uint32_t t2 = BSIG0(a) + MAJ(a, b, c);

        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

void sha256_init(sha256_ctx *ctx)
{
    ctx->datalen = 0;
    ctx->bitlen = 0;
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
}

void sha256_update(sha256_ctx *ctx, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == SHA256_BLOCK_SIZE) {
            sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512u;
            ctx->datalen = 0;
        }
    }
}

void sha256_final(sha256_ctx *ctx, uint8_t hash[SHA256_DIGEST_SIZE])
{
    size_t i = ctx->datalen;
    uint64_t total_bits = ctx->bitlen + (uint64_t)ctx->datalen * 8u;

    ctx->data[i++] = 0x80u;
    if (i > 56u) {
        while (i < SHA256_BLOCK_SIZE) {
            ctx->data[i++] = 0;
        }
        sha256_transform(ctx, ctx->data);
        i = 0;
    }
    while (i < 56u) {
        ctx->data[i++] = 0;
    }
    for (int j = 0; j < 8; j++) {
        ctx->data[56 + j] = (uint8_t)(total_bits >> (56 - 8 * j));
    }
    sha256_transform(ctx, ctx->data);

    for (int j = 0; j < 8; j++) {
        hash[j * 4] = (uint8_t)(ctx->state[j] >> 24);
        hash[j * 4 + 1] = (uint8_t)(ctx->state[j] >> 16);
        hash[j * 4 + 2] = (uint8_t)(ctx->state[j] >> 8);
        hash[j * 4 + 3] = (uint8_t)(ctx->state[j]);
    }
    crypto_secure_zero(ctx, sizeof(*ctx));
}

void sha256(const uint8_t *data, size_t len, uint8_t out[SHA256_DIGEST_SIZE])
{
    sha256_ctx ctx;

    sha256_init(&ctx);
    sha256_update(&ctx, data, len);
    sha256_final(&ctx, out);
}

void hmac_sha256_init(hmac_sha256_ctx *ctx, const uint8_t *key, size_t key_len)
{
    uint8_t block_key[SHA256_BLOCK_SIZE];
    uint8_t ipad[SHA256_BLOCK_SIZE];
    uint8_t opad[SHA256_BLOCK_SIZE];

    memset(block_key, 0, sizeof(block_key));
    if (key_len > SHA256_BLOCK_SIZE) {
        sha256(key, key_len, block_key);
    } else if (key_len > 0) {
        memcpy(block_key, key, key_len);
    }
    for (size_t i = 0; i < SHA256_BLOCK_SIZE; i++) {
        ipad[i] = (uint8_t)(block_key[i] ^ 0x36u);
        opad[i] = (uint8_t)(block_key[i] ^ 0x5cu);
    }

    sha256_init(&ctx->inner);
    sha256_update(&ctx->inner, ipad, sizeof(ipad));
    sha256_init(&ctx->outer);
    sha256_update(&ctx->outer, opad, sizeof(opad));

    crypto_secure_zero(block_key, sizeof(block_key));
    crypto_secure_zero(ipad, sizeof(ipad));
    crypto_secure_zero(opad, sizeof(opad));
}

void hmac_sha256_update(hmac_sha256_ctx *ctx, const uint8_t *data, size_t len)
{
    sha256_update(&ctx->inner, data, len);
}

void hmac_sha256_final(hmac_sha256_ctx *ctx, uint8_t mac[HMAC_SHA256_SIZE])
{
    uint8_t inner_hash[SHA256_DIGEST_SIZE];

    sha256_final(&ctx->inner, inner_hash);
    sha256_update(&ctx->outer, inner_hash, sizeof(inner_hash));
    sha256_final(&ctx->outer, mac);
    crypto_secure_zero(inner_hash, sizeof(inner_hash));
    crypto_secure_zero(ctx, sizeof(*ctx));
}

void hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data,
                 size_t len, uint8_t out[HMAC_SHA256_SIZE])
{
    hmac_sha256_ctx ctx;

    hmac_sha256_init(&ctx, key, key_len);
    hmac_sha256_update(&ctx, data, len);
    hmac_sha256_final(&ctx, out);
}

/* ------------------------------------------------------------------------- */
/* ChaCha20-Poly1305 (RFC 8439), self-contained C11                          */
/* ------------------------------------------------------------------------- */

#define ROTL32(v, n) (((v) << (n)) | ((v) >> (32u - (n))))

static uint32_t load32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void store32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void store64_le(uint8_t *p, uint64_t v)
{
    store32_le(p, (uint32_t)(v & 0xFFFFFFFFu));
    store32_le(p + 4, (uint32_t)(v >> 32));
}

#define CHACHA_QR(a, b, c, d)                                                \
    do {                                                                     \
        a += b; d ^= a; d = ROTL32(d, 16);                                   \
        c += d; b ^= c; b = ROTL32(b, 12);                                   \
        a += b; d ^= a; d = ROTL32(d, 8);                                    \
        c += d; b ^= c; b = ROTL32(b, 7);                                    \
    } while (0)

void chacha20_block(const uint8_t key[CHACHA20_KEY_SIZE],
                    const uint8_t nonce[CHACHA20_NONCE_SIZE], uint32_t counter,
                    uint8_t out[64])
{
    uint32_t state[16];
    uint32_t x[16];

    state[0] = 0x61707865u;
    state[1] = 0x3320646eu;
    state[2] = 0x79622d32u;
    state[3] = 0x6b206574u;
    for (int i = 0; i < 8; i++) {
        state[4 + i] = load32_le(key + i * 4);
    }
    state[12] = counter;
    state[13] = load32_le(nonce);
    state[14] = load32_le(nonce + 4);
    state[15] = load32_le(nonce + 8);

    memcpy(x, state, sizeof(x));
    for (int i = 0; i < 10; i++) {
        CHACHA_QR(x[0], x[4], x[8], x[12]);
        CHACHA_QR(x[1], x[5], x[9], x[13]);
        CHACHA_QR(x[2], x[6], x[10], x[14]);
        CHACHA_QR(x[3], x[7], x[11], x[15]);
        CHACHA_QR(x[0], x[5], x[10], x[15]);
        CHACHA_QR(x[1], x[6], x[11], x[12]);
        CHACHA_QR(x[2], x[7], x[8], x[13]);
        CHACHA_QR(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 16; i++) {
        store32_le(out + i * 4, x[i] + state[i]);
    }
    crypto_secure_zero(state, sizeof(state));
    crypto_secure_zero(x, sizeof(x));
}

static void chacha20_xor(const uint8_t key[CHACHA20_KEY_SIZE],
                         const uint8_t nonce[CHACHA20_NONCE_SIZE], uint32_t counter,
                         const uint8_t *in, uint8_t *out, size_t len)
{
    uint8_t block[64];
    size_t offset = 0;

    while (offset < len) {
        size_t n = len - offset;
        size_t i;

        if (n > sizeof(block)) {
            n = sizeof(block);
        }
        chacha20_block(key, nonce, counter++, block);
        for (i = 0; i < n; i++) {
            out[offset + i] = (uint8_t)(in[offset + i] ^ block[i]);
        }
        offset += n;
    }
    crypto_secure_zero(block, sizeof(block));
}

/* Poly1305 with 26-bit limbs (poly1305-donna style). */
typedef struct {
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    uint8_t buffer[16];
    size_t leftover;
} poly1305_state;

static void poly1305_init(poly1305_state *st, const uint8_t key[32])
{
    /* r &= 0x0ffffffc0ffffffc0ffffffc0fffffff */
    st->r[0] = load32_le(key + 0) & 0x3ffffffu;
    st->r[1] = (load32_le(key + 3) >> 2) & 0x3ffff03u;
    st->r[2] = (load32_le(key + 6) >> 4) & 0x3ffc0ffu;
    st->r[3] = (load32_le(key + 9) >> 6) & 0x3f03fffu;
    st->r[4] = (load32_le(key + 12) >> 8) & 0x00fffffu;
    st->pad[0] = load32_le(key + 16);
    st->pad[1] = load32_le(key + 20);
    st->pad[2] = load32_le(key + 24);
    st->pad[3] = load32_le(key + 28);
    st->h[0] = st->h[1] = st->h[2] = st->h[3] = st->h[4] = 0;
    st->leftover = 0;
}

/* Absorbs one 16-byte block. hibit is (1 << 24) for full message blocks
 * (the implicit 2^128 bit) and 0 for the padded final partial block. */
static void poly1305_block(poly1305_state *st, const uint8_t m[16], uint32_t hibit)
{
    uint32_t r0 = st->r[0], r1 = st->r[1], r2 = st->r[2], r3 = st->r[3], r4 = st->r[4];
    uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint64_t d0, d1, d2, d3, d4;
    uint32_t c;

    h0 += load32_le(m + 0) & 0x3ffffffu;
    h1 += (load32_le(m + 3) >> 2) & 0x3ffffffu;
    h2 += (load32_le(m + 6) >> 4) & 0x3ffffffu;
    h3 += (load32_le(m + 9) >> 6) & 0x3ffffffu;
    h4 += (load32_le(m + 12) >> 8) | hibit;

    d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 +
         (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 +
         (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 +
         (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 +
         (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 +
         (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

    c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffffu; d1 += c;
    c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffffu; d2 += c;
    c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffffu; d3 += c;
    c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffffu; d4 += c;
    c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffffu; h0 += c * 5;
    c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

    st->h[0] = h0;
    st->h[1] = h1;
    st->h[2] = h2;
    st->h[3] = h3;
    st->h[4] = h4;
}

static void poly1305_update(poly1305_state *st, const uint8_t *m, size_t bytes)
{
    if (st->leftover) {
        size_t want = 16 - st->leftover;

        if (want > bytes) {
            want = bytes;
        }
        memcpy(st->buffer + st->leftover, m, want);
        st->leftover += want;
        m += want;
        bytes -= want;
        if (st->leftover < 16) {
            return;
        }
        poly1305_block(st, st->buffer, 1u << 24);
        st->leftover = 0;
    }
    while (bytes >= 16) {
        poly1305_block(st, m, 1u << 24);
        m += 16;
        bytes -= 16;
    }
    if (bytes) {
        memcpy(st->buffer, m, bytes);
        st->leftover = bytes;
    }
}

static void poly1305_finish(poly1305_state *st, uint8_t mac[POLY1305_TAG_SIZE])
{
    uint32_t h0, h1, h2, h3, h4, g0, g1, g2, g3, g4, c, mask;
    uint64_t f;

    if (st->leftover) {
        /* Append 0x01 and zero-pad to 16 bytes. For a partial block the 0x01
         * byte itself is the 2^(8*leftover) term, so no extra 2^128 bit is
         * added here (hibit = 0). Full blocks use hibit = 1 << 24. */
        st->buffer[st->leftover] = 1;
        if (st->leftover + 1 < 16) {
            memset(st->buffer + st->leftover + 1, 0, 16 - st->leftover - 1);
        }
        poly1305_block(st, st->buffer, 0);
    }
    h0 = st->h[0]; h1 = st->h[1]; h2 = st->h[2]; h3 = st->h[3]; h4 = st->h[4];

    /* Fully carry h. */
    c = h1 >> 26; h1 &= 0x3ffffffu; h2 += c;
    c = h2 >> 26; h2 &= 0x3ffffffu; h3 += c;
    c = h3 >> 26; h3 &= 0x3ffffffu; h4 += c;
    c = h4 >> 26; h4 &= 0x3ffffffu; h0 += c * 5;
    c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

    /* Compute h + -p. */
    g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffffu;
    g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffffu;
    g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffffu;
    g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffffu;
    g4 = h4 + c - (1u << 26);

    /* Select h if h < p, or h + -p if h >= p. */
    mask = (g4 >> 31) - 1;
    g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0;
    h1 = (h1 & mask) | g1;
    h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3;
    h4 = (h4 & mask) | g4;

    /* h = h % 2^128: recombine the 26-bit limbs into four 32-bit words. */
    h0 = (h0) | (h1 << 26);
    h1 = (h1 >> 6) | (h2 << 20);
    h2 = (h2 >> 12) | (h3 << 14);
    h3 = (h3 >> 18) | (h4 << 8);

    /* mac = (h + pad) mod 2^128 */
    f = (uint64_t)h0 + st->pad[0]; h0 = (uint32_t)f;
    f = (uint64_t)h1 + st->pad[1] + (f >> 32); h1 = (uint32_t)f;
    f = (uint64_t)h2 + st->pad[2] + (f >> 32); h2 = (uint32_t)f;
    f = (uint64_t)h3 + st->pad[3] + (f >> 32); h3 = (uint32_t)f;
    store32_le(mac + 0, h0);
    store32_le(mac + 4, h1);
    store32_le(mac + 8, h2);
    store32_le(mac + 12, h3);
    crypto_secure_zero(st, sizeof(*st));
}

void poly1305_mac(const uint8_t key[32], const uint8_t *msg, size_t msg_len,
                  uint8_t mac[POLY1305_TAG_SIZE])
{
    poly1305_state st;

    poly1305_init(&st, key);
    poly1305_update(&st, msg, msg_len);
    poly1305_finish(&st, mac);
}

/* Builds the Poly1305 input: AAD || pad16 || ciphertext || pad16 || len(AAD) || len(CT). */
static void aead_compute_tag(const uint8_t poly_key[32], const uint8_t *aad, size_t aad_len,
                             const uint8_t *ciphertext, size_t ct_len,
                             uint8_t tag[POLY1305_TAG_SIZE])
{
    static const uint8_t zeros[16] = {0};
    poly1305_state st;
    uint8_t lens[16];

    poly1305_init(&st, poly_key);
    poly1305_update(&st, aad, aad_len);
    poly1305_update(&st, zeros, (16 - (aad_len % 16)) % 16);
    poly1305_update(&st, ciphertext, ct_len);
    poly1305_update(&st, zeros, (16 - (ct_len % 16)) % 16);
    store64_le(lens, (uint64_t)aad_len);
    store64_le(lens + 8, (uint64_t)ct_len);
    poly1305_update(&st, lens, sizeof(lens));
    poly1305_finish(&st, tag);
}

void chacha20_poly1305_encrypt(const uint8_t key[CHACHA20_KEY_SIZE],
                               const uint8_t nonce[CHACHA20_NONCE_SIZE],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *plaintext, size_t plaintext_len,
                               uint8_t *ciphertext, uint8_t tag[POLY1305_TAG_SIZE])
{
    uint8_t poly_key[32];
    uint8_t block0[64];

    chacha20_block(key, nonce, 0, block0);
    memcpy(poly_key, block0, sizeof(poly_key));
    chacha20_xor(key, nonce, 1, plaintext, ciphertext, plaintext_len);
    aead_compute_tag(poly_key, aad, aad_len, ciphertext, plaintext_len, tag);

    crypto_secure_zero(poly_key, sizeof(poly_key));
    crypto_secure_zero(block0, sizeof(block0));
}

int chacha20_poly1305_decrypt(const uint8_t key[CHACHA20_KEY_SIZE],
                              const uint8_t nonce[CHACHA20_NONCE_SIZE],
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *ciphertext, size_t ciphertext_len,
                              uint8_t *plaintext, const uint8_t tag[POLY1305_TAG_SIZE])
{
    uint8_t poly_key[32];
    uint8_t block0[64];
    uint8_t expected[POLY1305_TAG_SIZE];

    chacha20_block(key, nonce, 0, block0);
    memcpy(poly_key, block0, sizeof(poly_key));
    aead_compute_tag(poly_key, aad, aad_len, ciphertext, ciphertext_len, expected);
    if (!crypto_constant_time_equal(expected, tag, sizeof(expected))) {
        crypto_secure_zero(poly_key, sizeof(poly_key));
        crypto_secure_zero(block0, sizeof(block0));
        crypto_secure_zero(expected, sizeof(expected));
        return -1;
    }
    chacha20_xor(key, nonce, 1, ciphertext, plaintext, ciphertext_len);
    crypto_secure_zero(poly_key, sizeof(poly_key));
    crypto_secure_zero(block0, sizeof(block0));
    crypto_secure_zero(expected, sizeof(expected));
    return 0;
}

void crypto_derive_session_keys(const uint8_t psk[32], const uint8_t auth_nonce[32],
                                uint8_t c2s_key[32], uint8_t s2c_key[32])
{
    static const char label[] = "wifihid/v1/session-key";
    static const uint8_t info_c2s[4] = {'c', '2', 's', 0x01};
    static const uint8_t info_s2c[4] = {'s', '2', 'c', 0x01};
    hmac_sha256_ctx ctx;
    uint8_t prk[32];

    hmac_sha256_init(&ctx, psk, 32);
    hmac_sha256_update(&ctx, (const uint8_t *)label, sizeof(label) - 1);
    hmac_sha256_update(&ctx, auth_nonce, 32);
    hmac_sha256_final(&ctx, prk);

    hmac_sha256_init(&ctx, prk, sizeof(prk));
    hmac_sha256_update(&ctx, info_c2s, sizeof(info_c2s));
    hmac_sha256_final(&ctx, c2s_key);

    hmac_sha256_init(&ctx, prk, sizeof(prk));
    hmac_sha256_update(&ctx, info_s2c, sizeof(info_s2c));
    hmac_sha256_final(&ctx, s2c_key);

    crypto_secure_zero(prk, sizeof(prk));
}

bool crypto_constant_time_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
    volatile uint8_t diff = 0;

    for (size_t i = 0; i < len; i++) {
        diff = (uint8_t)(diff | (uint8_t)(a[i] ^ b[i]));
    }
    return diff == 0;
}

void crypto_secure_zero(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;

    while (len-- > 0) {
        *p++ = 0;
    }
}

const char *crypto_hex_encode(const uint8_t *data, size_t len, char *out)
{
    static const char digits[] = "0123456789abcdef";

    for (size_t i = 0; i < len; i++) {
        out[i * 2] = digits[data[i] >> 4];
        out[i * 2 + 1] = digits[data[i] & 0x0Fu];
    }
    out[len * 2] = '\0';
    return out;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

int crypto_hex_decode(const char *hex, uint8_t *out, size_t out_len)
{
    if (hex == NULL || out == NULL) {
        return -1;
    }
    for (size_t i = 0; i < out_len; i++) {
        int hi = hex_nibble(hex[i * 2]);
        int lo;

        if (hi < 0) {
            return -1;
        }
        lo = hex_nibble(hex[i * 2 + 1]);
        if (lo < 0) {
            return -1;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    if (hex[out_len * 2] != '\0') {
        return -1;
    }
    return 0;
}
