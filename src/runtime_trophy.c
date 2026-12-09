/* sotc: local trophies. The game reports every trophy it awards (sceNpTrophyUnlockTrophy,
 * runtime_services.c); the port keeps them in user/trophies/<TITLE_ID>.txt, announces each new
 * one on screen and lists them in the in-game menu (Trophies tab).
 *
 * Names, descriptions and grades come from the user's own game files: sce_sys/trophy/trophy00.trp,
 * whose TROP*.ESFM entries are AES-128-CBC encrypted. Their key is the NP communication id
 * (sce_sys/npbind.dat, "NPWRxxxxx_00") encrypted with the console's trophy key (shadPS4's
 * ReleaseTrophyKey); the first 16 bytes of each entry are its IV. The trophy key is never in the
 * repo: the user provides it (SOTC_TROPHY_KEY, user/trophy_key.txt, or a shadPS4 keys.json named
 * by SOTC_TROPHY_KEYS). Without the key, a list the user writes (user/trophy_list.csv, or the file
 * named by SOTC_TROPHY_LIST: id, grade, name and description columns) gives the same; with
 * neither, trophies are still recorded and announced, by number.
 *
 * The trophy pictures (TROP<id>.PNG) are stored unencrypted in the same TRP: they are copied to
 * user/trophies/icons/<TITLE_ID>/ for the overlay, which needs no key. PNGs the user puts there
 * themselves are used for trophies the TRP has no picture for; those in its custom/ subfolder
 * (TROP<id>.PNG) replace the game's own and are never overwritten.
 *
 * The platinum is awarded by the system on PS4, not by the game: once every other trophy is
 * unlocked the port unlocks it too and reports its id to the game (the unlock call's out value). */
#define _GNU_SOURCE
#include "runtime.h"
#include "runtime_event.h"
#include "gpu/bbgpu.h"
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#ifdef _WIN32
#include <windows.h>
#endif

/* The overlay (GPU library); weak so the C tests link without it. */
void bbgpu_trophy_toast(const BbTrophyToast *toast, int duration_ms) __attribute__((weak));
void bbgpu_trophy_list(const BbTrophyRow *rows, int count, const char *title_utf8) __attribute__((weak));

#define TROPHY_MAX 128
#define TROPHY_TOAST_MS 5000

typedef struct {
    int id;
    char grade;     /* 'P' platinum, 'G' gold, 'S' silver, 'B' bronze, 0 unknown */
    int hidden;
    char *name, *detail;
} TrophyDef;

static pthread_mutex_t trophy_lock = PTHREAD_MUTEX_INITIALIZER;
static char app0_root[512], title[16] = "UNKNOWN";
static int loaded;
static TrophyDef defs[TROPHY_MAX];
static int def_count;
static char *game_title;
static int64_t unlocked_at[TROPHY_MAX]; /* unix seconds, 0: locked */
static char *icon_path[TROPHY_MAX];     /* each trophy's PNG in user/trophies/icons, or NULL */

/* Bounded copy: snprintf("%s") into a smaller buffer is a -Wformat-truncation error under GCC 15. */
static void copy_str(char *dst, size_t size, const char *src) {
    size_t n = strlen(src);
    if (n >= size) n = size - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ---- AES-128 (FIPS-197), enough for one key schedule and CBC decryption ---- */

static const uint8_t aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16};

typedef struct { uint8_t round_key[176]; uint8_t inv_sbox[256]; } AesKey;

static uint8_t aes_xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }
static uint8_t aes_mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = aes_xtime(a);
        b >>= 1;
    }
    return r;
}

static void aes_expand(AesKey *k, const uint8_t key[16]) {
    static const uint8_t rcon[10] = {0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};
    memcpy(k->round_key, key, 16);
    for (int i = 4; i < 44; ++i) {
        uint8_t t[4];
        memcpy(t, k->round_key + (i - 1) * 4, 4);
        if (i % 4 == 0) {
            const uint8_t first = t[0];
            t[0] = (uint8_t)(aes_sbox[t[1]] ^ rcon[i / 4 - 1]);
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[first];
        }
        for (int j = 0; j < 4; ++j) k->round_key[i * 4 + j] = (uint8_t)(k->round_key[(i - 4) * 4 + j] ^ t[j]);
    }
    for (int i = 0; i < 256; ++i) k->inv_sbox[aes_sbox[i]] = (uint8_t)i;
}

/* State bytes in input order: s[col * 4 + row]. */
static void aes_encrypt_block(const AesKey *k, const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16], t[16];
    for (int i = 0; i < 16; ++i) s[i] = (uint8_t)(in[i] ^ k->round_key[i]);
    for (int round = 1; round <= 10; ++round) {
        for (int i = 0; i < 16; ++i) s[i] = aes_sbox[s[i]];
        for (int c = 0; c < 4; ++c)          /* ShiftRows: row r moves left by r */
            for (int r = 0; r < 4; ++r) t[c * 4 + r] = s[((c + r) % 4) * 4 + r];
        if (round < 10) {
            for (int c = 0; c < 4; ++c) {     /* MixColumns */
                const uint8_t *a = t + c * 4;
                s[c * 4 + 0] = (uint8_t)(aes_mul(a[0], 2) ^ aes_mul(a[1], 3) ^ a[2] ^ a[3]);
                s[c * 4 + 1] = (uint8_t)(a[0] ^ aes_mul(a[1], 2) ^ aes_mul(a[2], 3) ^ a[3]);
                s[c * 4 + 2] = (uint8_t)(a[0] ^ a[1] ^ aes_mul(a[2], 2) ^ aes_mul(a[3], 3));
                s[c * 4 + 3] = (uint8_t)(aes_mul(a[0], 3) ^ a[1] ^ a[2] ^ aes_mul(a[3], 2));
            }
        } else {
            memcpy(s, t, 16);
        }
        for (int i = 0; i < 16; ++i) s[i] ^= k->round_key[round * 16 + i];
    }
    memcpy(out, s, 16);
}

