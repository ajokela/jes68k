#include "jes68k_saves.h"
#include "jes68k_ti.h"
#include "jes68k_genesis_boot.h"
#include "jes68k_ti_boot.h"

#include <string.h>

#define WORDS_PER_LOOK 16u

static uint8_t g_image[JES68K_GEN_RAM_SIZE]; /* the RAM as it was seen last; what goes to the card */

#define SUM_START 0xCBF29CE484222325u
static uint64_t sum_add(uint64_t s, const uint8_t *p, uint32_t n) { /* FNV-1a */
    for (uint32_t i = 0u; i < n; i++) s = (s ^ p[i]) * 0x100000001B3u;
    return s;
}

static uint32_t word_at(uint32_t off) { return genesis_be32(&g_image[off]); }
static void set_word(uint32_t off, uint32_t w) { for (uint32_t i = 0u; i < 4u; i++) g_image[off + i] = (uint8_t)(w >> (24u - 8u * i)); }

/* An FPGA that has stopped answering reads as FF everywhere: that must never become a save */
static bool magic_is(const jes68k_ipc_hal_t *ipc, uint32_t magic) { /* both layouts have it at the same address */
    uint32_t w = 0u;
    return jes68k_ipc_read_word(ipc, JES68K_GEN_PARAM_ADDR, &w) == 0 && w == magic;
}
static bool game_is_there(const jes68k_ipc_hal_t *ipc) { return magic_is(ipc, JES68K_GEN_PARAM_MAGIC); }

/* 0 = read, 1 = no such file, < 0 = can't be read. *sum: its size and contents in one number, never 0 */
static int sum_file(const jes68k_fat32_t *fs, const char *path, uint64_t *sum) {
    jes68k_fat32_file_t f;
    static uint8_t part[512]; /* not on the small stack */
    int rc = jes68k_fat32_open(fs, path, &f);
    if (rc != 0) return rc == -3 ? 1 : -1;
    *sum = sum_add(SUM_START, NULL, 0u);
    for (uint32_t left = f.size_bytes; left > 0u;) {
        int32_t n = jes68k_fat32_read(fs, &f, part, sizeof(part));
        if (n <= 0) return -1;
        *sum = sum_add(*sum, part, (uint32_t)n);
        left -= (uint32_t)n;
    }
    return 0;
}

