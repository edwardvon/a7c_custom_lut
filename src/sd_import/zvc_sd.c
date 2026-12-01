/* Read-only FAT32 walker + ZVLOOK01 verification (see zvc_sd.h). */
#include "zvc_sd.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

#define ATTR_LFN     0x0Fu
#define ATTR_VOLUME  0x08u
#define ATTR_DIR     0x10u
#define ATTR_ARCHIVE 0x20u
#define FAT_EOC      0x0FFFFFF8u
#define FAT_MASK     0x0FFFFFFFu

static u16 rd16(const u8 *p) { return (u16)(p[0] | ((u16)p[1] << 8)); }
static u32 rd32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}
static void cp(u8 *d, const u8 *s, u32 n) { for (u32 i = 0; i < n; i++) d[i] = s[i]; }
static void zero(u8 *d, u32 n) { for (u32 i = 0; i < n; i++) d[i] = 0; }

static int ci_eq(const char *a, const char *b) {
    for (;;) {
        char x = *a++, y = *b++;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static int ci_suffix_bin(const char *name) {
    const char *dot = 0;
    for (const char *p = name; *p; p++) if (*p == '.') dot = p;
    if (!dot || dot == name) return 0;
    return ci_eq(dot + 1, "bin");
}

static int read_sector(ZvcSdFs *fs, u32 lba, u8 *dst) {
    return fs->read(fs->ctx, lba, dst, 1) == 0 ? 0 : ZVC_SD_EIO;
}

static u32 fat_next(ZvcSdFs *fs, u32 cluster) {
    u32 sector = fs->fat_lba + (cluster * 4u) / ZVC_SD_SECTOR;
    u32 off = (cluster * 4u) % ZVC_SD_SECTOR;
    if (fs->fat_cache_lba != sector) {
        if (read_sector(fs, sector, fs->fat_cache)) return FAT_EOC;
        fs->fat_cache_lba = sector;
    }
    return rd32(fs->fat_cache + off) & FAT_MASK;
}

/* UTF-16 (BMP) -> UTF-8, bounded by `cap-1` bytes. */
static u32 put_utf8(char *out, u32 cap, u32 n, u16 c) {
    u8 b[3]; u32 k;
    if (c < 0x80u) { b[0] = (u8)c; k = 1; }
    else if (c < 0x800u) { b[0] = (u8)(0xC0u | (c >> 6)); b[1] = (u8)(0x80u | (c & 0x3Fu)); k = 2; }
    else { b[0] = (u8)(0xE0u | (c >> 12)); b[1] = (u8)(0x80u | ((c >> 6) & 0x3Fu)); b[2] = (u8)(0x80u | (c & 0x3Fu)); k = 3; }
    if (n + k >= cap) return n;
    for (u32 i = 0; i < k; i++) out[n + i] = (char)b[i];
    return n + k;
}

static void lfn_store(u16 *chars, u32 *total, const u8 *e) {
    u32 seq = e[0] & 0x1Fu;
    if (!seq || seq > 20u) return;
    if (e[0] & 0x40u) *total = seq * 13u;
    u32 base = (seq - 1u) * 13u;
    if (base + 13u > 260u) return;
    const u8 *p = e;
    for (u32 i = 0; i < 5u; i++) chars[base + i] = rd16(p + 1u + i * 2u);
    for (u32 i = 0; i < 6u; i++) chars[base + 5u + i] = rd16(p + 14u + i * 2u);
    for (u32 i = 0; i < 2u; i++) chars[base + 11u + i] = rd16(p + 28u + i * 2u);
}

static void make_short_name(char *out, u32 cap, const u8 *e) {
    u32 n = 0;
    for (u32 i = 0; i < 8u && e[i] != ' '; i++) {
        char c = (char)e[i];
        if (i == 0 && (u8)c == 0x05u) c = (char)0xE5u;
        if (n + 1u < cap) out[n++] = c;
    }
    u32 ext = 0;
    while (ext < 3u && e[8u + ext] != ' ') ext++;
    if (ext) {
        if (n + 1u < cap) out[n++] = '.';
        for (u32 i = 0; i < ext; i++) if (n + 1u < cap) out[n++] = (char)e[8u + i];
    }
    out[n] = 0;
}

static void make_lfn_name(char *out, u32 cap, const u16 *chars, u32 total) {
    u32 n = 0;
    for (u32 i = 0; i < total && i < 260u; i++) {
        u16 c = chars[i];
        if (c == 0x0000u || c == 0xFFFFu) break;
        n = put_utf8(out, cap, n, c);
    }
    out[n < cap ? n : cap - 1u] = 0;
}

int zvc_sd_mount(ZvcSdFs *fs, ZvcSdBlockRead read, void *ctx, u32 part_lba) {
    u8 vbr[ZVC_SD_SECTOR];
    if (!fs || !read) return ZVC_SD_EIO;
    zero((u8 *)fs, sizeof(*fs));
    fs->read = read;
    fs->ctx = ctx;
    fs->part_lba = part_lba;
    fs->fat_cache_lba = 0xFFFFFFFFu;
    if (read(ctx, part_lba, vbr, 1) != 0) return ZVC_SD_EIO;
    if (vbr[510] != 0x55u || vbr[511] != 0xAAu) return ZVC_SD_EFORMAT;

    fs->bps = rd16(vbr + 11);
    if (fs->bps != ZVC_SD_SECTOR) return ZVC_SD_EBPS;
    fs->spc = vbr[13];
    if (!fs->spc || (fs->spc & (fs->spc - 1u)) || fs->spc > 128u) return ZVC_SD_EFORMAT;

    u32 reserved = rd16(vbr + 14);
    u32 fats = vbr[16];
    u32 fat_size = rd16(vbr + 22);
    u32 root_entries = rd16(vbr + 17);
    u32 total = rd16(vbr + 19);
    if (!fat_size) fat_size = rd32(vbr + 36);
    if (!total) total = rd32(vbr + 32);
    fs->root_cluster = rd32(vbr + 44);

    if (vbr[82] != 'F' || vbr[83] != 'A' || vbr[84] != 'T' || vbr[85] != '3' || vbr[86] != '2')
        return ZVC_SD_EFORMAT;
    if (reserved == 0u || fats == 0u || fats > 2u || fat_size == 0u ||
        root_entries != 0u || fs->root_cluster < 2u || total == 0u)
        return ZVC_SD_EFORMAT;

    fs->fat_lba = part_lba + reserved;
    fs->data_lba = fs->fat_lba + fats * fat_size;
    u32 data_sectors = total - reserved - fats * fat_size;
    if (data_sectors == 0u) return ZVC_SD_EFORMAT;
    fs->max_cluster = data_sectors / fs->spc + 2u;
    if (fs->root_cluster >= fs->max_cluster) return ZVC_SD_EFORMAT;
    return ZVC_SD_OK;
}

typedef void (*DirVisit)(void *user, const char *name, const u8 *entry);

/* Walk a directory chain; `visit` may return non-zero to stop. */
static int walk_dir(ZvcSdFs *fs, u32 start, DirVisit visit, void *user) {
    u16 lfn[260];
    u32 lfn_total = 0;
    char name[ZVC_SD_NAME_MAX + 4];
    u8 sec[ZVC_SD_SECTOR];
    u32 cluster = start;
    u32 guard = 0;

    if (cluster < 2u || cluster >= fs->max_cluster) return ZVC_SD_ENOENT;
    while (cluster >= 2u && cluster < FAT_EOC && cluster < fs->max_cluster) {
        if (++guard > fs->max_cluster) return ZVC_SD_EFORMAT;
        for (u32 s = 0; s < fs->spc; s++) {
            u32 lba = fs->data_lba + (cluster - 2u) * fs->spc + s;
            if (read_sector(fs, lba, sec)) return ZVC_SD_EIO;
            for (u32 k = 0; k < 16u; k++) {
                const u8 *e = sec + k * 32u;
                if (e[0] == 0x00u) return ZVC_SD_OK;
                if (e[0] == 0xE5u) { lfn_total = 0; continue; }
                u8 attr = e[11];
                if (attr == ATTR_LFN) { lfn_store(lfn, &lfn_total, e); continue; }
                if (attr & ATTR_VOLUME) { lfn_total = 0; continue; }
                if (lfn_total) make_lfn_name(name, ZVC_SD_NAME_MAX + 1u, lfn, lfn_total);
                else make_short_name(name, ZVC_SD_NAME_MAX + 1u, e);
                lfn_total = 0;
                visit(user, name, e);
            }
        }
        cluster = fat_next(fs, cluster);
    }
    return ZVC_SD_OK;
}

typedef struct {
    const char *want;
    u32 found;
    int stop;
} FindDir;

static void find_dir_visit(void *user, const char *name, const u8 *e) {
    FindDir *f = (FindDir *)user;
    if ((e[11] & ATTR_DIR) && !(e[11] & ATTR_VOLUME) && ci_eq(name, f->want)) {
        f->found = ((u32)rd16(e + 20) << 16) | rd16(e + 26);
        f->stop = 1;
    }
}

typedef struct {
    ZvcSdEntry *out;
    int max;
    int count;
} ListBin;

static void list_bin_visit(void *user, const char *name, const u8 *e) {
    ListBin *l = (ListBin *)user;
    if (l->count >= l->max) return;
    if ((e[11] & ATTR_DIR) || !(e[11] & ATTR_ARCHIVE) || !ci_suffix_bin(name)) return;
    ZvcSdEntry *d = &l->out[l->count++];
    u32 n = 0;
    while (name[n] && n + 1u < ZVC_SD_NAME_MAX) { d->name[n] = name[n]; n++; }
    d->name[n] = 0;
    d->size = rd32(e + 28);
    d->first_cluster = ((u32)rd16(e + 20) << 16) | rd16(e + 26);
}

int zvc_sd_list(ZvcSdFs *fs, const char *dir, ZvcSdEntry *out, int max) {
    FindDir f;
    ListBin l;
    int rc;
    if (!fs || !dir || !out || max <= 0) return ZVC_SD_EIO;
    f.want = dir;
    f.found = 0;
    f.stop = 0;
    rc = walk_dir(fs, fs->root_cluster, find_dir_visit, &f);
    if (rc != ZVC_SD_OK) return rc;
    if (!f.found) return ZVC_SD_ENOENT;
    l.out = out;
    l.max = max;
    l.count = 0;
    rc = walk_dir(fs, f.found, list_bin_visit, &l);
    if (rc != ZVC_SD_OK) return rc;
    return l.count;
}

int zvc_sd_read_pack(ZvcSdFs *fs, const ZvcSdEntry *entry, u8 *buf, u32 cap) {
    u8 sec[ZVC_SD_SECTOR];
    u32 done = 0;
    u32 cluster;
    u32 guard = 0;
    if (!fs || !entry || !buf) return ZVC_SD_EIO;
    if (entry->size == 0u || entry->size > cap) return ZVC_SD_EFULL;
    cluster = entry->first_cluster;
    while (done < entry->size && cluster >= 2u && cluster < FAT_EOC && cluster < fs->max_cluster) {
        if (++guard > fs->max_cluster) return ZVC_SD_EFORMAT;
        for (u32 s = 0; s < fs->spc && done < entry->size; s++) {
            u32 lba = fs->data_lba + (cluster - 2u) * fs->spc + s;
            u32 n = entry->size - done < ZVC_SD_SECTOR ? entry->size - done : ZVC_SD_SECTOR;
            if (read_sector(fs, lba, sec)) return ZVC_SD_EIO;
            cp(buf + done, sec, n);
            done += n;
        }
        if (done < entry->size) cluster = fat_next(fs, cluster);
    }
    return done == entry->size ? (int)done : ZVC_SD_EIO;
}

static u32 crc32_calc(const u8 *p, u32 n) {
    u32 c = 0xFFFFFFFFu;
    for (u32 i = 0; i < n; i++) {
        c ^= p[i];
        for (int b = 0; b < 8; b++) c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
    }
    return c ^ 0xFFFFFFFFu;
}

int zvc_sd_check_bundle(const u8 *data, u32 size) {
    static const u8 magic[8] = {'Z','V','L','O','O','K','0','1'};
    u32 ver, count, esz;
    if (!data || size < 24u) return ZVC_SD_EBUNDLE;
    for (u32 i = 0; i < 8u; i++) if (data[i] != magic[i]) return ZVC_SD_EBUNDLE;
    ver = rd32(data + 8);
    count = rd32(data + 12);
    esz = rd32(data + 16);
    if (ver != 1u || count == 0u || count > ZVC_SD_MAX_LOOKS || esz != ZVC_SD_ENTRY_SIZE)
        return ZVC_SD_EBUNDLE;
    if (size != 20u + count * esz + 4u) return ZVC_SD_EBUNDLE;
    if (crc32_calc(data, size - 4u) != rd32(data + size - 4u)) return ZVC_SD_ECRC;
    return (int)count;
}
