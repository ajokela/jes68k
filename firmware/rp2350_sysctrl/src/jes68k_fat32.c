#include "jes68k_fat32.h"

#include <ctype.h>
#include <string.h>

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t cluster_to_lba(const jes68k_fat32_t *fs, uint32_t clus) {
    return fs->data_lba + (clus - 2u) * (uint32_t)fs->sectors_per_cluster;
}

#define CLUSTER_UNREADABLE 1u /* no chain ever goes on there; is_eoc() is true for it, too */

static uint32_t next_cluster(const jes68k_fat32_t *fs, uint32_t clus) {
    uint8_t sec[512];
    uint32_t fat_offset = clus * 4u;
    uint32_t fat_sec = fs->fat_lba + (fat_offset / 512u);
    uint32_t ent_off = fat_offset % 512u;
    if (fs->read_sector(fs->ctx, fat_sec, sec) != 0) return CLUSTER_UNREADABLE;
    return rd_le32(&sec[ent_off]) & 0x0FFFFFFFu;
}

static bool is_eoc(uint32_t clus) {
    return (clus >= 0x0FFFFFF8u) || (clus < 2u);
}

static bool parse_bpb(jes68k_fat32_t *fs, uint32_t vbr_lba, const uint8_t sec[512]) {
    if (sec[510] != 0x55u || sec[511] != 0xAAu) return false;
    uint16_t bps = rd_le16(&sec[11]);
    uint8_t  spc = sec[13];
    uint16_t rsv = rd_le16(&sec[14]);
    uint8_t  nfats = sec[16];
    uint16_t root_ents = rd_le16(&sec[17]);
    uint32_t fatsz32 = rd_le32(&sec[36]);
    uint32_t root_cl = rd_le32(&sec[44]);

    if (bps != 512u || spc == 0u || (spc & (spc - 1u)) != 0u) return false;
    if (nfats == 0u || root_ents != 0u || fatsz32 == 0u || root_cl < 2u) return false;

    fs->part_lba = vbr_lba;
    fs->fat_lba  = vbr_lba + (uint32_t)rsv;
    fs->data_lba = fs->fat_lba + (uint32_t)nfats * fatsz32;
    fs->root_cluster = root_cl;
    fs->fat_sectors  = fatsz32;
    fs->sectors_per_cluster = spc;
    fs->mounted = true;
    return true;
}

int jes68k_fat32_mount(jes68k_fat32_t *fs, jes68k_block_read_fn read_sector, void *ctx) {
    if (!fs || !read_sector) return -1;
    memset(fs, 0, sizeof(*fs));
    fs->read_sector = read_sector;
    fs->ctx = ctx;

    uint8_t sec[512];
    if (read_sector(ctx, 0u, sec) != 0) return -2;

    /* First try superfloppy VBR directly at LBA 0 */
    if (parse_bpb(fs, 0u, sec)) return 0;

    /* Otherwise scan MBR partition table (entries at 446..509) */
    if (sec[510] != 0x55u || sec[511] != 0xAAu) return -3;
    for (int i = 0; i < 4; i++) {
        const uint8_t *pe = &sec[446 + i * 16];
        uint8_t ptype = pe[4];
        uint32_t lba_start = rd_le32(&pe[8]);
        if ((ptype == 0x0Bu || ptype == 0x0Cu || ptype == 0x0Eu) && lba_start != 0u) {
            uint8_t vbr[512];
            if (read_sector(ctx, lba_start, vbr) == 0 && parse_bpb(fs, lba_start, vbr)) {
                return 0;
            }
        }
    }
    return -4;
}

int jes68k_fat32_in_one_piece(const jes68k_fat32_t *fs, const jes68k_fat32_file_t *file, uint32_t *first_sector, uint32_t *sectors) {
    if (!fs || !fs->mounted || !file || file->size_bytes < 512u || file->first_cluster < 2u) return -1;
    const uint32_t per = fs->sectors_per_cluster * 512u;
    const uint32_t last = file->first_cluster + (file->size_bytes - 1u) / per;
    uint8_t sec[512];
    for (uint32_t c = file->first_cluster; c <= last; c++) {
        if (c == file->first_cluster || c % 128u == 0u) { /* each sector of the FAT only once: large files */
            if (fs->read_sector(fs->ctx, fs->fat_lba + c / 128u, sec) != 0) return -1;
        }
        const uint32_t next = rd_le32(&sec[(c % 128u) * 4u]) & 0x0FFFFFFFu;
        if (c < last ? next != c + 1u : next < 0x0FFFFFF8u) return -2;
    }
    *first_sector = cluster_to_lba(fs, file->first_cluster);
    *sectors      = file->size_bytes / 512u;
    return 0;
}

