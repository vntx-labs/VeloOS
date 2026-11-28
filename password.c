#include <stddef.h>
#include <stdint.h>
#include "velo/password.h"

#define PBKDF2_ROUNDS 10000

typedef struct {
    uint32_t state[8];
    uint64_t bit_count;
    uint8_t block[64];
    size_t block_used;
} Sha256;

static const uint32_t g_sha256_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t rotate_right(uint32_t value, uint32_t count) {
    return (value >> count) | (value << (32 - count));
}

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void write_be32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static void sha256_transform(Sha256 *ctx, const uint8_t block[64]) {
    uint32_t words[64];
    for (uint32_t i = 0; i < 16; i++) words[i] = read_be32(block + i * 4);
    for (uint32_t i = 16; i < 64; i++) {
        uint32_t s0 = rotate_right(words[i - 15], 7) ^
                      rotate_right(words[i - 15], 18) ^ (words[i - 15] >> 3);
        uint32_t s1 = rotate_right(words[i - 2], 17) ^
                      rotate_right(words[i - 2], 19) ^ (words[i - 2] >> 10);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }

    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (uint32_t i = 0; i < 64; i++) {
        uint32_t s1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        uint32_t choice = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + choice + g_sha256_k[i] + words[i];
        uint32_t s0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + majority;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(Sha256 *ctx) {
    static const uint32_t initial[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };
    for (uint32_t i = 0; i < 8; i++) ctx->state[i] = initial[i];
    ctx->bit_count = 0;
    ctx->block_used = 0;
}

static void sha256_update(Sha256 *ctx, const uint8_t *data, size_t size) {
    while (size) {
        size_t available = sizeof(ctx->block) - ctx->block_used;
        size_t count = size < available ? size : available;
        for (size_t i = 0; i < count; i++) ctx->block[ctx->block_used + i] = data[i];
        ctx->block_used += count;
        ctx->bit_count += (uint64_t)count * 8;
        data += count;
        size -= count;
        if (ctx->block_used == sizeof(ctx->block)) {
            sha256_transform(ctx, ctx->block);
            ctx->block_used = 0;
        }
    }
}

static void sha256_final(Sha256 *ctx, uint8_t digest[32]) {
    uint64_t bit_count = ctx->bit_count;
    ctx->block[ctx->block_used++] = 0x80;
    if (ctx->block_used > 56) {
        while (ctx->block_used < 64) ctx->block[ctx->block_used++] = 0;
        sha256_transform(ctx, ctx->block);
        ctx->block_used = 0;
    }
    while (ctx->block_used < 56) ctx->block[ctx->block_used++] = 0;
    for (uint32_t i = 0; i < 8; i++)
        ctx->block[63 - i] = (uint8_t)(bit_count >> (i * 8));
    sha256_transform(ctx, ctx->block);
    for (uint32_t i = 0; i < 8; i++) write_be32(digest + i * 4, ctx->state[i]);
}

static void hmac_sha256(const uint8_t *key, size_t key_size,
                        const uint8_t *data, size_t data_size,
                        uint8_t digest[32]) {
    uint8_t key_block[64] = {0};
    uint8_t inner_digest[32];
    if (key_size > sizeof(key_block)) {
        Sha256 hash;
        sha256_init(&hash);
        sha256_update(&hash, key, key_size);
        sha256_final(&hash, inner_digest);
        key = inner_digest;
        key_size = sizeof(inner_digest);
    }
    for (size_t i = 0; i < key_size; i++) key_block[i] = key[i];

    uint8_t pad[64];
    for (size_t i = 0; i < sizeof(pad); i++) pad[i] = key_block[i] ^ 0x36;
    Sha256 hash;
    sha256_init(&hash);
    sha256_update(&hash, pad, sizeof(pad));
    sha256_update(&hash, data, data_size);
    sha256_final(&hash, inner_digest);

    for (size_t i = 0; i < sizeof(pad); i++) pad[i] = key_block[i] ^ 0x5c;
    sha256_init(&hash);
    sha256_update(&hash, pad, sizeof(pad));
    sha256_update(&hash, inner_digest, sizeof(inner_digest));
    sha256_final(&hash, digest);
}

static void pbkdf2_sha256(const char *password, const uint8_t salt[8],
                          uint8_t digest[32]) {
    uint8_t block[12];
    for (uint32_t i = 0; i < 8; i++) block[i] = salt[i];
    block[8] = 0; block[9] = 0; block[10] = 0; block[11] = 1;
    uint8_t u[32], result[32];
    size_t password_size = 0;
    while (password[password_size]) password_size++;
    hmac_sha256((const uint8_t*)password, password_size, block, sizeof(block), u);
    for (uint32_t i = 0; i < sizeof(result); i++) result[i] = u[i];

    for (uint32_t round = 1; round < PBKDF2_ROUNDS; round++) {
        hmac_sha256((const uint8_t*)password, password_size, u, sizeof(u), u);
        for (uint32_t i = 0; i < sizeof(result); i++) result[i] ^= u[i];
    }
    for (uint32_t i = 0; i < sizeof(result); i++) digest[i] = result[i];
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void make_salt(const char *username, uint8_t salt[8]) {
    static uint64_t sequence;
    uint64_t ticks;
    uint32_t low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    ticks = ((uint64_t)high << 32) | low;
    ticks ^= ++sequence * 0x9e3779b97f4a7c15ULL;
    for (size_t i = 0; username[i]; i++)
        ticks = (ticks ^ (uint8_t)username[i]) * 1099511628211ULL;
    for (uint32_t i = 0; i < 8; i++) salt[i] = (uint8_t)(ticks >> (i * 8));
}

void velo_password_hash(const char *username, const char *password,
                        char out[VELO_PASSWORD_HASH_SIZE]) {
    static const char prefix[] = "p2s256$10000$";
    static const char hex[] = "0123456789abcdef";
    uint8_t salt[8], digest[32];
    make_salt(username ? username : "", salt);
    pbkdf2_sha256(password ? password : "", salt, digest);
    size_t pos = 0;
    for (size_t i = 0; i < sizeof(prefix) - 1; i++) out[pos++] = prefix[i];
    for (uint32_t i = 0; i < 8; i++) {
        out[pos++] = hex[salt[i] >> 4];
        out[pos++] = hex[salt[i] & 15];
    }
    out[pos++] = '$';
    for (uint32_t i = 0; i < 32; i++) {
        out[pos++] = hex[digest[i] >> 4];
        out[pos++] = hex[digest[i] & 15];
    }
    out[pos] = '\0';
}

int velo_password_verify(const char *username, const char *password,
                         const char *stored_hash) {
    static const char prefix[] = "p2s256$10000$";
    if (!username || !password || !stored_hash) return 0;
    for (size_t i = 0; i < sizeof(prefix) - 1; i++)
        if (stored_hash[i] != prefix[i]) return 0;
    if (stored_hash[29] != '$') return 0;

    uint8_t salt[8], expected[32], actual[32];
    for (uint32_t i = 0; i < 8; i++) {
        int hi = hex_value(stored_hash[13 + i * 2]);
        int lo = hex_value(stored_hash[14 + i * 2]);
        if (hi < 0 || lo < 0) return 0;
        salt[i] = (uint8_t)((hi << 4) | lo);
    }
    for (uint32_t i = 0; i < 32; i++) {
        int hi = hex_value(stored_hash[30 + i * 2]);
        int lo = hex_value(stored_hash[31 + i * 2]);
        if (hi < 0 || lo < 0) return 0;
        expected[i] = (uint8_t)((hi << 4) | lo);
    }
    pbkdf2_sha256(password, salt, actual);
    uint8_t difference = 0;
    for (uint32_t i = 0; i < 32; i++) difference |= expected[i] ^ actual[i];
    return difference == 0;
}