static void aes_decrypt_block(const AesKey *k, const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16], t[16];
    for (int i = 0; i < 16; ++i) s[i] = (uint8_t)(in[i] ^ k->round_key[160 + i]);
    for (int round = 9; round >= 0; --round) {
        for (int c = 0; c < 4; ++c)          /* InvShiftRows: row r moves right by r */
            for (int r = 0; r < 4; ++r) t[((c + r) % 4) * 4 + r] = s[c * 4 + r];
        for (int i = 0; i < 16; ++i) t[i] = k->inv_sbox[t[i]];
        for (int i = 0; i < 16; ++i) t[i] ^= k->round_key[round * 16 + i];
        if (round > 0) {
            for (int c = 0; c < 4; ++c) {     /* InvMixColumns */
                const uint8_t *a = t + c * 4;
                s[c * 4 + 0] = (uint8_t)(aes_mul(a[0], 14) ^ aes_mul(a[1], 11) ^ aes_mul(a[2], 13) ^ aes_mul(a[3], 9));
                s[c * 4 + 1] = (uint8_t)(aes_mul(a[0], 9) ^ aes_mul(a[1], 14) ^ aes_mul(a[2], 11) ^ aes_mul(a[3], 13));
                s[c * 4 + 2] = (uint8_t)(aes_mul(a[0], 13) ^ aes_mul(a[1], 9) ^ aes_mul(a[2], 14) ^ aes_mul(a[3], 11));
                s[c * 4 + 3] = (uint8_t)(aes_mul(a[0], 11) ^ aes_mul(a[1], 13) ^ aes_mul(a[2], 9) ^ aes_mul(a[3], 14));
            }
        } else {
            memcpy(s, t, 16);
        }
    }
    memcpy(out, s, 16);
}

static void aes_cbc_decrypt(const uint8_t key[16], const uint8_t iv[16], const uint8_t *in, uint8_t *out,
                            size_t size) {
    AesKey k;
    aes_expand(&k, key);
    uint8_t chain[16], block[16];
    memcpy(chain, iv, 16);
    for (size_t i = 0; i + 16 <= size; i += 16) {
        aes_decrypt_block(&k, in + i, block);
        for (int j = 0; j < 16; ++j) block[j] ^= chain[j];
        memcpy(chain, in + i, 16);
        memcpy(out + i, block, 16);
    }
}

/* ---- Files ---- */

static unsigned char *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char *data = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        const long n = ftell(f);
        if (n >= 0 && n < (64L << 20) && fseek(f, 0, SEEK_SET) == 0 && (data = malloc((size_t)n + 1))) {
            if (fread(data, 1, (size_t)n, f) == (size_t)n) {
                data[n] = 0;
                *size = (size_t)n;
            } else {
                free(data);
                data = NULL;
            }
        }
    }
    fclose(f);
    return data;
}

static int hex_value(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* The first run of 32 hex digits in text (spaces and dashes between them allowed). */
static int parse_key(const char *text, uint8_t key[16]) {
    if (!text) return 0;
    for (const char *p = text; *p; ++p) {
        if (p > text && hex_value((unsigned char)p[-1]) >= 0) continue; /* inside a longer run */
        int n = 0;
        const char *q = p;
        uint8_t k[16];
        while (*q && n < 32) {
            const int v = hex_value((unsigned char)*q);
            if (v >= 0) {
                if (n % 2 == 0) k[n / 2] = (uint8_t)(v << 4);
                else k[n / 2] |= (uint8_t)v;
                ++n;
            } else if (*q != ' ' && *q != '-') {
                break;
            }
            ++q;
        }
        if (n == 32 && hex_value((unsigned char)*q) < 0) {
            memcpy(key, k, 16);
            return 1;
        }
    }
    return 0;
}

/* SOTC_TROPHY_KEY, then user/trophy_key.txt, then "ReleaseTrophyKey" in SOTC_TROPHY_KEYS (keys.json). */
static int trophy_key(uint8_t key[16]) {
    if (parse_key(getenv("SOTC_TROPHY_KEY"), key)) return 1;
    char path[700];
    size_t size;
    snprintf(path, sizeof(path), "%s/trophy_key.txt", runtime_file_user_dir());
    unsigned char *text = read_file(path, &size);
    int ok = text && parse_key((const char *)text, key);
    free(text);
    if (ok) return 1;
    const char *keys = getenv("SOTC_TROPHY_KEYS");
    if (keys && *keys && (text = read_file(keys, &size))) {
        const char *at = strstr((const char *)text, "ReleaseTrophyKey");
        ok = at && parse_key(strchr(at, ':') ? strchr(at, ':') : at, key);
        free(text);
    }
    return ok;
}

/* "NPWRddddd_00" from sce_sys/npbind.dat, zero padded to 16 bytes. */
static int np_comm_id(uint8_t id[16]) {
    char path[700];
    size_t size;
    snprintf(path, sizeof(path), "%s/sce_sys/npbind.dat", app0_root);
    unsigned char *data = read_file(path, &size);
    int ok = 0;
    for (size_t i = 0; data && !ok && i + 12 <= size; ++i) {
        if (memcmp(data + i, "NPWR", 4)) continue;
        ok = 1;
        for (int j = 4; j < 9; ++j) ok &= isdigit(data[i + j]) != 0;
        ok &= data[i + 9] == '_' && isdigit(data[i + 10]) && isdigit(data[i + 11]);
        if (ok) {
            memset(id, 0, 16);
            memcpy(id, data + i, 12);
        }
    }
    free(data);
    return ok;
}

static uint64_t be64(const unsigned char *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = v << 8 | p[i];
    return v;
}
static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* A TRP entry by name: header 0x60 bytes (magic DC A2 4D 00, ..., entry count at 0x10, entry
 * size at 0x14), then entries of 0x40: name[32], offset u64, size u64, flags u32 (big endian). */
static const unsigned char *trp_entry(const unsigned char *trp, size_t size, const char *name, size_t *entry_size) {
    if (size < 0x60 || be32(trp) != 0xDCA24D00u) return NULL;
    const uint32_t count = be32(trp + 0x10), stride = be32(trp + 0x14);
    if (stride < 0x30 || count > 4096) return NULL;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t at = 0x60 + (size_t)i * stride;
        if (at + 0x30 > size) return NULL;
        char entry_name[33];
        memcpy(entry_name, trp + at, 32);
        entry_name[32] = 0;
        if (strcmp(entry_name, name)) continue;
        const uint64_t offset = be64(trp + at + 32), length = be64(trp + at + 40);
        if (offset > size || length > size - offset) return NULL;
        *entry_size = (size_t)length;
        return trp + offset;
    }
    return NULL;
}