static void format_83(const char *comp, size_t len, uint8_t out[11]) {
    memset(out, ' ', 11u);
    size_t i = 0u, o = 0u;
    while (i < len && comp[i] != '.' && o < 8u) {
        out[o++] = (uint8_t)toupper((unsigned char)comp[i++]);
    }
    while (i < len && comp[i] != '.') i++;
    if (i < len && comp[i] == '.') {
        i++;
        o = 8u;
        while (i < len && o < 11u) {
            out[o++] = (uint8_t)toupper((unsigned char)comp[i++]);
        }
    }
}

static int find_in_dir(
    const jes68k_fat32_t *fs,
    uint32_t             dir_cluster,
    const uint8_t        name83[11],
    uint32_t            *out_cluster,
    uint32_t            *out_size,
    uint8_t             *out_attr
) {
    uint8_t sec[512];
    uint32_t clus = dir_cluster;
    uint32_t guard = 0u;

    while (!is_eoc(clus) && guard++ < 4096u) {
        uint32_t base_lba = cluster_to_lba(fs, clus);
        for (uint32_t s = 0u; s < fs->sectors_per_cluster; s++) {
            if (fs->read_sector(fs->ctx, base_lba + s, sec) != 0) return -1;
            for (uint32_t off = 0u; off < 512u; off += 32u) {
                uint8_t first = sec[off];
                if (first == 0x00u) return -2; /* End of directory */
                if (first == 0xE5u) continue;  /* Deleted entry */
                uint8_t attr = sec[off + 11u];
                if (attr == 0x0Fu || (attr & 0x08u)) continue; /* LFN or Volume ID */
                if (memcmp(&sec[off], name83, 11u) == 0) {
                    uint32_t hi = (uint32_t)rd_le16(&sec[off + 20u]);
                    uint32_t lo = (uint32_t)rd_le16(&sec[off + 26u]);
                    *out_cluster = (hi << 16) | lo;
                    *out_size    = rd_le32(&sec[off + 28u]);
                    *out_attr    = attr;
                    return 0;
                }
            }
        }
        clus = next_cluster(fs, clus);
    }
    return clus == CLUSTER_UNREADABLE ? -1 : -2;
}

int jes68k_fat32_open(const jes68k_fat32_t *fs, const char *path, jes68k_fat32_file_t *out_file) {
    if (!fs || !fs->mounted || !path || !out_file) return -1;
    memset(out_file, 0, sizeof(*out_file));

    uint32_t cur_dir = fs->root_cluster;
    const char *p = path;
    while (*p == '/') p++;
    if (*p == '\0') return -2;

    while (*p != '\0') {
        const char *slash = strchr(p, '/');
        size_t clen = slash ? (size_t)(slash - p) : strlen(p);
        uint8_t name83[11];
        format_83(p, clen, name83);

        uint32_t ent_clus = 0u, ent_size = 0u;
        uint8_t  ent_attr = 0u;
        const int rc = find_in_dir(fs, cur_dir, name83, &ent_clus, &ent_size, &ent_attr);
        if (rc != 0) return rc == -1 ? -7 : -3;

        if (slash) {
            if ((ent_attr & 0x10u) == 0u) return -4; /* Expected directory */
            cur_dir = (ent_clus == 0u) ? fs->root_cluster : ent_clus;
            p = slash + 1;
            while (*p == '/') p++;
        } else {
            if ((ent_attr & 0x10u) != 0u) return -5; /* Expected file, got dir */
            out_file->first_cluster     = ent_clus;
            out_file->cur_cluster       = ent_clus;
            out_file->size_bytes        = ent_size;
            out_file->pos_bytes         = 0u;
            out_file->sector_in_cluster = 0u;
            return 0;
        }
    }
    return -6;
}

