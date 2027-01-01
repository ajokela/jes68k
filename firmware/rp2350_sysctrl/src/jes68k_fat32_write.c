#include "jes68k_fat32_write.h"

#include <ctype.h>
#include <string.h>

/* The sector buffers below are static: on the RP2350 this runs deep inside the main loop, with 4 KB of stack in all.
 * So only one file can be written at a time. */
#define EOC      0x0FFFFFFFu
#define PER_SEC  128u          /* FAT entries in a sector */

typedef struct {
    const jes68k_fat32_t *fs;
    jes68k_block_write_fn write;
    uint32_t nfats;
    uint32_t clusters;         /* the last cluster is clusters + 1 */
    uint32_t next_free;        /* where to go on looking */
} vol_t;

typedef struct {               /* a directory entry on the card */
    uint32_t lba;              /* 0 = no entry */
    uint32_t off;
    uint32_t cluster;
    uint8_t  attr;
} slot_t;

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return le16(p) | (le16(p + 2) << 16); }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

static int rd(const vol_t *v, uint32_t lba, uint8_t sec[512]) {
    return v->fs->read_sector(v->fs->ctx, lba, sec) == 0 ? 0 : JES68K_FATW_ERR_READ;
}
static int wr(const vol_t *v, uint32_t lba, const uint8_t sec[512]) {
    return v->write(v->fs->ctx, lba, sec) == 0 ? 0 : JES68K_FATW_ERR_WRITE;
}
static uint32_t lba_of(const vol_t *v, uint32_t c) { return v->fs->data_lba + (c - 2u) * v->fs->sectors_per_cluster; }
static bool     valid(const vol_t *v, uint32_t c)  { return c >= 2u && c < v->clusters + 2u; }

static int fat_get(const vol_t *v, uint32_t c, uint32_t *out) {
    static uint8_t sec[512];
    int rc = rd(v, v->fs->fat_lba + c / PER_SEC, sec);
    if (rc == 0) *out = le32(&sec[(c % PER_SEC) * 4u]) & 0x0FFFFFFFu;
    return rc;
}

static int fat_set(const vol_t *v, uint32_t c, uint32_t value) {
    static uint8_t sec[512];
    for (uint32_t k = 0u; k < v->nfats; k++) {
        const uint32_t lba = v->fs->fat_lba + k * v->fs->fat_sectors + c / PER_SEC;
        uint8_t *e = &sec[(c % PER_SEC) * 4u];
        int rc = rd(v, lba, sec);
        if (rc != 0) return rc;
        put32(e, (le32(e) & 0xF0000000u) | value); /* the upper four bits are not ours */
        rc = wr(v, lba, sec);
        if (rc != 0) return rc;
    }
    return 0;
}

/* Finds a free cluster, from next_free on and then from the front; take: marks it as the end of a chain */
static int find_cluster(vol_t *v, uint32_t *out, bool take) {
    static uint8_t sec[512];
    uint32_t have = 0xFFFFFFFFu;
    if (!valid(v, v->next_free)) v->next_free = 2u;
    for (uint32_t n = 0u, c = v->next_free; n < v->clusters; n++, c = valid(v, c + 1u) ? c + 1u : 2u) {
        if (c / PER_SEC != have) {
            have = c / PER_SEC;
            int rc = rd(v, v->fs->fat_lba + have, sec);
            if (rc != 0) return rc;
        }
        if ((le32(&sec[(c % PER_SEC) * 4u]) & 0x0FFFFFFFu) == 0u) {
            v->next_free = c + 1u;
            *out = c;
            return take ? fat_set(v, c, EOC) : 0;
        }
    }
    return JES68K_FATW_ERR_FULL;
}

static int take_cluster(vol_t *v, uint32_t *out) { return find_cluster(v, out, true); }

static int free_chain(vol_t *v, uint32_t c) {
    for (uint32_t n = 0u; valid(v, c) && n <= v->clusters; n++) {
        uint32_t next = 0u;
        int rc = fat_get(v, c, &next);
        if (rc == 0) rc = fat_set(v, c, 0u);
        if (rc != 0) return rc;
        if (c < v->next_free) v->next_free = c;
        c = next;
    }
    return 0;
}

static bool to_83(const char *s, size_t len, uint8_t out[11]) {
    memset(out, ' ', 11u);
    size_t i = 0u, o = 0u;
    for (; i < len && s[i] != '.'; i++) { if (o >= 8u) return false; out[o++] = (uint8_t)toupper((unsigned char)s[i]); }
    if (o == 0u) return false;
    if (i < len) for (i++, o = 8u; i < len; i++) { if (o >= 11u || s[i] == '.') return false; out[o++] = (uint8_t)toupper((unsigned char)s[i]); }
    for (o = 0u; o < 11u; o++) if (out[o] < ' ' || out[o] > '~' || strchr("\"*+,/:;<=>?[\\]|", out[o])) return false;
    return true;
}