/* Plain XML of a TROP*.ESFM entry (malloc'd), or NULL. Entries stored unencrypted (debug
 * packages) are taken as they are; encrypted ones need the trophy key. */
static char *esfm_xml(const unsigned char *entry, size_t size, const uint8_t *esfm_key) {
    char *xml = NULL;
    if (size >= 5 && (!memcmp(entry, "<?xml", 5) || !memcmp(entry, "<!--", 4))) {
        if ((xml = malloc(size + 1))) {
            memcpy(xml, entry, size);
            xml[size] = 0;
        }
        return xml;
    }
    if (!esfm_key || size < 32) return NULL;
    const size_t body = (size - 16) & ~(size_t)15;
    if (!(xml = malloc(body + 1))) return NULL;
    aes_cbc_decrypt(esfm_key, entry, entry + 16, (uint8_t *)xml, body);
    xml[body] = 0;
    char *end = strrchr(xml, '>');   /* padding after the closing tag */
    if (end) end[1] = 0;
    if (!strstr(xml, "<trophyconf")) {
        free(xml);
        return NULL;
    }
    return xml;
}

/* ---- XML (the small, regular trophyconf format) ---- */

static void append_utf8(char **out, unsigned long cp) {
    char *o = *out;
    if (cp < 0x80) *o++ = (char)cp;
    else if (cp < 0x800) { *o++ = (char)(0xc0 | cp >> 6); *o++ = (char)(0x80 | (cp & 0x3f)); }
    else if (cp < 0x10000) { *o++ = (char)(0xe0 | cp >> 12); *o++ = (char)(0x80 | (cp >> 6 & 0x3f)); *o++ = (char)(0x80 | (cp & 0x3f)); }
    else if (cp < 0x110000) {
        *o++ = (char)(0xf0 | cp >> 18); *o++ = (char)(0x80 | (cp >> 12 & 0x3f));
        *o++ = (char)(0x80 | (cp >> 6 & 0x3f)); *o++ = (char)(0x80 | (cp & 0x3f));
    }
    *out = o;
}

/* The text between <tag> and </tag> in [from, to), entities decoded (malloc'd), or NULL. */
static char *xml_text(const char *from, const char *to, const char *tag) {
    char open[40], close[40];
    snprintf(open, sizeof(open), "<%s>", tag);
    snprintf(close, sizeof(close), "</%s>", tag);
    const char *a = strstr(from, open);
    if (!a || a >= to) return NULL;
    a += strlen(open);
    const char *b = strstr(a, close);
    if (!b || b > to) return NULL;
    char *out = malloc((size_t)(b - a) + 1), *o = out;
    if (!out) return NULL;
    for (const char *p = a; p < b;) {
        if (*p != '&') { *o++ = *p++; continue; }
        const char *semi = memchr(p, ';', (size_t)(b - p));
        if (!semi || semi - p > 10) { *o++ = *p++; continue; }
        const size_t n = (size_t)(semi - p - 1);
        if (n == 3 && !strncmp(p + 1, "amp", 3)) *o++ = '&';
        else if (n == 2 && !strncmp(p + 1, "lt", 2)) *o++ = '<';
        else if (n == 2 && !strncmp(p + 1, "gt", 2)) *o++ = '>';
        else if (n == 4 && !strncmp(p + 1, "quot", 4)) *o++ = '"';
        else if (n == 4 && !strncmp(p + 1, "apos", 4)) *o++ = '\'';
        else if (n > 1 && p[1] == '#') append_utf8(&o, p[2] == 'x' ? strtoul(p + 3, NULL, 16) : strtoul(p + 2, NULL, 10));
        else { memcpy(o, p, (size_t)(semi - p + 1)); o += semi - p + 1; }
        p = semi + 1;
    }
    *o = 0;
    return out;
}