static void make_path(const genesis_header_t *h, char path[40]) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = strlen(JES68K_SAVES_DIR), end = n + 4u;
    memcpy(path, JES68K_SAVES_DIR, n);
    for (const char *c = h->title; *c && n < end; c++) {
        char u = (*c >= 'a' && *c <= 'z') ? (char)(*c - 'a' + 'A') : *c;
        if ((u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9')) path[n++] = u;
    }
    while (n < end) path[n++] = '_'; /* a Japanese title has no letters */
    for (int i = 3; i >= 0; i--) path[n++] = hex[(h->checksum >> (4 * i)) & 15u];
    memcpy(&path[n], ".SRM", 5u);
}

/* ---- TI calculators ---- */

_Static_assert(JES68K_TI_PARAM_ADDR == JES68K_GEN_PARAM_ADDR, "one look tells what is in SDRAM");

/* The file, in sectors of 512 bytes:
 *   0       what it is, for which software, and the list of blocks in it
 *   1, 2    for each 64 KB block four words, a bit for each of its sectors that is not empty (all FF)
 *   3 ...   those sectors, in the order of their addresses
 *   last    a number made from everything before it
 * TI's software formats 2.6 MB at its first start and leaves almost all of it empty: that takes 25 KB here. */
#define SECTOR       512u
#define TI_VERSION   1u
#define TI_BLOCK     JES68K_TI_FLASH_BLOCK
#define TI_PER_BLOCK (TI_BLOCK / SECTOR)
#define TI_FRONT     3u
#define TI_MARK      "JES-68K TI FLASH"
#define TI_MARK_LEN  16u

static bool ti_param(const jes68k_ipc_hal_t *ipc, uint32_t n, uint32_t *w) { return jes68k_ipc_read_word(ipc, JES68K_TI_PARAM_ADDR + 4u * n, w) == 0; }

/* The changes counted so far; false when no calculator answers */
static bool ti_count(const jes68k_ipc_hal_t *ipc, uint32_t *count) {
    return ti_param(ipc, JES68K_TI_PARAM_COUNT, count) && magic_is(ipc, JES68K_TI_PARAM_MAGIC);
}

static void put_words(uint8_t *out, const uint32_t *w, uint32_t n) { for (uint32_t i = 0u; i < 4u * n; i++) out[i] = (uint8_t)(w[i / 4u] >> (24u - 8u * (i % 4u))); }
static bool listed(const jes68k_saves_t *s, uint32_t block) { return ((s->blocks[block / 32u] >> (block % 32u)) & 1u) != 0u; }

/* The first sector says all of this and nothing else, so it is right or wrong as a whole */
static void ti_head(const jes68k_saves_t *s, uint8_t out[SECTOR]) {
    const uint32_t w[5] = { TI_VERSION, s->file[0], s->file[1], s->blocks[0], s->blocks[1] };
    memset(out, 0, SECTOR);
    memcpy(out, TI_MARK, TI_MARK_LEN);
    put_words(out + TI_MARK_LEN, w, 5u);
}

static uint32_t ti_size(const jes68k_saves_t *s) {
    uint32_t n = TI_FRONT + 1u;
    for (uint32_t b = 0u; b < 64u; b++) for (uint32_t i = 0u; i < 4u && listed(s, b); i++) n += (uint32_t)__builtin_popcount(s->used[b][i]);
    return n * SECTOR;
}

/* Address of the n-th sector that is kept */
static uint32_t ti_sector(const jes68k_saves_t *s, uint32_t n) {
    for (uint32_t b = 0u; b < 64u; b++) {
        for (uint32_t i = 0u; i < 4u && listed(s, b); i++) {
            uint32_t bits = s->used[b][i];
            const uint32_t here = (uint32_t)__builtin_popcount(bits);
            if (n >= here) { n -= here; continue; }
            while (n-- > 0u) bits &= bits - 1u;
            return JES68K_TI_FLASH_ADDR + b * TI_BLOCK + (32u * i + (uint32_t)__builtin_ctz(bits)) * SECTOR;
        }
    }
    return JES68K_TI_FLASH_ADDR;
}

static bool ti_begin(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, uint32_t now_ms) {
    static const char name[4][5] = { "TI92", "TI89", "T89T", "V200" };
    static const char hex[] = "0123456789ABCDEF";
    uint32_t model = 0u;
    if (!ti_param(ipc, 2u, &model) || !ti_param(ipc, JES68K_TI_PARAM_FILE, &s->file[0]) || !ti_param(ipc, JES68K_TI_PARAM_FILE + 1u, &s->file[1])) return false;
    size_t n = strlen(JES68K_SAVES_TI_DIR);
    memcpy(s->path, JES68K_SAVES_TI_DIR, n);
    memcpy(&s->path[n], name[model & 3u], 4u);
    n += 4u;
    for (int i = 3; i >= 0; i--) s->path[n++] = hex[(s->file[1] >> (4 * i)) & 15u];
    memcpy(&s->path[n], ".FLS", 5u);
    s->ti      = true;
    s->next_ms = now_ms + JES68K_SAVES_STILL_MS;
    s->active  = true;
    return true;
}

static int ti_restore(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, const jes68k_fat32_t *fs, uint64_t whole) {
    static uint8_t part[SECTOR], want[SECTOR];
    jes68k_fat32_file_t f;
    if (jes68k_fat32_open(fs, s->path, &f) != 0 || jes68k_fat32_read(fs, &f, part, SECTOR) != (int32_t)SECTOR) return -1;
    s->blocks[0] = genesis_be32(&part[28]);
    s->blocks[1] = genesis_be32(&part[32]);
    ti_head(s, want);
    if (memcmp(part, want, SECTOR) != 0) return -1;
    uint64_t sum = sum_add(SUM_START, part, SECTOR);
    for (uint32_t b = 0u; b < 64u; b++) {
        if (b % 32u == 0u) {
            if (jes68k_fat32_read(fs, &f, part, SECTOR) != (int32_t)SECTOR) return -1;
            sum = sum_add(sum, part, SECTOR);
        }
        for (uint32_t i = 0u; i < 4u; i++) {
            s->used[b][i] = genesis_be32(&part[16u * (b % 32u) + 4u * i]);
            if (s->used[b][i] != 0u && !listed(s, b)) return -1;
        }
    }
    if (f.size_bytes != ti_size(s)) return -1;
    for (uint32_t n = 0u; n < 64u * TI_PER_BLOCK; n++) {
        const uint32_t b = n / TI_PER_BLOCK, in = n % TI_PER_BLOCK, at = JES68K_TI_FLASH_ADDR + n * SECTOR;
        uint32_t back = 0u;
        if (!listed(s, b)) continue;
        if ((s->used[b][in / 32u] >> (in % 32u)) & 1u) {
            if (jes68k_fat32_read(fs, &f, part, SECTOR) != (int32_t)SECTOR) return -1;
            sum = sum_add(sum, part, SECTOR);
        } else if (jes68k_ti_loaded_empty(n * SECTOR)) {
            continue;
        } else {
            memset(part, 0xFF, SECTOR);
        }
        jes68k_ipc_set_addr(ipc, at);
        jes68k_ipc_write_stream(ipc, part, SECTOR);
        if (jes68k_ipc_read_word(ipc, at, &back) != 0 || back != genesis_be32(part)) return -1;
    }
    const uint32_t end[2] = { (uint32_t)(sum >> 32), (uint32_t)sum };
    memset(want, 0, SECTOR);
    put_words(want, end, 2u);
    if (jes68k_fat32_read(fs, &f, part, SECTOR) != (int32_t)SECTOR || memcmp(part, want, SECTOR) != 0) return -1;
    put_words(want, s->blocks, 2u);
    jes68k_ipc_set_addr(ipc, JES68K_TI_PARAM_ADDR + 4u * JES68K_TI_PARAM_CHANGED);
    jes68k_ipc_write_stream(ipc, want, 8u);
    s->known = whole;
    return 1;
}

typedef struct { const jes68k_saves_t *s; const jes68k_ipc_hal_t *ipc; uint64_t sum; bool complete; } ti_source_t;

/* Reads the flash memory while the calculator runs. A change in the meantime makes the copy worthless. */
static int ti_fill(void *ctx, uint32_t offset, uint8_t out[512]) {
    ti_source_t *t = (ti_source_t *)ctx;
    const uint32_t n = offset / SECTOR;
    uint32_t count = 0u;
    if (n == 0u) {
        ti_head(t->s, out);
        t->sum = SUM_START;
    } else if (n < TI_FRONT) {
        memset(out, 0, SECTOR);
        for (uint32_t b = 0u; b < 32u; b++) if (listed(t->s, 32u * (n - 1u) + b)) put_words(out + 16u * b, t->s->used[32u * (n - 1u) + b], 4u);
    } else if (offset + SECTOR < t->s->size) {
        jes68k_ipc_read_stream(t->ipc, ti_sector(t->s, n - TI_FRONT), out, SECTOR);
    } else {
        const uint32_t end[2] = { (uint32_t)(t->sum >> 32), (uint32_t)t->sum };
        memset(out, 0, SECTOR);
        put_words(out, end, 2u);
    }
    if (!ti_count(t->ipc, &count) || count != t->s->count) return -1;
    t->sum      = sum_add(t->sum, out, SECTOR);
    t->complete = offset + SECTOR >= t->s->size;
    return 0;
}

static bool ti_look(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc) {
    uint32_t count = 0u;
    if (!ti_count(ipc, &count)) return false;
    s->moved = count != s->count;
    s->count = count;
    s->dirty = count != s->stored;
    return s->dirty;
}

/* Starts with the next block that has changed since it was looked at; false = there is none */
static bool ti_next_block(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc) {
    static uint8_t no[4u * 64u];
    jes68k_ipc_read_stream(ipc, JES68K_TI_PARAM_ADDR + 4u * JES68K_TI_PARAM_BLOCK_NO, no, sizeof(no));
    for (uint32_t b = 0u; b < 64u; b++) {
        const uint32_t w = genesis_be32(&no[4u * b]);
        if (w == s->seen[b] || w == 0xFFFFFFFFu) continue; /* FFFFFFFF: nobody answers any more */
        s->block  = b;
        s->number = w;
        s->sector = 0u;
        memset(s->bits, 0, sizeof(s->bits));
        s->scan   = true;
        return true;
    }
    return false;
}

/* Which sectors of the block are not empty: one at a time, 2 ms */
static void ti_scan(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc) {
    static uint8_t part[SECTOR];
    uint32_t i = 0u, w = 0u;
    jes68k_ipc_read_stream(ipc, JES68K_TI_FLASH_ADDR + s->block * TI_BLOCK + s->sector * SECTOR, part, SECTOR);
    while (i < SECTOR && part[i] == 0xFFu) i++;
    if (i < SECTOR) s->bits[s->sector / 32u] |= 1u << (s->sector % 32u);
    if (++s->sector < TI_PER_BLOCK) return;
    s->scan = false;
    if (!ti_param(ipc, JES68K_TI_PARAM_BLOCK_NO + s->block, &w) || w != s->number) return; /* changed meanwhile: again */
    memcpy(s->used[s->block], s->bits, sizeof(s->bits));
    s->seen[s->block] = w;
}

/* ---- both ---- */

bool jes68k_saves_begin(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, uint32_t now_ms) {
    uint8_t  hdr[GENESIS_HEADER_LEN];
    uint32_t w = 0u;
    genesis_header_t h;
    memset(s, 0, sizeof(*s));
    if (magic_is(ipc, JES68K_TI_PARAM_MAGIC)) return ti_begin(s, ipc, now_ms);
    if (!game_is_there(ipc)) return false;
    for (uint32_t i = 0u; i < sizeof(hdr); i++) {
        if (i % 4u == 0u && jes68k_ipc_read_word(ipc, GENESIS_HEADER_ADDR + i, &w) != 0) return false;
        hdr[i] = (uint8_t)(w >> (24u - 8u * (i % 4u)));
    }
    if (!genesis_parse_header(hdr, &h) || !jes68k_genesis_ram_usable(&h)) return false;
    make_path(&h, s->path);
    s->size  = h.ram_last - JES68K_GEN_RAM_CART_BASE + 1u;
    s->first = (h.ram_first - JES68K_GEN_RAM_CART_BASE) & ~3u;
    memset(g_image, 0xFF, sizeof(g_image));
    for (uint32_t off = s->first; off < s->size; off += 4u) {
        if (jes68k_ipc_read_word(ipc, JES68K_GEN_RAM_ADDR + off, &w) != 0) return false;
        set_word(off, w);
    }
    s->pos     = s->size;
    s->next_ms = now_ms + JES68K_SAVES_STILL_MS;
    s->active  = true;
    return true;
}

int jes68k_saves_restore(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, const jes68k_fat32_t *fs) {
    jes68k_fat32_file_t f;
    uint64_t sum = 0u;
    int rc = sum_file(fs, s->path, &sum);
    if (rc < 0) return -1;
    (void)jes68k_fat32_find_free(fs, &s->near); /* may take a while on a full card, and here nobody plays yet */
    if (rc == 1) return 0;
    if (s->ti) return ti_restore(s, ipc, fs, sum);
    if (jes68k_fat32_open(fs, s->path, &f) != 0) return -1;
    uint32_t size = f.size_bytes < s->size ? f.size_bytes : s->size;
    /* All of it before anything is changed */
    if (f.size_bytes == 0u || jes68k_fat32_read(fs, &f, g_image, size) != (int32_t)size) return -1;
    jes68k_ipc_set_addr(ipc, JES68K_GEN_RAM_ADDR);
    jes68k_ipc_write_stream(ipc, g_image, (s->size + 3u) & ~3u);
    for (uint32_t off = s->first; off < s->size; off += 4u) {
        uint32_t w = 0u;
        if (jes68k_ipc_read_word(ipc, JES68K_GEN_RAM_ADDR + off, &w) != 0 || w != word_at(off)) return -1;
    }
    s->known = sum;
    return 1;
}

/* One word of the look; false when the FPGA does not answer */
static bool look_word(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc) {
    uint32_t w = 0u;
    if (jes68k_ipc_read_word(ipc, JES68K_GEN_RAM_ADDR + s->pos, &w) != 0) return false;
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

bool jes68k_saves_look(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, uint32_t now_ms) {
    if (!s->active) return false;
    if (s->ti) {
        if (s->scan) { ti_scan(s, ipc); return false; }
        if ((int32_t)(now_ms - s->next_ms) < 0) return false;
        s->next_ms = now_ms + JES68K_SAVES_STILL_MS;
        if (!ti_look(s, ipc) || s->moved) return false;
        if (!ti_next_block(s, ipc)) return true;
        s->next_ms = now_ms; /* after this block at once the next one */
        return false;
    }
    if (s->pos >= s->size) {
        if ((int32_t)(now_ms - s->next_ms) < 0) return false;
        s->pos   = s->first;
        s->moved = false;
    }
    for (uint32_t i = 0u; i < WORDS_PER_LOOK && s->pos < s->size; i++) {
        if (!look_word(s, ipc)) { s->pos = s->size; s->next_ms = now_ms + JES68K_SAVES_STILL_MS; return false; }
    }
    if (s->pos < s->size) return false;
    s->next_ms = now_ms + JES68K_SAVES_STILL_MS;
    return s->dirty && !s->moved; /* the same as a second ago */
}

bool jes68k_saves_count(const jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, uint32_t *count) {
    return s->active && s->ti && ti_count(ipc, count);
}

bool jes68k_saves_look_all(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, void (*idle)(void *ctx), void *ctx) {
    if (!s->active) return false;
    if (s->ti) {
        s->scan = false;
        if (!ti_look(s, ipc)) return false;
        for (uint32_t n = 0u; n < 64u && ti_next_block(s, ipc); n++) {
            while (s->scan) { ti_scan(s, ipc); if (idle) idle(ctx); }
        }
        return ti_look(s, ipc) && !s->moved;
    }
    for (s->pos = s->first; s->pos < s->size;) if (!look_word(s, ipc)) break;
    s->pos = s->size;
    return s->dirty;
}

void jes68k_saves_wait(jes68k_saves_t *s, uint32_t now_ms) {
    s->retry_ms = s->retry_ms == 0u ? JES68K_SAVES_RETRY_MS : (s->retry_ms < 16u * JES68K_SAVES_RETRY_MS) ? 2u * s->retry_ms : s->retry_ms;
    s->next_ms  = now_ms + s->retry_ms;
}

static int from_image(void *ctx, uint32_t offset, uint8_t out_512[512]) {
    (void)ctx;
    for (uint32_t i = 0u; i < 512u; i++) out_512[i] = (offset + i < JES68K_GEN_RAM_SIZE) ? g_image[offset + i] : 0xFFu;
    return 0;
}

int jes68k_saves_store(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, const jes68k_fat32_t *fs, jes68k_block_write_fn write_sector, uint32_t now_ms) {
    ti_source_t flash = { .s = s, .ipc = ipc };
    /* What a file with the same contents would have; a calculator's is not known before it is written */
    const uint64_t mine = s->ti ? 0u : sum_add(SUM_START, g_image, s->size);
    char *const ext = &s->path[strlen(s->path) - 4u];
    int  rc = JES68K_SAVES_ERR_NAMES;
    bool there = false;
    memcpy(ext, s->ti ? ".FLS" : ".SRM", 4u);
    s->beside = false;
    if (s->ti) {
        if (!ti_param(ipc, JES68K_TI_PARAM_CHANGED, &s->blocks[0]) || !ti_param(ipc, JES68K_TI_PARAM_CHANGED + 1u, &s->blocks[1])) {
            jes68k_saves_wait(s, now_ms);
            return JES68K_FATW_ERR_FILL;
        }
        s->size = ti_size(s);
    }
    for (char n = '1'; n <= '9' + 1; n++) {
        uint64_t sum = 0u;
        const int got = sum_file(fs, s->path, &sum);
        if (got < 0) { rc = JES68K_FATW_ERR_READ; break; }
        there = got == 0 && sum == mine;
        if (got == 0 && s->tried != 0u && sum == s->tried) s->known = sum; /* the last one got there after all, although an error came back */
        if (got == 1 || there || (s->known != 0u && sum == s->known)) { rc = 0; break; }
        if (n > '9') break;
        memcpy(ext, ".NW", 3u); /* somebody else's: leave it, try the next name */
        ext[3]    = n;
        s->beside = true;
    }
    if (rc == 0 && !there) {
        rc = jes68k_fat32_write_file(fs, write_sector, s->path, s->size, s->ti ? ti_fill : from_image, &flash, &s->near);
        if (!s->ti) s->tried = mine;
        else if (flash.complete) s->tried = flash.sum;
    }
    if (rc == JES68K_FATW_ERR_FILL) { /* the calculator has gone on: the next quiet second will do */
        s->next_ms = now_ms + JES68K_SAVES_STILL_MS;
        return rc;
    }
    if (rc != 0) {
        jes68k_saves_wait(s, now_ms);
        return rc;
    }
    s->known    = there ? mine : s->tried;
    s->stored   = s->count;
    s->dirty    = false;
    s->retry_ms = 0u;
    return 0;
}