/* Looks a name up. *hit: its entry; *gap: a place for a new one, lba 0 if the folder is full; *last: its last cluster */
static int look_up(const vol_t *v, uint32_t dir, const uint8_t name[11], slot_t *hit, slot_t *gap, uint32_t *last) {
    static uint8_t sec[512];
    memset(hit, 0, sizeof(*hit));
    memset(gap, 0, sizeof(*gap));
    for (uint32_t c = dir, n = 0u; valid(v, c); n++) {
        if (n > v->clusters) return JES68K_FATW_ERR_FS;
        *last = c;
        for (uint32_t s = 0u; s < v->fs->sectors_per_cluster; s++) {
            const uint32_t lba = lba_of(v, c) + s;
            int rc = rd(v, lba, sec);
            if (rc != 0) return rc;
            for (uint32_t off = 0u; off < 512u; off += 32u) {
                const uint8_t *e = &sec[off];
                if ((e[0] == 0x00u || e[0] == 0xE5u) && gap->lba == 0u) { gap->lba = lba; gap->off = off; }
                if (e[0] == 0x00u) return 0;
                if (e[0] == 0xE5u || (e[11] & 0x08u) || memcmp(e, name, 11u) != 0) continue; /* 0x08: long name or volume name */
                hit->lba = lba; hit->off = off; hit->attr = e[11];
                hit->cluster = (le16(&e[20]) << 16) | le16(&e[26]);
                return 0;
            }
        }
        int rc = fat_get(v, c, &c);
        if (rc != 0) return rc;
    }
    return 0;
}

static int clear_cluster(const vol_t *v, uint32_t c) {
    static const uint8_t zero[512];
    for (uint32_t s = 0u; s < v->fs->sectors_per_cluster; s++) {
        int rc = wr(v, lba_of(v, c) + s, zero);
        if (rc != 0) return rc;
    }
    return 0;
}

static void make_entry(uint8_t e[32], const uint8_t name[11], uint8_t attr, uint32_t cluster, uint32_t size) {
    memset(e, 0, 32u);
    memcpy(e, name, 11u);
    e[11] = attr;
    put16(&e[16], 0x0021u); /* 1 January 1980: the board has no clock */
    put16(&e[18], 0x0021u);
    put16(&e[24], 0x0021u);
    put16(&e[20], cluster >> 16);
    put16(&e[26], cluster);
    put32(&e[28], size);
}

static int store_entry(const vol_t *v, const slot_t *at, const uint8_t e[32]) {
    static uint8_t sec[512];
    int rc = rd(v, at->lba, sec);
    if (rc != 0) return rc;
    memcpy(&sec[at->off], e, 32u);
    return wr(v, at->lba, sec);
}

/* Room for one more entry in a full folder */
static int grow_folder(vol_t *v, uint32_t last, slot_t *gap) {
    uint32_t c = 0u;
    int rc = take_cluster(v, &c);
    if (rc == 0) rc = clear_cluster(v, c);
    if (rc == 0) rc = fat_set(v, last, c);
    gap->lba = lba_of(v, c);
    gap->off = 0u;
    return rc;
}

static int make_folder(vol_t *v, uint32_t parent, const uint8_t name[11], const slot_t *gap, uint32_t *out) {
    static uint8_t sec[512];
    int rc = take_cluster(v, out);
    if (rc == 0) rc = clear_cluster(v, *out);
    if (rc != 0) return rc;
    memset(sec, 0, sizeof(sec));
    make_entry(&sec[0],  (const uint8_t *)".          ", 0x10u, *out, 0u);
    make_entry(&sec[32], (const uint8_t *)"..         ", 0x10u, parent == v->fs->root_cluster ? 0u : parent, 0u);
    rc = wr(v, lba_of(v, *out), sec);
    if (rc != 0) return rc;
    uint8_t e[32];
    make_entry(e, name, 0x10u, *out, 0u);
    return store_entry(v, gap, e);
}

/* The contents into free clusters, checked by reading them back */
static int write_contents(vol_t *v, uint32_t size, jes68k_fill_fn fill, void *fill_ctx, uint32_t *first) {
    static uint8_t want[512], got[512];
    uint32_t cur = 0u;
    const uint32_t per = v->fs->sectors_per_cluster;
    *first = 0u;
    for (uint32_t off = 0u, s = 0u; off < size; off += 512u, s++) {
        if (s % per == 0u) {
            uint32_t c = 0u;
            int rc = take_cluster(v, &c);
            if (rc == 0 && cur != 0u) rc = fat_set(v, cur, c);
            if (rc != 0) return rc;
            if (*first == 0u) *first = c;
            cur = c;
        }
        if (fill(fill_ctx, off, want) != 0) return JES68K_FATW_ERR_FILL;
        if (size - off < 512u) memset(&want[size - off], 0, 512u - (size - off));
        const uint32_t lba = lba_of(v, cur) + s % per;
        int rc = wr(v, lba, want);
        if (rc == 0) rc = rd(v, lba, got);
        if (rc != 0) return rc;
        if (memcmp(want, got, 512u) != 0) return JES68K_FATW_ERR_WRITE;
    }
    return 0;
}