/* The value of attribute name="..." inside the tag starting at tag (up to its '>'). */
static int xml_attr(const char *tag, const char *name, char *out, size_t size) {
    const char *end = strchr(tag, '>');
    char pattern[40];
    snprintf(pattern, sizeof(pattern), " %s=\"", name);
    const char *a = strstr(tag, pattern);
    if (!a || !end || a > end) return 0;
    a += strlen(pattern);
    const char *b = strchr(a, '"');
    if (!b || b > end) return 0;
    snprintf(out, size, "%.*s", (int)(b - a), a);
    return 1;
}

static void clear_defs(void) {
    for (int i = 0; i < def_count; ++i) {
        free(defs[i].name);
        free(defs[i].detail);
    }
    memset(defs, 0, sizeof(defs));
    def_count = 0;
    free(game_title);
    game_title = NULL;
}

static int parse_trophyconf(const char *xml) {
    clear_defs();
    const char *end_all = xml + strlen(xml);
    game_title = xml_text(xml, end_all, "title-name");
    for (const char *t = strstr(xml, "<trophy "); t && def_count < TROPHY_MAX; t = strstr(t + 1, "<trophy ")) {
        const char *end = strstr(t, "</trophy>");
        if (!end) break;
        char value[16];
        if (!xml_attr(t, "id", value, sizeof(value))) continue;
        const int id = atoi(value);
        if (id < 0 || id >= TROPHY_MAX) continue;
        TrophyDef *d = &defs[def_count++];
        d->id = id;
        d->grade = xml_attr(t, "ttype", value, sizeof(value)) ? (char)toupper((unsigned char)value[0]) : 0;
        d->hidden = xml_attr(t, "hidden", value, sizeof(value)) && !strcmp(value, "yes");
        d->name = xml_text(t, end, "name");
        d->detail = xml_text(t, end, "detail");
    }
    return def_count;
}

static const TrophyDef *find_def(int id);

/* ---- Trophy pictures ---- */

static void icon_dir(char *out, size_t size) {
    snprintf(out, size, "%s/trophies/icons/%s", runtime_file_user_dir(), title);
}

static void make_icon_dir(void) {
    char path[700];
    snprintf(path, sizeof(path), "%s/trophies", runtime_file_user_dir());
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/trophies/icons", runtime_file_user_dir());
    mkdir(path, 0755);
    icon_dir(path, sizeof(path));
    mkdir(path, 0755);
    strncat(path, "/custom", sizeof(path) - strlen(path) - 1);
    mkdir(path, 0755);   /* where the user's replacements go */
}

static int file_size_is(const char *path, size_t size) {
    struct stat st;
    return stat(path, &st) == 0 && (uint64_t)st.st_size == (uint64_t)size;
}

static void set_icon(int id, const char *path) {
    free(icon_path[id]);
    icon_path[id] = strdup(path);
}

/* Copies every TROP<id>.PNG of the TRP (stored unencrypted) to user/trophies/icons/<TITLE>/. */
static int extract_icons(const unsigned char *trp, size_t size) {
    if (size < 0x60 || be32(trp) != 0xDCA24D00u) return 0;
    const uint32_t count = be32(trp + 0x10), stride = be32(trp + 0x14);
    if (stride < 0x30 || count > 4096) return 0;
    char dir[700];
    icon_dir(dir, sizeof(dir));
    int made = 0, found = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t at = 0x60 + (size_t)i * stride;
        if (at + 0x30 > size) break;
        char name[33];
        memcpy(name, trp + at, 32);
        name[32] = 0;
        int id = -1, end = 0;
        if (sscanf(name, "TROP%3d.PNG%n", &id, &end) != 1 || end != 11 || name[11] || id < 0 || id >= TROPHY_MAX)
            continue;
        const uint64_t offset = be64(trp + at + 32), length = be64(trp + at + 40);
        if (offset > size || length > size - offset || length < 8 || memcmp(trp + offset, "\x89PNG", 4)) continue;
        if (!made) {
            make_icon_dir();
            made = 1;
        }
        char path[760];
        snprintf(path, sizeof(path), "%s/%s", dir, name);
        if (!file_size_is(path, (size_t)length)) {
            FILE *f = fopen(path, "wb");
            if (!f) continue;
            const int ok = fwrite(trp + offset, 1, (size_t)length, f) == (size_t)length;
            fclose(f);
            if (!ok) {
                remove(path);
                continue;
            }
        }
        set_icon(id, path);
        ++found;
    }
    return found;
}

/* The user's replacements, user/trophies/icons/<TITLE>/custom/TROP<id>.PNG: they win over the
 * game's pictures (and over the list's Icone column), and extract_icons never writes there. */
static int find_custom_icons(void) {
    char dir[700], path[780];
    icon_dir(dir, sizeof(dir));
    int found = 0;
    for (int id = 0; id < TROPHY_MAX; ++id) {
        snprintf(path, sizeof(path), "%s/custom/TROP%03d.PNG", dir, id);
        struct stat st;
        if (stat(path, &st) == 0 && st.st_size > 0) {
            set_icon(id, path);
            ++found;
        }
    }
    return found;
}

