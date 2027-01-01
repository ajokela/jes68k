#include "jes68k_ti.h"

#include <stdio.h>
#include <string.h>

#define ERR_READ   (-2)
#define ERR_SDRAM  (-3)
#define ERR_KIND   (-7)

#define OS_OFFSET  0x12000u /* the operating system's place in flash memory */
#define PART_LEN   78u      /* header of each part of an upgrade file */
#define BLOCKS     (JES68K_TI_FLASH_MAX / JES68K_TI_FLASH_BLOCK)

enum { TI92P, TI89, TI89T, V200 };
static const struct { uint32_t base, size, id; } k_model[4] = { /* the number each model carries in its block */
    { 0x400000u, 2u << 20, 1u }, { 0x200000u, 2u << 20, 3u }, { 0x800000u, 4u << 20, 9u }, { 0x200000u, 4u << 20, 8u } };

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void put32(uint8_t *p, uint32_t v) { for (uint32_t i = 0u; i < 4u; i++) p[i] = (uint8_t)(v >> (24u - 8u * i)); }

/* ---------------------------------------------------------------- the file, read once from front to back */
typedef struct {
    const jes68k_fat32_t   *fs;
    const jes68k_ipc_hal_t *ipc;
    jes68k_fat32_file_t     f;
    uint64_t               sum;              /* of everything read: FNV-1a */
    uint32_t               first[BLOCKS];    /* first word of each 64 KB block, to check the SDRAM at the end */
    bool                   bad_sdram;
    uint32_t               shown;
} load_t;

static uint8_t g_part[1024]; /* too large for the stack of the RP2350 */

static bool take(load_t *l, uint32_t n) {
    if (jes68k_fat32_read(l->fs, &l->f, g_part, n) != (int32_t)n) return false;
    for (uint32_t i = 0u; i < n; i++) l->sum = (l->sum ^ g_part[i]) * 0x100000001B3u;
    return true;
}
static uint32_t left(const load_t *l) { return l->f.size_bytes - l->f.pos_bytes; }

static uint32_t g_used[JES68K_TI_FLASH_MAX / 512u / 32u]; /* a bit for each 512 bytes that are not all FF */
static void mark_used(uint32_t at) { g_used[at / 512u / 32u] |= 1u << (at / 512u % 32u); }
bool jes68k_ti_loaded_empty(uint32_t at) { return ((g_used[at / 512u / 32u] >> (at / 512u % 32u)) & 1u) == 0u; }

/* n (a multiple of 4) bytes of g_part to at, which SET_ADDR has set; at begins a multiple of 512 or is all FF */
static void put(load_t *l, uint32_t at, uint32_t n) {
    const uint32_t percent = (uint32_t)((uint64_t)at * 100u / JES68K_TI_FLASH_MAX);
    if (at % JES68K_TI_FLASH_BLOCK == 0u) l->first[at / JES68K_TI_FLASH_BLOCK] = be32(g_part);
    for (uint32_t i = 0u; i < n; i++) if (g_part[i] != 0xFFu) { mark_used(at + i); i |= 511u; }
    jes68k_ipc_write_stream(l->ipc, g_part, n);
    if (percent >= l->shown + 5u) {
        char line[24];
        l->shown = percent;
        snprintf(line, sizeof(line), "\r  %3u %%", (unsigned)percent);
        jes68k_ipc_tty_puts(l->ipc, line);
    }
}
static void put_empty(load_t *l, uint32_t from, uint32_t to) { /* what was never programmed reads as ones */
    if (from >= to) return;
    memset(g_part, 0xFF, sizeof(g_part));
    jes68k_ipc_set_addr(l->ipc, JES68K_TI_FLASH_ADDR + from);
    while (from < to) { /* up to the next multiple of the buffer first, so that every block begins with one */
        uint32_t n = (uint32_t)sizeof(g_part) - from % (uint32_t)sizeof(g_part);
        if (n > to - from) n = to - from;
        put(l, from, n);
        from += n;
    }
}
static bool put_file(load_t *l, uint32_t at, uint32_t n) { /* at: a multiple of the buffer */
    jes68k_ipc_set_addr(l->ipc, JES68K_TI_FLASH_ADDR + at);
    while (n > 0u) {
        const uint32_t k = n < sizeof(g_part) ? n : (uint32_t)sizeof(g_part);
        if (!take(l, k)) return false;
        for (uint32_t i = k; i % 4u != 0u; i++) g_part[i] = 0xFFu;
        put(l, at, (k + 3u) & ~3u);
        at += k; n -= k;
    }
    return true;
}

