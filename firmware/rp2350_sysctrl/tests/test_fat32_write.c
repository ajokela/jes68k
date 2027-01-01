/* Writing files to a FAT32 card: on a card made here, checked by its own fsck, with a power cut after every single write */
#include "jes68k_fat32_write.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef assert
#define assert(x) do { if (!(x)) { printf("  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

enum { PART = 63, RSV = 32, NFATS = 2, SPC = 2, CLUSTERS = 700, FATSZ = (CLUSTERS + 2 + 127) / 128,
       TOTAL = RSV + NFATS * FATSZ + CLUSTERS * SPC, FAT0 = PART + RSV, DATA = FAT0 + NFATS * FATSZ };

typedef struct {
    uint8_t img[(PART + TOTAL) * 512];
    int     writes, cut;      /* cut: after so many writes the power is gone; -1 = never */
    bool    locked, weak;     /* weak: one byte of what is written gets lost */
} card_t;
static card_t card, saved;

static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { w16(p, v); w16(p + 2, v >> 16); }
static uint32_t r16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t r32(const uint8_t *p) { return r16(p) | r16(p + 2) << 16; }
static uint8_t *fat(int copy, uint32_t c) { return &card.img[(FAT0 + copy * FATSZ) * 512 + c * 4]; }
static uint8_t *clus(uint32_t c) { return &card.img[(DATA + (c - 2) * SPC) * 512]; }

static int fat_reads;
static int rd(void *ctx, uint32_t lba, uint8_t out[512]) { (void)ctx; if (lba >= PART + TOTAL) return -1; if (lba >= FAT0 && lba < DATA) fat_reads++; memcpy(out, &card.img[lba * 512], 512); return 0; }
static int wr(void *ctx, uint32_t lba, const uint8_t in[512]) {
    (void)ctx;
    assert(lba >= PART + 1 && lba < PART + TOTAL);       /* never the partition table or the boot sector */
    if (card.locked) return -1;
    if (card.cut >= 0 && card.writes >= card.cut) return -1;
    memcpy(&card.img[lba * 512], in, 512);
    if (card.weak) card.img[lba * 512 + 77] ^= 0x10u;
    card.writes++;
    return 0;
}

static void set_fat(uint32_t c, uint32_t v) { w32(fat(0, c), v); w32(fat(1, c), v); }
static uint8_t *add(uint8_t *dir, const char *name11, uint8_t attr, uint32_t c, uint32_t size) {
    while (dir[0]) dir += 32;
    memcpy(dir, name11, 11); dir[11] = attr; w16(dir + 20, c >> 16); w16(dir + 26, c); w32(dir + 28, size);
    return dir;
}
static void format(void) {
    memset(&card, 0, sizeof(card)); card.cut = -1;
    card.img[446 + 4] = 0x0C; w32(&card.img[446 + 8], PART); w32(&card.img[446 + 12], TOTAL); card.img[510] = 0x55; card.img[511] = 0xAA;
    uint8_t *v = &card.img[PART * 512];
    w16(v + 11, 512); v[13] = SPC; w16(v + 14, RSV); v[16] = NFATS; w32(v + 32, TOTAL); w32(v + 36, FATSZ); w32(v + 44, 2); w16(v + 48, 1); v[510] = 0x55; v[511] = 0xAA;
    uint8_t *i = v + 512; w32(i, 0x41615252); w32(i + 484, 0x61417272); w32(i + 488, CLUSTERS - 5); w32(i + 492, 7); w32(i + 508, 0xAA550000);
    set_fat(0, 0x0FFFFFF8); set_fat(1, 0x0FFFFFFF);
    /* the root folder with a long name, a folder /GENESIS and a game of three clusters in it, not in one piece */
    set_fat(2, 0x0FFFFFFF); set_fat(3, 0x0FFFFFFF); set_fat(4, 6); set_fat(6, 9); set_fat(9, 0x0FFFFFFF);
    add(clus(2), "JES68K     ", 0x08, 0, 0);
    add(clus(2), "GENESIS    ", 0x10, 3, 0);
    uint8_t *g = clus(3); add(g, ".          ", 0x10, 3, 0); add(g, "..         ", 0x10, 0, 0);
    uint8_t *l = add(g, "Ag\0a\0m\0e\0.", 0x0F, 0, 0); (void)l;
    add(g, "GAME    BIN", 0x20, 4, 5 * 512);
    for (int k = 0; k < 5 * 512; k++) clus(k < 1024 ? 4 : k < 2048 ? 6 : 9)[k % 1024] = (uint8_t)(k * 7);
}