static int open_volume(const jes68k_fat32_t *fs, jes68k_block_write_fn write, vol_t *v) {
    static uint8_t sec[512];
    memset(v, 0, sizeof(*v));
    v->fs = fs;
    v->write = write;
    v->next_free = 2u;
    int rc = rd(v, fs->part_lba, sec);
    if (rc != 0) return rc;
    v->nfats = sec[16];
    const uint32_t total = le32(&sec[32]), front = fs->data_lba - fs->part_lba;
    if (total <= front || (le16(&sec[40]) & 0x0080u) || le16(&sec[42]) != 0u) return JES68K_FATW_ERR_FS; /* only one FAT in use, or a later version */
    v->clusters = (total - front) / fs->sectors_per_cluster;
    if (v->clusters + 2u > fs->fat_sectors * PER_SEC) v->clusters = fs->fat_sectors * PER_SEC - 2u;
    return 0;
}

/* The count of free clusters on the card will no longer be right: "count again" */
static int forget_free_count(const vol_t *v) {
    static uint8_t sec[512];
    int rc = rd(v, v->fs->part_lba, sec);
    if (rc != 0) return rc;
    const uint32_t at = le16(&sec[48]);
    if (at == 0u || at >= v->fs->fat_lba - v->fs->part_lba) return 0;
    rc = rd(v, v->fs->part_lba + at, sec);
    if (rc != 0) return rc;
    if (le32(&sec[0]) != 0x41615252u || le32(&sec[484]) != 0x61417272u || le32(&sec[488]) == 0xFFFFFFFFu) return 0;
    put32(&sec[488], 0xFFFFFFFFu);
    put32(&sec[492], 0xFFFFFFFFu);
    return wr(v, v->fs->part_lba + at, sec);
}

int jes68k_fat32_find_free(const jes68k_fat32_t *fs, uint32_t *near) {
    vol_t v;
    uint32_t c = 0u;
    *near = 0u;
    int rc = open_volume(fs, NULL, &v);
    if (rc == 0) rc = find_cluster(&v, &c, false);
    if (rc == 0) *near = c;
    return rc;
}

static int write_file(vol_t *vol, const char *p, uint32_t size, jes68k_fill_fn fill, void *fill_ctx);

int jes68k_fat32_write_file(const jes68k_fat32_t *fs, jes68k_block_write_fn write_sector, const char *path,
                           uint32_t size, jes68k_fill_fn fill, void *fill_ctx, uint32_t *near) {
    if (!fs || !fs->mounted || !write_sector || !path || !fill) return JES68K_FATW_ERR_ARG;
    uint8_t name[11];
    const char *p = path;
    while (*p == '/') p++;
    for (const char *q = p;;) { /* the whole path first, so a wrong one leaves the card alone */
        size_t n = strcspn(q, "/");
        if (!to_83(q, n, name)) return JES68K_FATW_ERR_PATH;
        if (q[n] == '\0') break;
        q += n + 1u;
    }

    vol_t v;
    int rc = open_volume(fs, write_sector, &v);
    if (rc != 0) return rc;
    if (near) v.next_free = *near;
    rc = write_file(&v, p, size, fill, fill_ctx);
    if (near) *near = v.next_free;
    return rc;
}

/* p: the path without the first '/', already known to be in order */
static int write_file(vol_t *vol, const char *p, uint32_t size, jes68k_fill_fn fill, void *fill_ctx) {
    const jes68k_fat32_t *fs = vol->fs;
    uint8_t  name[11];
    uint32_t dir = fs->root_cluster, last = 0u;
    int      rc;
    slot_t   hit, gap;
    bool     touched = false;
    for (;;) {
        size_t n = strcspn(p, "/");
        const bool folder = p[n] == '/';
        (void)to_83(p, n, name);
        rc = look_up(vol, dir, name, &hit, &gap, &last);
        if (rc != 0) return rc;
        if (hit.lba != 0u && ((hit.attr & 0x10u) != 0u) != folder) return JES68K_FATW_ERR_PATH;
        if (hit.lba == 0u || !folder) {
            if (!touched && (rc = forget_free_count(vol)) != 0) return rc;
            touched = true;
            if (hit.lba == 0u && gap.lba == 0u && (rc = grow_folder(vol, last, &gap)) != 0) return rc;
        }
        if (!folder) break;
        if (hit.lba == 0u) rc = make_folder(vol, dir, name, &gap, &hit.cluster);
        if (rc != 0) return rc;
        dir = hit.cluster == 0u ? fs->root_cluster : hit.cluster;
        p += n + 1u;
    }

    uint32_t first = 0u;
    rc = write_contents(vol, size, fill, fill_ctx, &first);
    if (rc != 0) {
        (void)free_chain(vol, first);
        return rc;
    }
    uint8_t e[32];
    make_entry(e, name, 0x20u, first, size);
    rc = store_entry(vol, hit.lba != 0u ? &hit : &gap, e);
    if (rc != 0) return rc;
    return hit.lba != 0u ? free_chain(vol, hit.cluster) : 0;
}
