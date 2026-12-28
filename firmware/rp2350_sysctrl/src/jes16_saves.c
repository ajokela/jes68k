#include "jes16_saves.h"
#include "jes16_genesis_boot.h"

#include <string.h>

#define WORDS_PER_LOOK 16u

static uint8_t g_image[JES16_GEN_RAM_SIZE]; /* the RAM as it was seen last; what goes to the card */

static uint64_t sum_add(uint64_t s, const uint8_t *p, uint32_t n) { /* FNV-1a */
    for (uint32_t i = 0u; i < n; i++) s = (s ^ p[i]) * 0x100000001B3u;
    return s;
}

static uint32_t word_at(uint32_t off) { return genesis_be32(&g_image[off]); }
static void set_word(uint32_t off, uint32_t w) { for (uint32_t i = 0u; i < 4u; i++) g_image[off + i] = (uint8_t)(w >> (24u - 8u * i)); }

/* An FPGA that has stopped answering reads as FF everywhere: that must never become a save */
static bool game_is_there(const jes16_ipc_hal_t *ipc) {
    uint32_t w = 0u;
    return jes16_ipc_read_word(ipc, JES16_GEN_PARAM_ADDR, &w) == 0 && w == JES16_GEN_PARAM_MAGIC;
}

/* 0 = read, 1 = no such file, < 0 = can't be read. *sum: its size and contents in one number, never 0 */
static int sum_file(const jes16_fat32_t *fs, const char *path, uint64_t *sum) {
    jes16_fat32_file_t f;
    static uint8_t part[512]; /* not on the small stack */
    int rc = jes16_fat32_open(fs, path, &f);
    if (rc == -3) { /* not found; but then the card must have answered: the root folder can be read */
        jes16_fat32_dirent_t e;
        uint32_t n = 0u;
        return jes16_fat32_listdir(fs, "/", &e, 1u, &n) == 0 ? 1 : -1;
    }
    if (rc != 0) return -1;
    *sum = sum_add(0xCBF29CE484222325u, NULL, 0u);
    for (uint32_t left = f.size_bytes; left > 0u;) {
        int32_t n = jes16_fat32_read(fs, &f, part, sizeof(part));
        if (n <= 0) return -1;
        *sum = sum_add(*sum, part, (uint32_t)n);
        left -= (uint32_t)n;
    }
    return 0;
}