/* ---- fsck: every chain ends, no cluster belongs to two files, the FATs agree; returns the number of lost clusters ---- */
static uint8_t owner[CLUSTERS + 2];
static uint32_t follow(uint32_t c) {
    uint32_t n = 0;
    while (c < 0x0FFFFFF8) { assert(c >= 2 && c < CLUSTERS + 2); assert(!owner[c]); owner[c] = 1; n++; c = r32(fat(0, c)) & 0x0FFFFFFF; assert(c != 0); }
    return n;
}
static void folder(uint32_t c, uint32_t self, uint32_t parent, int depth) {
    follow(c);
    bool end = false; int k = 0;
    for (; c < 0x0FFFFFF8; c = r32(fat(0, c)) & 0x0FFFFFFF)
        for (int o = 0; o < SPC * 512; o += 32, k++) {
            const uint8_t *e = clus(c) + o;
            if (end) { assert(e[0] == 0); continue; }                                        /* nothing after the end */
            if (e[0] == 0) { end = true; continue; }
            if (e[0] == 0xE5 || e[11] == 0x0F || (e[11] & 0x08)) continue;
            uint32_t first = r16(e + 20) << 16 | r16(e + 26), size = r32(e + 28);
            if (depth && k < 2) { assert(e[0] == '.' && (e[11] & 0x10) && first == (k ? parent : self)); continue; }
            assert(e[0] != '.');
            for (int i = 0; i < 11; i++) assert(e[i] >= ' ' && !(e[i] >= 'a' && e[i] <= 'z'));
            if (e[11] & 0x10) { assert(size == 0); folder(first, first, depth ? self : 0, depth + 1); }
            else if (size) assert(follow(first) == (size + SPC * 512 - 1) / (SPC * 512));
            else assert(first == 0);
        }
}
static int fsck(bool fats_equal) {
    memset(owner, 0, sizeof(owner)); folder(2, 2, 0, 0);
    int lost = 0;
    for (uint32_t c = 2; c < CLUSTERS + 2; c++) { if (!owner[c] && (r32(fat(0, c)) & 0x0FFFFFFF)) lost++; }
    if (fats_equal) assert(!memcmp(fat(0, 0), fat(1, 0), FATSZ * 512));
    assert(r32(fat(0, 0)) == 0x0FFFFFF8 && r32(fat(0, 1)) == 0x0FFFFFFF);
    return lost;
}

static int seed;
static int fill(void *ctx, uint32_t off, uint8_t out[512]) { int s = ctx ? *(int *)ctx : 0; for (int i = 0; i < 512; i++) out[i] = (uint8_t)((off + (uint32_t)i) * 13u + (off >> 8) + (uint32_t)s); return 0; }
/* 1 = the file has this content, 0 = there is no such file, -1 = something else */
static int holds(const char *path, uint32_t size, int s) {
    static uint8_t got[70000]; uint8_t want[512]; jes68k_fat32_t fs; jes68k_fat32_file_t f;
    assert(jes68k_fat32_mount(&fs, rd, NULL) == 0);
    if (jes68k_fat32_open(&fs, path, &f) != 0) return 0;
    if (f.size_bytes != size || jes68k_fat32_read(&fs, &f, got, size) != (int32_t)size) return -1;
    for (uint32_t o = 0; o < size; o += 512) { fill(&s, o, want); if (memcmp(got + o, want, size - o < 512 ? size - o : 512)) return -1; }
    return 1;
}
static int put(const char *path, uint32_t size, int s) { jes68k_fat32_t fs; seed = s; assert(jes68k_fat32_mount(&fs, rd, NULL) == 0); return jes68k_fat32_write_file(&fs, wr, path, size, fill, &seed, NULL); }
static bool game_intact(void) { jes68k_fat32_t fs; jes68k_fat32_file_t f; static uint8_t b[2560]; assert(jes68k_fat32_mount(&fs, rd, NULL) == 0);
    if (jes68k_fat32_open(&fs, "/GENESIS/GAME.BIN", &f) != 0 || jes68k_fat32_read(&fs, &f, b, 2560) != 2560) return false;
    for (int k = 0; k < 2560; k++) if (b[k] != (uint8_t)(k * 7)) return false;
    return true; }