int32_t jes68k_fat32_read(const jes68k_fat32_t *fs, jes68k_fat32_file_t *file, uint8_t *dst, uint32_t len) {
    if (!fs || !fs->mounted || !file || !dst) return -1;
    if (file->pos_bytes >= file->size_bytes || len == 0u) return 0;

    uint32_t rem_file = file->size_bytes - file->pos_bytes;
    uint32_t to_read  = (len < rem_file) ? len : rem_file;
    uint32_t total    = 0u;
    uint8_t  sec[512];

    while (total < to_read) {
        if (is_eoc(file->cur_cluster)) return -2;
        uint32_t lba = cluster_to_lba(fs, file->cur_cluster) + file->sector_in_cluster;
        if (fs->read_sector(fs->ctx, lba, sec) != 0) return -3;

        uint32_t sec_off = file->pos_bytes % 512u;
        uint32_t avail   = 512u - sec_off;
        uint32_t chunk   = ((to_read - total) < avail) ? (to_read - total) : avail;

        memcpy(dst + total, sec + sec_off, chunk);
        total           += chunk;
        file->pos_bytes += chunk;

        if ((file->pos_bytes % 512u) == 0u && file->pos_bytes < file->size_bytes) {
            file->sector_in_cluster++;
            if (file->sector_in_cluster >= fs->sectors_per_cluster) {
                file->sector_in_cluster = 0u;
                file->cur_cluster = next_cluster(fs, file->cur_cluster);
            }
        }
    }
    return (int32_t)total;
}

static void decode_83(const uint8_t raw[11], char out[13]) {
    size_t o = 0u;
    size_t base_end = 8u;
    while (base_end > 0u && raw[base_end - 1u] == ' ') base_end--;
    for (size_t i = 0u; i < base_end; i++) out[o++] = (char)raw[i];

    size_t ext_end = 3u;
    while (ext_end > 0u && raw[8u + ext_end - 1u] == ' ') ext_end--;
    if (ext_end > 0u) {
        out[o++] = '.';
        for (size_t i = 0u; i < ext_end; i++) out[o++] = (char)raw[8u + i];
    }
    out[o] = '\0';
}

int jes68k_fat32_listdir(
    const jes68k_fat32_t  *fs,
    const char           *dir_path,
    jes68k_fat32_dirent_t *out_entries,
    uint32_t              max_entries,
    uint32_t             *out_count
) {
    if (!fs || !fs->mounted || !dir_path || !out_entries || !out_count) return -1;
    *out_count = 0u;

    uint32_t cur_dir = fs->root_cluster;
    const char *p = dir_path;
    while (*p == '/') p++;

    while (*p != '\0') {
        const char *slash = strchr(p, '/');
        size_t clen = slash ? (size_t)(slash - p) : strlen(p);
        if (clen == 0u) {
            if (!slash) break;
            p = slash + 1;
            continue;
        }
        uint8_t name83[11];
        format_83(p, clen, name83);
        uint32_t ent_clus = 0u, ent_size = 0u;
        uint8_t  ent_attr = 0u;
        const int rc = find_in_dir(fs, cur_dir, name83, &ent_clus, &ent_size, &ent_attr);
        if (rc != 0) return rc == -1 ? -4 : -2;
        if ((ent_attr & 0x10u) == 0u) return -3;
        cur_dir = (ent_clus == 0u) ? fs->root_cluster : ent_clus;
        if (!slash) break;
        p = slash + 1;
        while (*p == '/') p++;
    }

    uint8_t sec[512];
    uint32_t clus = cur_dir;
    uint32_t guard = 0u;
    uint32_t cnt = 0u;

    while (!is_eoc(clus) && guard++ < 4096u) {
        uint32_t base_lba = cluster_to_lba(fs, clus);
        for (uint32_t s = 0u; s < fs->sectors_per_cluster; s++) {
            if (fs->read_sector(fs->ctx, base_lba + s, sec) != 0) return -4;
            for (uint32_t off = 0u; off < 512u; off += 32u) {
                uint8_t first = sec[off];
                if (first == 0x00u) {
                    *out_count = cnt;
                    return 0;
                }
                if (first == 0xE5u || first == '.') continue;
                uint8_t attr = sec[off + 11u];
                if (attr == 0x0Fu || (attr & 0x08u)) continue;
                if (cnt < max_entries) {
                    decode_83(&sec[off], out_entries[cnt].name);
                    out_entries[cnt].size_bytes = rd_le32(&sec[off + 28u]);
                    out_entries[cnt].is_dir     = (attr & 0x10u) != 0u;
                    cnt++;
                }
            }
        }
        clus = next_cluster(fs, clus);
    }
    if (clus == CLUSTER_UNREADABLE) return -4;
    *out_count = cnt;
    return 0;
}