static void make_path(const genesis_header_t *h, char path[40]) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = strlen(JES16_SAVES_DIR), end = n + 4u;
    memcpy(path, JES16_SAVES_DIR, n);
    for (const char *c = h->title; *c && n < end; c++) {
        char u = (*c >= 'a' && *c <= 'z') ? (char)(*c - 'a' + 'A') : *c;
        if ((u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9')) path[n++] = u;
    }
    while (n < end) path[n++] = '_'; /* a Japanese title has no letters */
    for (int i = 3; i >= 0; i--) path[n++] = hex[(h->checksum >> (4 * i)) & 15u];
    memcpy(&path[n], ".SRM", 5u);
}

bool jes16_saves_begin(jes16_saves_t *s, const jes16_ipc_hal_t *ipc, uint32_t now_ms) {
    uint8_t  hdr[GENESIS_HEADER_LEN];
    uint32_t w = 0u;
    genesis_header_t h;
    memset(s, 0, sizeof(*s));
    if (!game_is_there(ipc)) return false;
    for (uint32_t i = 0u; i < sizeof(hdr); i++) {
        if (i % 4u == 0u && jes16_ipc_read_word(ipc, GENESIS_HEADER_ADDR + i, &w) != 0) return false;
        hdr[i] = (uint8_t)(w >> (24u - 8u * (i % 4u)));
    }
    if (!genesis_parse_header(hdr, &h) || !jes16_genesis_ram_usable(&h)) return false;
    make_path(&h, s->path);
    s->size  = h.ram_last - JES16_GEN_RAM_CART_BASE + 1u;
    s->first = (h.ram_first - JES16_GEN_RAM_CART_BASE) & ~3u;
    memset(g_image, 0xFF, sizeof(g_image));
    for (uint32_t off = s->first; off < s->size; off += 4u) {
        if (jes16_ipc_read_word(ipc, JES16_GEN_RAM_ADDR + off, &w) != 0) return false;
        set_word(off, w);
    }
    s->pos     = s->size;
    s->next_ms = now_ms + JES16_SAVES_STILL_MS;
    s->active  = true;
    return true;
}

int jes16_saves_restore(jes16_saves_t *s, const jes16_ipc_hal_t *ipc, const jes16_fat32_t *fs) {
    jes16_fat32_file_t f;
    uint64_t sum = 0u;
    int rc = sum_file(fs, s->path, &sum);
    if (rc < 0) return -1;
    (void)jes16_fat32_find_free(fs, &s->near); /* may take a while on a full card, and here nobody plays yet */
    if (rc == 1) return 0;
    if (jes16_fat32_open(fs, s->path, &f) != 0) return -1;
    uint32_t size = f.size_bytes < s->size ? f.size_bytes : s->size;
    /* All of it before anything is changed */
    if (f.size_bytes == 0u || jes16_fat32_read(fs, &f, g_image, size) != (int32_t)size) return -1;
    jes16_ipc_set_addr(ipc, JES16_GEN_RAM_ADDR);
    jes16_ipc_write_stream(ipc, g_image, (s->size + 3u) & ~3u);
    for (uint32_t off = s->first; off < s->size; off += 4u) {
        uint32_t w = 0u;
        if (jes16_ipc_read_word(ipc, JES16_GEN_RAM_ADDR + off, &w) != 0 || w != word_at(off)) return -1;
    }
    s->known = sum;
    return 1;
}

/* One word of the look; false when the FPGA does not answer */
static bool look_word(jes16_saves_t *s, const jes16_ipc_hal_t *ipc) {
    uint32_t w = 0u;
    if (jes16_ipc_read_word(ipc, JES16_GEN_RAM_ADDR + s->pos, &w) != 0) return false;
    if (w == word_at(s->pos)) {
        s->pos += 4u;
        return true;
    }
    if (!game_is_there(ipc)) return false;
    set_word(s->pos, w);
    s->moved = true;
    s->dirty = true;
    s->pos += 4u;
    return true;
}

bool jes16_saves_look(jes16_saves_t *s, const jes16_ipc_hal_t *ipc, uint32_t now_ms) {
    if (!s->active) return false;
    if (s->pos >= s->size) {
        if ((int32_t)(now_ms - s->next_ms) < 0) return false;
        s->pos   = s->first;
        s->moved = false;
    }
    for (uint32_t i = 0u; i < WORDS_PER_LOOK && s->pos < s->size; i++) {
        if (!look_word(s, ipc)) { s->pos = s->size; s->next_ms = now_ms + JES16_SAVES_STILL_MS; return false; }
    }
    if (s->pos < s->size) return false;
    s->next_ms = now_ms + JES16_SAVES_STILL_MS;
    return s->dirty && !s->moved; /* the same as a second ago */
}

bool jes16_saves_look_all(jes16_saves_t *s, const jes16_ipc_hal_t *ipc) {
    if (!s->active) return false;
    for (s->pos = s->first; s->pos < s->size;) if (!look_word(s, ipc)) break;
    s->pos = s->size;
    return s->dirty;
}

void jes16_saves_wait(jes16_saves_t *s, uint32_t now_ms) {
    s->retry_ms = s->retry_ms == 0u ? JES16_SAVES_RETRY_MS : (s->retry_ms < 16u * JES16_SAVES_RETRY_MS) ? 2u * s->retry_ms : s->retry_ms;
    s->next_ms  = now_ms + s->retry_ms;
}

static int from_image(void *ctx, uint32_t offset, uint8_t out_512[512]) {
    (void)ctx;
    for (uint32_t i = 0u; i < 512u; i++) out_512[i] = (offset + i < JES16_GEN_RAM_SIZE) ? g_image[offset + i] : 0xFFu;
    return 0;
}

int jes16_saves_store(jes16_saves_t *s, const jes16_fat32_t *fs, jes16_block_write_fn write_sector, uint32_t now_ms) {
    const uint64_t mine = sum_add(0xCBF29CE484222325u, g_image, s->size);
    char *const ext = &s->path[strlen(s->path) - 4u];
    int  rc = JES16_SAVES_ERR_NAMES;
    bool there = false;
    memcpy(ext, ".SRM", 4u);
    s->beside = false;
    for (char n = '1'; n <= '9' + 1; n++) {
        uint64_t sum = 0u;
        const int got = sum_file(fs, s->path, &sum);
        if (got < 0) { rc = JES16_FATW_ERR_READ; break; }
        there = got == 0 && sum == mine;
        if (got == 1 || there || (s->known != 0u && sum == s->known)) { rc = 0; break; }
        if (n > '9') break;
        memcpy(ext, ".NW", 3u); /* somebody else's: leave it, try the next name */
        ext[3]    = n;
        s->beside = true;
    }
    if (rc == 0 && !there) rc = jes16_fat32_write_file(fs, write_sector, s->path, s->size, from_image, NULL, &s->near);
    if (rc != 0) {
        jes16_saves_wait(s, now_ms);
        return rc;
    }
    s->known    = mine;
    s->dirty    = false;
    s->retry_ms = 0u;
    return 0;
}
