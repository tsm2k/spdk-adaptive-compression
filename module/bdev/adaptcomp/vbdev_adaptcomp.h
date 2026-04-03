#ifndef VBDEV_ADAPTCOMP_H
#define VBDEV_ADAPTCOMP_H

#include "spdk/stdinc.h"
#include "spdk/bdev_module.h"
#include "spdk/json.h"
#include "spdk/jsonrpc.h"
#include "spdk/log.h"
#include "spdk/rpc.h"

#ifdef __cplusplus
extern "C" {
#endif

enum adaptcomp_route {
    ADAPTCOMP_ROUTE_BYPASS = 0,
    ADAPTCOMP_ROUTE_COMP   = 1,
};

struct vbdev_adaptcomp {
    struct spdk_bdev vbdev;
    char *name;

    struct spdk_bdev *comp_bdev;
    struct spdk_bdev *bypass_bdev;

    struct spdk_bdev_desc *comp_desc;
    struct spdk_bdev_desc *bypass_desc;

    uint32_t blocklen;
    uint64_t blockcnt;

    uint64_t chunk_size_bytes;
    uint64_t chunk_size_blocks;
    uint64_t num_chunks;

    /* Per-chunk route metadata:
     * 0 = bypass/encrypt-only path
     * 1 = compress->encrypt path
     */
    uint8_t *chunk_route;

    /* Sliding window of recent sample compression ratios. */
    double history_window[8];
    uint32_t history_pos;
    uint32_t history_count;
    double history_sum;

    /* Stats */
    uint64_t total_writes;
    uint64_t compressed_writes;
    uint64_t bypass_writes;
    uint64_t borderline_writes;
    uint64_t total_reads;
    uint64_t bytes_to_comp;
    uint64_t bytes_to_bypass;
    double rs_sum;

    TAILQ_ENTRY(vbdev_adaptcomp) link;
};

TAILQ_HEAD(vbdev_adaptcomp_tailq, vbdev_adaptcomp);
extern struct vbdev_adaptcomp_tailq g_adaptcomp_bdevs;

struct adaptcomp_channel {
    struct spdk_io_channel *comp_ch;
    struct spdk_io_channel *bypass_ch;
};

struct adaptcomp_io_ctx {
    struct vbdev_adaptcomp *ac;
    bool use_compress;
    uint64_t offset_blocks;
    uint64_t num_blocks;
};

int bdev_adaptcomp_create(const char *name,
                          const char *comp_bdev_name,
                          const char *bypass_bdev_name,
                          uint64_t chunk_size_mb,
                          struct vbdev_adaptcomp **_ac);

int bdev_adaptcomp_delete(const char *name);

struct vbdev_adaptcomp *bdev_adaptcomp_find_by_name(const char *name);

#ifdef __cplusplus
}
#endif

#endif /* VBDEV_ADAPTCOMP_H */

