/* SD hot-import data layer for A7C (M10.4).
 *
 * Freestanding: no libc, caller supplies a 512-byte-sector block reader.
 * Scope: read-only FAT32 mount + directory walk + ZVLOOK01 verification.
 * The card on A7C is FAT32, so the blueprint's exFAT parser is not reused.
 */
#ifndef ZVC_SD_H
#define ZVC_SD_H

#include <stdint.h>

#define ZVC_SD_MAX_PACKS   8
#define ZVC_SD_NAME_MAX    64
#define ZVC_SD_PACK_MAX    65536u
#define ZVC_SD_SECTOR      512u
#define ZVC_SD_ENTRY_SIZE  2156u
#define ZVC_SD_MAX_LOOKS   18u

/* Read `n_sectors` 512-byte units starting at `lba`; return 0 on success. */
typedef int (*ZvcSdBlockRead)(void *ctx, uint32_t lba, void *dst, uint32_t n_sectors);

typedef struct {
    char name[ZVC_SD_NAME_MAX];  /* UTF-8, NUL-terminated */
    uint32_t size;
    uint32_t first_cluster;
} ZvcSdEntry;

typedef struct {
    ZvcSdBlockRead read;
    void *ctx;
    uint32_t part_lba;      /* partition start LBA (A7C: 2048) */
    uint16_t bps;           /* bytes per sector, must be 512 */
    uint8_t spc;            /* sectors per cluster */
    uint32_t fat_lba;       /* absolute LBA of FAT #0 (after part_lba) */
    uint32_t data_lba;      /* absolute LBA of data region */
    uint32_t root_cluster;
    uint32_t max_cluster;
    uint32_t fat_cache_lba;
    uint8_t fat_cache[ZVC_SD_SECTOR];
} ZvcSdFs;

/* Runtime binding filled by boot for menu callbacks (see doc 30/00 §5.1). */
#define ZVC_SD_ABI_VERSION 1u
typedef struct {
    uint32_t abi;
    uint32_t view_base;
    uint32_t libobj_base;
    uint32_t da_ctx;
    uint32_t sd_row;
    uint32_t state;
    uint32_t enter;
    uint32_t draw;
    uint32_t confirm;
    uint32_t label_direct;
    uint32_t save_config;
    uint32_t close_popup;
    uint32_t reserved[4];
} ZvcSdBinding;

/* Return codes. */
#define ZVC_SD_OK          0
#define ZVC_SD_EIO        -1
#define ZVC_SD_EFORMAT    -2
#define ZVC_SD_EBPS       -3
#define ZVC_SD_ENOENT     -4
#define ZVC_SD_EFULL      -5
#define ZVC_SD_EBUNDLE    -6
#define ZVC_SD_ECRC       -7

int zvc_sd_mount(ZvcSdFs *fs, ZvcSdBlockRead read, void *ctx, uint32_t part_lba);
/* List `*.BIN` files inside `dir` (e.g. "ZVC"); returns count or negative. */
int zvc_sd_list(ZvcSdFs *fs, const char *dir, ZvcSdEntry *out, int max);
/* Copy one package into `buf`; returns size or negative. */
int zvc_sd_read_pack(ZvcSdFs *fs, const ZvcSdEntry *entry, uint8_t *buf, uint32_t cap);
/* ZVLOOK01 header/length/CRC check; returns look count or negative. */
int zvc_sd_check_bundle(const uint8_t *data, uint32_t size);

#endif