/* PNGs the user put in user/trophies/icons/<TITLE>/ (TROP<id>.PNG) for trophies the TRP gave none. */
static void find_user_icons(void) {
    char dir[700], path[760];
    icon_dir(dir, sizeof(dir));
    for (int id = 0; id < TROPHY_MAX; ++id) {
        if (icon_path[id]) continue;
        snprintf(path, sizeof(path), "%s/TROP%03d.PNG", dir, id);
        if (file_size_is(path, 0)) continue;
        struct stat st;
        if (stat(path, &st) == 0) set_icon(id, path);
    }
}

/* ---- The user's trophy list (CSV) ---- */

/* The game language's code (BB_LANGUAGE, PS4 numbering) for columns such as Name_PT. */
static const char *language_suffix(void) {
    const char *lang = getenv("BB_LANGUAGE");
    switch (lang ? atoi(lang) : 1) {
    case 0: return "ja";
    case 2: case 22: return "fr";
    case 3: case 20: return "es";
    case 4: return "de";
    case 5: return "it";
    case 6: return "nl";
    case 7: case 15: return "pt";
    case 8: return "ru";
    case 9: return "ko";
    case 10: case 11: return "zh";
    default: return "en";
    }
}

/* One field (RFC 4180 quoting) into out; *last is set at the end of the record. */
static const char *csv_field(const char *p, char sep, char *out, size_t size, int *last) {
    size_t n = 0;
    int quoted = 0;
    while (*p == ' ' || *p == '\t') {
        if (*p == sep) break;
        ++p;
    }
    if (*p == '"') {
        quoted = 1;
        ++p;
    }
    for (; *p; ++p) {
        if (quoted) {
            if (*p == '"') {
                if (p[1] != '"') {
                    quoted = 0;
                    continue;
                }
                ++p;
            }
        } else if (*p == sep || *p == '\n' || *p == '\r') {
            break;
        }
        if (n + 1 < size) out[n++] = *p;
    }
    while (n && (out[n - 1] == ' ' || out[n - 1] == '\t') && !quoted) --n;
    out[n] = 0;
    *last = *p != sep;
    if (*p == sep) return p + 1;
    if (*p == '\r') ++p;
    if (*p == '\n') ++p;
    return p;
}

/* How well a header names the wanted column: 3 in the wanted language, 2 without a language,
 * 1 in English, 0 in another language, -1 not this column. */
static int column_score(const char *header, const char *const *prefixes, const char *want) {
    char low[96];
    size_t n = 0;
    for (; header[n] && n + 1 < sizeof(low); ++n) low[n] = (char)tolower((unsigned char)header[n]);
    low[n] = 0;
    for (const char *const *pre = prefixes; *pre; ++pre) {
        const size_t len = strlen(*pre);
        if (strncmp(low, *pre, len)) continue;
        const char *sep = strpbrk(low + len, "_- (");
        if (!sep) return 2;
        const char *code = sep + 1;
        if (!strncmp(code, want, 2)) return 3;
        if (!strncmp(code, "en", 2)) return 1;
        return 0;
    }
    return -1;
}

static char grade_from_text(const char *text) {
    char low[16];
    size_t n = 0;
    for (; text[n] && n + 1 < sizeof(low); ++n) low[n] = (char)tolower((unsigned char)text[n]);
    low[n] = 0;
    if (!strncmp(low, "pla", 3) || !strcmp(low, "p")) return 'P';
    if (!strncmp(low, "ou", 2) || !strncmp(low, "go", 2) || !strncmp(low, "or", 2) || !strcmp(low, "g")) return 'G';
    if (!strncmp(low, "pr", 2) || !strncmp(low, "si", 2) || !strncmp(low, "pl", 2) || !strcmp(low, "s")) return 'S';
    if (!strncmp(low, "br", 2) || !strcmp(low, "b")) return 'B';
    return 0;
}

/* The executable's folder (bin/ in a release), where a list shipped with the port can sit.
 * Tests point it elsewhere. */
static char exe_dir_override[512];
static void exe_dir(char *out, size_t size) {
    out[0] = 0;
    if (exe_dir_override[0]) {
        copy_str(out, size, exe_dir_override);
        return;
    }
#ifdef _WIN32
    char path[MAX_PATH];
    const DWORD n = GetModuleFileNameA(NULL, path, sizeof(path));
    if (!n || n >= sizeof(path)) return;
    path[n] = 0;
#else
    char path[512];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n <= 0) return;
    path[n] = 0;
#endif
    char *slash = strrchr(path, '/'), *back = strrchr(path, '\\');
    if (back > slash) slash = back;
    if (slash) *slash = 0;
    copy_str(out, size, path);
}

/* The player's own list: SOTC_TROPHY_LIST, else user/trophy_list.csv (or .txt), else a
 * trophy_list.csv they put next to the port. NULL when there is none. */
static unsigned char *find_user_list(char *path, size_t path_size, size_t *size) {
    const char *env = getenv("SOTC_TROPHY_LIST");
    if (env && *env) {
        copy_str(path, path_size, env);
        return read_file(path, size);
    }
    unsigned char *data = NULL;
    static const char *const names[] = {"trophy_list.csv", "trophy_list.txt"};
    for (int i = 0; i < 2 && !data; ++i) {
        snprintf(path, path_size, "%s/%s", runtime_file_user_dir(), names[i]);
        data = read_file(path, size);
    }
    char dir[512];
    exe_dir(dir, sizeof(dir));
    if (!data && dir[0]) {
        snprintf(path, path_size, "%s/trophy_list.csv", dir);
        data = read_file(path, size);
    }
    return data;
}