int main(void) {
    const char *P = "/GENESIS/SAVES/SONI3F81.SRM";
    format(); assert(fsck(true) == 0 && game_intact());

    /* new file in a new folder, then replaced, longer, shorter, empty */
    assert(put(P, 65536, 1) == 0); assert(holds(P, 65536, 1) == 1); assert(fsck(true) == 0); assert(game_intact());
    assert(put(P, 65536, 2) == 0); assert(holds(P, 65536, 2) == 1); assert(fsck(true) == 0);
    assert(put(P, 1000, 3) == 0);  assert(holds(P, 1000, 3) == 1);  assert(fsck(true) == 0);
    assert(put(P, 0, 3) == 0);     assert(fsck(true) == 0);
    assert(put("/TOP.TXT", 1, 4) == 0); assert(holds("/TOP.TXT", 1, 4) == 1); assert(fsck(true) == 0); assert(game_intact());
    assert(r32(&card.img[(PART + 1) * 512 + 488]) == 0xFFFFFFFF);                             /* free count: count again */

    /* so many files that the folder needs more clusters */
    for (int i = 0; i < 80; i++) { char n[40]; snprintf(n, sizeof(n), "/GENESIS/SAVES/F%03d.SRM", i); assert(put(n, 600, i) == 0); }
    for (int i = 0; i < 80; i++) { char n[40]; snprintf(n, sizeof(n), "/GENESIS/SAVES/F%03d.SRM", i); assert(holds(n, 600, i) == 1); }
    assert(fsck(true) == 0); assert(game_intact());

    /* wrong paths change nothing */
    memcpy(&saved, &card, sizeof(card));
    assert(put("/GENESIS/GAME.BIN/X.SRM", 10, 0) == JES68K_FATW_ERR_PATH); assert(put("/GENESIS/SAVES", 10, 0) == JES68K_FATW_ERR_PATH);
    assert(put("", 10, 0) == JES68K_FATW_ERR_PATH); assert(put("/", 10, 0) == JES68K_FATW_ERR_PATH);
    assert(!memcmp(card.img, saved.img, sizeof(card.img)));

    /* A well filled card: looked through once, after that the place is known; the front is still used when the rest is full */
    format();
    { jes68k_fat32_t fs; uint32_t near = 0; assert(jes68k_fat32_mount(&fs, rd, NULL) == 0);
      assert(put("/BIG.BIN", 580u * 1024u, 9) == 0);
      assert(jes68k_fat32_find_free(&fs, &near) == 0 && near > 580);
      seed = 1; fat_reads = 0; assert(jes68k_fat32_write_file(&fs, wr, "/A.SRM", 1024, fill, &seed, NULL) == 0); int slow = fat_reads;
      seed = 2; fat_reads = 0; assert(jes68k_fat32_write_file(&fs, wr, "/B.SRM", 1024, fill, &seed, &near) == 0); int quick = fat_reads;
      assert(quick <= 3 && slow >= quick + 4); assert(holds("/B.SRM", 1024, 2) == 1); assert(fsck(true) == 0);
      assert(put("/BIG.BIN", 0, 9) == 0); near = CLUSTERS - 2;
      seed = 3; assert(jes68k_fat32_write_file(&fs, wr, "/C.SRM", 65536, fill, &seed, &near) == 0);
      assert(holds("/C.SRM", 65536, 3) == 1); assert(near < 600); assert(fsck(true) == 0);
      near = 0xFFFFFFF0u; seed = 4; assert(jes68k_fat32_write_file(&fs, wr, "/C.SRM", 3000, fill, &seed, &near) == 0); assert(holds("/C.SRM", 3000, 4) == 1); assert(fsck(true) == 0); }

    /* full card: the old file stays, nothing is lost */
    format(); assert(put(P, 65536, 1) == 0);
    assert(put("/BIG.BIN", 600u * 1024u, 9) == 0); assert(put(P, 65536, 2) == JES68K_FATW_ERR_FULL);
    assert(holds(P, 65536, 1) == 1); assert(fsck(true) == 0);

    /* write protection, and a card that does not keep what it is given */
    format(); assert(put(P, 4096, 1) == 0); card.locked = true; assert(put(P, 4096, 2) == JES68K_FATW_ERR_WRITE); assert(holds(P, 4096, 1) == 1); assert(fsck(true) == 0);
    card.locked = false; card.weak = true; assert(put(P, 4096, 2) == JES68K_FATW_ERR_WRITE); card.weak = false;

    /* the power goes after every possible number of writes: replacing a file, and making the first one with its folder */
    int cuts = 0;
    for (int first = 0; first < 2; first++) {
        format(); if (!first) assert(put(P, 8192, 1) == 0);
        memcpy(&saved, &card, sizeof(card));
        for (int cut = 0;; cut++, cuts++) {
            memcpy(&card, &saved, sizeof(card)); card.writes = 0; card.cut = cut;
            int rc = put(P, 8192, 2);
            int old = first ? holds(P, 8192, 1) == 0 : holds(P, 8192, 1) == 1, new_ = holds(P, 8192, 2) == 1;
            assert(old || new_); assert(game_intact()); assert(fsck(rc == 0) <= 9);
            if (rc == 0) { assert(new_); break; }
            assert(rc == JES68K_FATW_ERR_WRITE);
            card.cut = -1; assert(put(P, 8192, 3) == 0); assert(holds(P, 8192, 3) == 1); (void)fsck(false);  /* and it goes on after that */
        }
    }
    printf("  [PASS] Files written to the FAT32 card: new, replaced, 80 in a folder, full and locked card, power cut at %d moments\n", cuts);
    return 0;
}