/* ---------------------------------------------------------------- the same memory afterwards, at any even address */
static uint32_t word(load_t *l, uint32_t at) {
    uint32_t w = 0u;
    if (jes68k_ipc_read_word(l->ipc, JES68K_TI_FLASH_ADDR + at, &w) != 0) l->bad_sdram = true;
    return w;
}
static uint32_t get32(load_t *l, uint32_t at) { return (at & 2u) ? (word(l, at - 2u) << 16) | (word(l, at + 2u) >> 16) : word(l, at); }
static uint32_t get16(load_t *l, uint32_t at) { return (at & 2u) ? word(l, at - 2u) & 0xFFFFu : word(l, at) >> 16; }
static void patch(load_t *l, uint32_t at, const uint8_t *p, uint32_t n) {
    for (uint32_t w = at & ~3u; w < at + n; w += 4u) {
        uint8_t b[4];
        put32(b, word(l, w));
        for (uint32_t i = 0u; i < 4u; i++) if (w + i >= at && w + i < at + n) b[i] = p[w + i - at];
        if (w % JES68K_TI_FLASH_BLOCK == 0u) l->first[w / JES68K_TI_FLASH_BLOCK] = be32(b);
        mark_used(w);
        jes68k_ipc_set_addr(l->ipc, JES68K_TI_FLASH_ADDR + w);
        jes68k_ipc_write_stream(l->ipc, b, 4u);
    }
}
static void write_machine_block(load_t *l, uint32_t model, uint32_t at) {
    static const uint8_t rev[4] = { 2u, 1u, 2u, 1u }; /* revision of the machine, version of its start-up code */
    uint8_t b[26] = { 0u, 24u };
    put32(b + 2u, k_model[model].id);
    for (uint32_t i = 0u; i < 4u; i++) put32(b + 6u + 4u * i, rev[i]);
    put32(b + 22u, model == TI89T ? 3u : 2u);
    patch(l, at, b, sizeof(b));
    put32(b, k_model[model].base + at);
    patch(l, 0x104u, b, 4u);
}

/* The system starts with a header; its vectors follow the mark CC CC CC CC */
static uint32_t system_vectors(load_t *l) {
    uint32_t before = 0u;
    for (uint32_t o = OS_OFFSET; o < OS_OFFSET + 0x404u; o += 4u) {
        const uint32_t w = word(l, o);
        if (o > OS_OFFSET && ((before << 16) | (w >> 16)) == 0xCCCCCCCCu) return o + 2u;
        if (w == 0xCCCCCCCCu && o < OS_OFFSET + 0x400u) return o + 4u;
        before = w;
    }
    return 0u;
}

static bool write_params(const jes68k_ipc_hal_t *ipc, const uint32_t v[JES68K_TI_PARAM_WORDS]) {
    uint8_t b[4u * JES68K_TI_PARAM_WORDS];
    static const uint8_t no_change[4u * (JES68K_TI_PARAM_ALL - JES68K_TI_PARAM_BLOCK_NO)];
    jes68k_ipc_set_addr(ipc, JES68K_TI_PARAM_ADDR + 4u * JES68K_TI_PARAM_BLOCK_NO);
    jes68k_ipc_write_stream(ipc, no_change, (uint32_t)sizeof(no_change));
    for (uint32_t i = 0u; i < JES68K_TI_PARAM_WORDS; i++) put32(b + 4u * i, v[i]);
    jes68k_ipc_set_addr(ipc, JES68K_TI_PARAM_ADDR);
    jes68k_ipc_write_stream(ipc, b, (uint32_t)sizeof(b));
    for (uint32_t i = 0u; i < JES68K_TI_PARAM_WORDS; i++) {
        uint32_t back = 0u;
        if (jes68k_ipc_read_word(ipc, JES68K_TI_PARAM_ADDR + 4u * i, &back) != 0 || back != v[i]) return false;
    }
    return true;
}