/* The project's own guide (packaging/sotc/trophy_guide.csv: names and "how to earn it" written
 * by the project, Portuguese and English, no text of the game): SOTC_TROPHY_GUIDE, else next to
 * the port (bin/), else the repository's copy (out/, out/gpu-*). NULL when there is none. */
static unsigned char *find_guide(char *path, size_t path_size, size_t *size) {
    const char *env = getenv("SOTC_TROPHY_GUIDE");
    if (env && *env) {
        copy_str(path, path_size, env);
        return read_file(path, size);
    }
    char dir[512];
    exe_dir(dir, sizeof(dir));
    if (!dir[0]) return NULL;
    static const char *const places[] = {"%s/trophy_guide.csv", "%s/../packaging/sotc/trophy_guide.csv",
                                         "%s/../../packaging/sotc/trophy_guide.csv"};
    for (int i = 0; i < 3; ++i) {
        snprintf(path, path_size, places[i], dir);
        unsigned char *data = read_file(path, size);
        if (data) return data;
    }
    return NULL;
}

/* A trophy list (the player's or the guide): lines starting with # are notes, then a header row
 * naming the columns (ID, Tipo/Type, Nome/Name, Descricao/Description, optionally Oculto/Hidden
 * and Icone/Icon; a _PT / _EN suffix picks the language `want`), then one row per trophy.
 * Separator: , ; or tab. Takes data (freed here). Returns the trophies read, -1 without the ID
 * and Name columns. */
static int load_csv_data(unsigned char *data, const char *want) {
    const char *p = (const char *)data;
    if (!strncmp(p, "\xef\xbb\xbf", 3)) p += 3; /* UTF-8 BOM */
    while (*p == '#' || *p == '\r' || *p == '\n') { /* notes and blank lines before the header */
        const char *next = strpbrk(p, "\r\n");
        p = next ? next + 1 : p + strlen(p);
    }
    const char *line_end = strpbrk(p, "\r\n");
    const size_t header_len = line_end ? (size_t)(line_end - p) : strlen(p);
    int commas = 0, semis = 0, tabs = 0;
    for (size_t i = 0; i < header_len; ++i) {
        commas += p[i] == ',';
        semis += p[i] == ';';
        tabs += p[i] == '\t';
    }
    const char sep = tabs > commas && tabs > semis ? '\t' : semis > commas ? ';' : ',';

    static const char *const id_names[] = {"id", NULL};
    static const char *const grade_names[] = {"tipo", "type", "grade", "categoria", "category", "rank", NULL};
    static const char *const name_names[] = {"nome", "name", "titulo", "title", NULL};
    static const char *const detail_names[] = {"descri", "detail", "detalhe", NULL};
    static const char *const hidden_names[] = {"oculto", "hidden", "secreto", "secret", NULL};
    static const char *const icon_names[] = {"icone", "\xc3\xad" "cone", "icon", "imagem", "image", NULL};
    enum { kId, kGrade, kName, kDetail, kHidden, kIcon, kColumns };
    const char *const *wanted[kColumns] = {id_names, grade_names, name_names, detail_names, hidden_names, icon_names};
    int column[kColumns], best[kColumns];
    for (int c = 0; c < kColumns; ++c) column[c] = best[c] = -1;
    char field[1024];
    int last = 0;
    for (int index = 0; !last && *p; ++index) {
        p = csv_field(p, sep, field, sizeof(field), &last);
        for (int c = 0; c < kColumns; ++c) {
            const int score = column_score(field, wanted[c], want);
            if (score > best[c]) {
                best[c] = score;
                column[c] = index;
            }
        }
    }
    if (column[kId] < 0 || column[kName] < 0) {
        free(data);
        return -1;
    }
    clear_defs();
    char dir[700];
    icon_dir(dir, sizeof(dir));
    while (*p && def_count < TROPHY_MAX) {
        char *values[kColumns] = {0};
        last = 0;
        for (int index = 0; !last; ++index) {
            p = csv_field(p, sep, field, sizeof(field), &last);
            for (int c = 0; c < kColumns; ++c)
                if (column[c] == index && !values[c]) values[c] = strdup(field);
        }
        char *idt = values[kId];
        char *endp = NULL;
        const long id = idt && *idt ? strtol(idt, &endp, 10) : -1;
        if (id >= 0 && id < TROPHY_MAX && endp && !*endp && values[kName] && *values[kName] && !find_def((int)id)) {
            TrophyDef *d = &defs[def_count++];
            d->id = (int)id;
            d->grade = values[kGrade] ? grade_from_text(values[kGrade]) : 0;
            d->hidden = values[kHidden] && strchr("sSyY1tTvV", values[kHidden][0]) && values[kHidden][0];
            d->name = values[kName];
            values[kName] = NULL;
            if (values[kDetail] && *values[kDetail]) {
                d->detail = values[kDetail];
                values[kDetail] = NULL;
            }
            const char *icon = values[kIcon];
            if (!icon_path[id] && icon && *icon && !strpbrk(icon, "/\\") && !strstr(icon, "..")) {
                char ipath[760];
                snprintf(ipath, sizeof(ipath), "%s/%s", dir, icon);
                struct stat st;
                if (stat(ipath, &st) == 0 && st.st_size > 0) set_icon((int)id, ipath);
            }
        }
        for (int c = 0; c < kColumns; ++c) free(values[c]);
    }
    free(data);
    return def_count;
}

/* Names in the game's language (BB_LANGUAGE: TROP_<lang>.ESFM), else TROP.ESFM; without the
 * trophy key, the user's list. The pictures come from the TRP either way. */
static void load_definitions(void) {
    char path[700];
    size_t size = 0;
    snprintf(path, sizeof(path), "%s/sce_sys/trophy/trophy00.trp", app0_root);
    unsigned char *trp = app0_root[0] ? read_file(path, &size) : NULL;
    if (!trp)
        sotc_event("TROPHY", SOTC_T("Arquivo de troféus do jogo não encontrado (%s): sem ícones do jogo",
                                    "Game trophy file not found (%s): no game icons"), path);
    uint8_t key[16], comm[16], esfm_key[16];
    const int have_key = trp && trophy_key(key) && np_comm_id(comm);
    if (trp) {
        const int icons = extract_icons(trp, size);
        if (icons) sotc_event("TROPHY", SOTC_T("%d ícones de troféus", "%d trophy icons"), icons);
    }
    /* 1. The player's own list wins over everything. */
    char list[700];
    size_t list_size = 0;
    unsigned char *user_list = find_user_list(list, sizeof(list), &list_size);
    const int from_list = user_list ? load_csv_data(user_list, language_suffix()) : 0;
    if (from_list < 0)
        sotc_event("TROPHY", SOTC_T("Lista de troféus sem as colunas ID e Nome: %s", "Trophy list without ID and Name columns: %s"), list);
    /* 2. The game's own texts, with the player's trophy key. */
    if (have_key && from_list <= 0) {
        AesKey k;
        aes_expand(&k, key);
        aes_encrypt_block(&k, comm, esfm_key);   /* CBC with a zero IV over one block */
        const char *lang = getenv("BB_LANGUAGE");
        char names[2][24];
        snprintf(names[0], sizeof(names[0]), "TROP_%02d.ESFM", lang ? atoi(lang) : 1);
        snprintf(names[1], sizeof(names[1]), "TROP.ESFM");
        for (int i = 0; i < 2 && !def_count; ++i) {
            size_t entry_size;
            const unsigned char *entry = trp_entry(trp, size, names[i], &entry_size);
            char *xml = entry ? esfm_xml(entry, entry_size, esfm_key) : NULL;
            if (xml) parse_trophyconf(xml);
            free(xml);
        }
    }
    free(trp);
    const int custom = find_custom_icons();
    if (custom) sotc_event("TROPHY", SOTC_T("%d ícones personalizados (custom/)", "%d custom trophy icons (custom/)"), custom);
    find_user_icons();
    {
        int icons = 0;
        for (int id = 0; id < TROPHY_MAX; ++id) icons += icon_path[id] != NULL;
        char dir[700];
        icon_dir(dir, sizeof(dir));
        if (!icons)
            sotc_event("TROPHY", SOTC_T("Nenhum ícone de troféu (pasta procurada: %s)", "No trophy icons (folder searched: %s)"), dir);
    }
    if (from_list > 0) {
        sotc_event("TROPHY", SOTC_T("%d troféus da lista %s", "%d trophies from the list %s"), from_list, list);
        return;
    }
    if (def_count) {
        sotc_event("TROPHY", SOTC_T("%d troféus de %s", "%d trophies of %s"), def_count, game_title ? game_title : title);
        return;
    }
    if (have_key)
        sotc_event("TROPHY", "%s", SOTC_T("Não deu para ler os nomes dos troféus (chave de troféus errada?)",
                                          "Could not read the trophy names (wrong trophy key?)"));
    /* 3. The project's guide, in the port's own language (Portuguese or English, like its menus). */
    size_t guide_size = 0;
    unsigned char *guide = find_guide(list, sizeof(list), &guide_size);
    const int guided = guide ? load_csv_data(guide, sotc_event_pt() ? "pt" : "en") : 0;
    if (guided > 0)
        sotc_event("TROPHY", SOTC_T("%d troféus do guia do projeto (%s)", "%d trophies from the project's guide (%s)"),
                   guided, list);
    else
        sotc_event("TROPHY", SOTC_T("Sem lista, chave de troféus nem guia (procurei %s/trophy_list.csv e .txt): troféus só por número",
                                    "No trophy list, key nor guide (looked for %s/trophy_list.csv and .txt): trophies by number only"),
                   runtime_file_user_dir());
}

static void record_path(char *out, size_t size) {
    snprintf(out, size, "%s/trophies/%s.txt", runtime_file_user_dir(), title);
}

/* user/trophies/<TITLE>.txt: one "id<TAB>unix seconds" line per unlock, appended. */
static void load_record(void) {
    char path[700];
    size_t size;
    record_path(path, sizeof(path));
    char *text = (char *)read_file(path, &size);
    for (char *line = text; line && *line;) {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *tab;
        const long id = strtol(line, &tab, 10);
        if (tab != line && id >= 0 && id < TROPHY_MAX && !unlocked_at[id]) {
            const long long when = *tab ? strtoll(tab, NULL, 10) : 0;
            unlocked_at[id] = when > 0 ? when : 1;
        }
        line = next;
    }
    free(text);
}