int jes68k_ti_load_file(const jes68k_fat32_t *fs, const jes68k_ipc_hal_t *ipc, const char *path, uint32_t *out_bytes) {
    static load_t s; /* 300 bytes that the stack can do without */
    load_t  *const l = &s;
    uint32_t dst = 0u, n;
    uint8_t  device = 0u;
    bool     own = false;
    static const uint32_t none[JES68K_TI_PARAM_WORDS];

    memset(l, 0, sizeof(*l));
    memset(g_used, 0, sizeof(g_used));
    l->fs = fs; l->ipc = ipc; l->sum = 0xCBF29CE484222325u;
    if (jes68k_fat32_open(fs, path, &l->f) != 0) return -1;
    if (!write_params(ipc, none)) return ERR_SDRAM;
    if (l->f.size_bytes < 0x1000u) return ERR_KIND;

    /* What kind of file */
    if (!take(l, 256u)) return ERR_READ;
    if (memcmp(g_part, "**TIFL**", 8u) == 0) { /* upgrade file: find the operating system among its parts */
        if (jes68k_fat32_open(fs, path, &l->f) != 0) return ERR_READ;
        for (;;) {
            if (left(l) < PART_LEN) return ERR_KIND;
            if (!take(l, PART_LEN)) return ERR_READ;
            if (memcmp(g_part, "**TIFL**", 8u) != 0) return ERR_KIND;
            n = g_part[74] | ((uint32_t)g_part[75] << 8) | ((uint32_t)g_part[76] << 16) | ((uint32_t)g_part[77] << 24);
            if (n > left(l)) return ERR_KIND;
            if (g_part[49] == 0x23u) { device = g_part[48]; break; }
            for (uint32_t k; n > 0u; n -= k) {
                k = n < sizeof(g_part) ? n : (uint32_t)sizeof(g_part);
                if (!take(l, k)) return ERR_READ;
            }
        }
        dst = OS_OFFSET;
    } else {
        n   = l->f.size_bytes;
        own = memcmp(g_part + JES68K_TI_OWN_MARK_AT, JES68K_TI_OWN_MARK, sizeof(JES68K_TI_OWN_MARK) - 1u) == 0;
        if (g_part[0] == 0x80u && g_part[1] == 0x0Fu) dst = OS_OFFSET; /* the bare system */
        if (jes68k_fat32_open(fs, path, &l->f) != 0) return ERR_READ;
    }
    if (n < 0x1000u || n > JES68K_TI_FLASH_MAX - dst) return ERR_KIND;

    put_empty(l, 0u, dst);
    if (!put_file(l, dst, n)) return ERR_READ;
    uint32_t end = (dst + n + 3u) & ~3u;
    if (end < 0x20000u) { put_empty(l, end, 0x20000u); end = 0x20000u; } /* what is looked at from here on */

    /* Which calculator */
    uint32_t model = 4u;
    const uint32_t vec = own ? 0u : system_vectors(l);
    const uint32_t ptr = get32(l, 0x104u), blk = ptr & 0x1FFFFFu;        /* a dump names its machine there */
    const bool     has_blk = dst == 0u && blk < 0x10000u - 32u && (blk & 1u) == 0u;
    if (dst != 0u && vec == 0u) return ERR_KIND;
    if (own) {
        model = TI92P;
    } else if (has_blk && ptr != 0xFFFFFFFFu) {
        const uint32_t id = get32(l, blk + 2u);
        for (uint32_t m = 0u; m < 4u; m++) if (k_model[m].id == id) model = m;
    }
    const uint32_t ssp = get32(l, vec), pc = get32(l, vec + 4u);
    if (model > 3u) { /* the start address tells where the flash memory is */
        switch (pc >> 20) {
            case 0x002u: model = device == 0x88u ? V200 : TI89; break;
            case 0x004u: model = TI92P; break;
            case 0x008u: model = TI89T; break;
            default: return l->bad_sdram ? ERR_SDRAM : ERR_KIND;
        }
    }
    if (pc - k_model[model].base >= k_model[model].size || (pc & 1u) || dst + n > k_model[model].size) return l->bad_sdram ? ERR_SDRAM : ERR_KIND;
    put_empty(l, end, k_model[model].size);

    /* The machine that the FPGA builds is the second generation, or the third for the Titanium: its block must say so */
    if (dst != 0u) {
        uint8_t b[4];
        for (uint32_t i = 0u; i < 0x100u; i += 4u) { put32(b, get32(l, vec + i)); patch(l, i, b, 4u); }
        write_machine_block(l, model, 0x108u);
    } else if (!own && has_blk && get16(l, blk) >= 24u) {
        uint8_t two[4] = { 0u, 0u, 0u, 2u };
        if (get32(l, blk + 22u) < 2u) patch(l, blk + 22u, two, 4u);
    } else if (!own) {
        write_machine_block(l, model, 0xFFC0u); /* first generation: its block is too short */
    }

    const uint32_t v[JES68K_TI_PARAM_WORDS] = {
        JES68K_TI_PARAM_MAGIC, JES68K_TI_PARAM_VERSION, model, ssp, pc, own ? JES68K_TI_FLAG_OWN : 0u,
        (uint32_t)(l->sum >> 32), (uint32_t)l->sum, 0u, 0u, 0u
    };
    bool ok = write_params(ipc, v);
    for (uint32_t b = 0u; b < k_model[model].size / JES68K_TI_FLASH_BLOCK; b++) ok = ok && word(l, b * JES68K_TI_FLASH_BLOCK) == l->first[b];
    if (!ok || l->bad_sdram) {
        (void)write_params(ipc, none);
        return ERR_SDRAM;
    }
    jes68k_ipc_tty_puts(ipc, "\r  100 %\r\n");
    if (out_bytes) *out_bytes = n;
    return 0;
}