static void append_record(int id, int64_t when) {
    char path[700], dir[700];
    snprintf(dir, sizeof(dir), "%s/trophies", runtime_file_user_dir());
    mkdir(dir, 0755);
    record_path(path, sizeof(path));
    FILE *f = fopen(path, "a");
    if (!f) {
        sotc_event("TROPHY", SOTC_T("Não deu para gravar %s (%s)", "Could not write %s (%s)"), path, strerror(errno));
        return;
    }
    fprintf(f, "%d\t%lld\n", id, (long long)when);
    fclose(f);
}

static const TrophyDef *find_def(int id) {
    for (int i = 0; i < def_count; ++i)
        if (defs[i].id == id) return &defs[i];
    return NULL;
}

/* Called with trophy_lock held. */
static void push_list(void) {
    if (!bbgpu_trophy_list) return;
    BbTrophyRow rows[TROPHY_MAX];
    int n = 0;
    if (def_count) {
        for (int i = 0; i < def_count; ++i)
            rows[n++] = (BbTrophyRow){defs[i].id, defs[i].grade, defs[i].hidden, unlocked_at[defs[i].id],
                                      defs[i].name, defs[i].detail, icon_path[defs[i].id]};
    } else {
        for (int id = 0; id < TROPHY_MAX; ++id)
            if (unlocked_at[id]) rows[n++] = (BbTrophyRow){id, 0, 0, unlocked_at[id], NULL, NULL, icon_path[id]};
    }
    bbgpu_trophy_list(rows, n, game_title);
}

/* The time zone the unlock dates are shown in (the overlay converts with the Win32 zone; under
 * Wine/Proton it comes from the host). Logged once to explain wrong dates. */
static void log_zone(void) {
#ifdef _WIN32
    TIME_ZONE_INFORMATION tz;
    const DWORD state = GetTimeZoneInformation(&tz);
    char name[96] = "";
    WideCharToMultiByte(CP_UTF8, 0, tz.StandardName, -1, name, (int)sizeof(name), NULL, NULL);
    const long win = -(long)tz.Bias - (state == TIME_ZONE_ID_DAYLIGHT ? (long)tz.DaylightBias : 0);
    const char *tz_env = getenv("TZ");
    sotc_event("TROPHY", SOTC_T("Fuso horário: %s (UTC%+ld min; C: UTC%+ld min; TZ=%s)",
                                "Time zone: %s (UTC%+ld min; C: UTC%+ld min; TZ=%s)"),
               name[0] ? name : "?", win, compat_utc_offset(time(NULL)) / 60, tz_env ? tz_env : "");
#endif
}

/* Called with trophy_lock held. */
static void ensure_loaded(void) {
    if (loaded) return;
    loaded = 1;
    log_zone();
    load_definitions();
    load_record();
    int count = 0;
    for (int id = 0; id < TROPHY_MAX; ++id) count += unlocked_at[id] != 0;
    if (count) sotc_event("TROPHY", SOTC_T("%d troféus já desbloqueados", "%d trophies already unlocked"), count);
    push_list();
}

void runtime_trophy_configure(const char *app0, const char *title_id) {
    pthread_mutex_lock(&trophy_lock);
    if (app0) copy_str(app0_root, sizeof(app0_root), app0);
    if (title_id && *title_id) copy_str(title, sizeof(title), title_id);
    pthread_mutex_unlock(&trophy_lock);
}

/* The overlay may start after the first unlock call: sends the list again when asked. */
void runtime_trophy_refresh(void) {
    pthread_mutex_lock(&trophy_lock);
    ensure_loaded();
    push_list();
    pthread_mutex_unlock(&trophy_lock);
}

/* Called with trophy_lock held: records, logs and announces a new trophy. */
static void announce(int id, int64_t when) {
    unlocked_at[id] = when;
    append_record(id, when);
    const TrophyDef *d = find_def(id);
    if (d && d->name)
        sotc_event("TROPHY", SOTC_T("Troféu desbloqueado: %s (%d)", "Trophy unlocked: %s (%d)"), d->name, id);
    else
        sotc_event("TROPHY", SOTC_T("Troféu desbloqueado: nº %d", "Trophy unlocked: #%d"), id);
    if (!bbgpu_trophy_toast) return;
    int unlocked = 0;
    for (int i = 0; i < TROPHY_MAX; ++i) unlocked += unlocked_at[i] != 0;
    const BbTrophyToast toast = {id, d ? d->grade : 0, d ? d->name : NULL, d ? d->detail : NULL,
                                 icon_path[id], unlocked, def_count};
    bbgpu_trophy_toast(&toast, TROPHY_TOAST_MS);
}

int runtime_trophy_unlock(int id) {
    int platinum = -1;
    pthread_mutex_lock(&trophy_lock);
    ensure_loaded();
    if (id >= 0 && id < TROPHY_MAX && !unlocked_at[id]) {
        announce(id, (int64_t)time(NULL));
        /* The platinum: every other trophy of the list is unlocked. */
        const TrophyDef *plat = NULL;
        int missing = 0;
        for (int i = 0; i < def_count; ++i) {
            if (defs[i].grade == 'P') plat = &defs[i];
            else missing += !unlocked_at[defs[i].id];
        }
        if (plat && !missing && !unlocked_at[plat->id]) {
            platinum = plat->id;
            announce(platinum, (int64_t)time(NULL));
        }
        push_list();
    }
    pthread_mutex_unlock(&trophy_lock);
    return platinum;
}