/* ================================================================ keys */
static void send_keys(jes68k_ti_input_t *in, const jes68k_ipc_hal_t *ipc) {
    jes68k_ti_matrix_t m;
    jes68k_ti_keys_matrix(&in->keys, &m);
    for (uint32_t c = 0u; c < 10u; c++) {
        if (m.rows[c] == in->sent.rows[c]) continue;
        const uint32_t ev = ((uint32_t)JES68K_TI_EVT_TYPE << 28) | (c << 16) | m.rows[c];
        jes68k_ipc_send_events(ipc, &ev, 1u);
    }
    if (m.on != in->sent.on) {
        const uint32_t ev = ((uint32_t)JES68K_TI_EVT_TYPE << 28) | ((uint32_t)JES68K_TI_EVT_ON << 16) | (m.on ? 1u : 0u);
        jes68k_ipc_send_events(ipc, &ev, 1u);
    }
    in->sent = m;
}

void jes68k_ti_input_start(jes68k_ti_input_t *in, const jes68k_ipc_hal_t *ipc) {
    uint32_t model = 0u;
    memset(in, 0, sizeof(*in));
    if (jes68k_ipc_read_word(ipc, JES68K_TI_PARAM_ADDR + 8u, &model) != 0) return;
    jes68k_ti_keys_init(&in->keys, model == TI89 || model == TI89T);
    in->active = true;
}

void jes68k_ti_input_key(jes68k_ti_input_t *in, const jes68k_ipc_hal_t *ipc, uint8_t hid_usage, uint8_t modifiers, bool down) {
    if (!in->active) return;
    in->report[0] = modifiers;
    if (hid_usage != 0u && hid_usage < 0xE0u) {
        uint32_t at = 0u, room = 0u;
        for (uint32_t i = 2u; i < 8u; i++) {
            if (in->report[i] == hid_usage) at = i;
            else if (in->report[i] == 0u && room == 0u) room = i;
        }
        if (down && at == 0u && room != 0u) in->report[room] = hid_usage;
        if (!down && at != 0u) in->report[at] = 0u;
    }
    jes68k_ti_keys_report(&in->keys, in->report);
    send_keys(in, ipc);
}

void jes68k_ti_input_pads(jes68k_ti_input_t *in, const jes68k_ipc_hal_t *ipc, uint16_t pad1, uint16_t pad2) {
    static const uint8_t key[11] = { /* bit 0 = up, see jes68k_bt.h */
        JES68K_TIK_UP, JES68K_TIK_DOWN, JES68K_TIK_LEFT, JES68K_TIK_RIGHT, JES68K_TIK_ESC, JES68K_TIK_2ND, JES68K_TIK_ENTER, JES68K_TIK_ON,
        JES68K_TIK_ALPHA, JES68K_TIK_SHIFT, JES68K_TIK_DIAMOND };
    const uint16_t now = pad1 | pad2, changed = now ^ in->pads;
    if (!in->active || changed == 0u) return;
    in->pads = now;
    for (uint8_t b = 0u; b < sizeof(key); b++) {
        const uint8_t k = (key[b] == JES68K_TIK_ALPHA && !in->keys.small) ? (uint8_t)JES68K_TIK_HAND : key[b];
        if ((changed >> b) & 1u) jes68k_ti_keys_key(&in->keys, (uint8_t)(0xF0u + b), k, ((now >> b) & 1u) != 0u);
    }
    send_keys(in, ipc);
}
