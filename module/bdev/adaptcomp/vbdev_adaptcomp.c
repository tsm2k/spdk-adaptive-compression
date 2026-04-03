#include "vbdev_adaptcomp.h"

#include "spdk/bdev.h"
#include "spdk/env.h"
#include "spdk/string.h"
#include "spdk/thread.h"
#include "spdk/util.h"

#include <lz4.h>

struct vbdev_adaptcomp_tailq g_adaptcomp_bdevs = TAILQ_HEAD_INITIALIZER(g_adaptcomp_bdevs);

static int vbdev_adaptcomp_init(void);
static void vbdev_adaptcomp_fini(void);
static int vbdev_adaptcomp_get_ctx_size(void);

static int vbdev_adaptcomp_destruct(void *ctx);
static void vbdev_adaptcomp_submit_request(struct spdk_io_channel *ch, struct spdk_bdev_io *bdev_io);
static bool vbdev_adaptcomp_io_type_supported(void *ctx, enum spdk_bdev_io_type io_type);
static struct spdk_io_channel *vbdev_adaptcomp_get_io_channel(void *ctx);
static int vbdev_adaptcomp_dump_info_json(void *ctx, struct spdk_json_write_ctx *w);
static void vbdev_adaptcomp_write_config_json(struct spdk_bdev *bdev, struct spdk_json_write_ctx *w);

static const struct spdk_bdev_fn_table vbdev_adaptcomp_fn_table = {
	.destruct = vbdev_adaptcomp_destruct,
	.submit_request = vbdev_adaptcomp_submit_request,
	.io_type_supported = vbdev_adaptcomp_io_type_supported,
	.get_io_channel = vbdev_adaptcomp_get_io_channel,
	.dump_info_json = vbdev_adaptcomp_dump_info_json,
	.write_config_json = vbdev_adaptcomp_write_config_json,
};

static struct spdk_bdev_module adaptcomp_if = {
	.name = "adaptcomp",
	.module_init = vbdev_adaptcomp_init,
	.module_fini = vbdev_adaptcomp_fini,
	.get_ctx_size = vbdev_adaptcomp_get_ctx_size,
};

SPDK_BDEV_MODULE_REGISTER(adaptcomp, &adaptcomp_if)

static int
vbdev_adaptcomp_init(void)
{
	return 0;
}

static void
vbdev_adaptcomp_fini(void)
{
}

static int
vbdev_adaptcomp_get_ctx_size(void)
{
	return sizeof(struct adaptcomp_io_ctx);
}

static void
adaptcomp_bdev_event_cb(enum spdk_bdev_event_type type, struct spdk_bdev *bdev, void *event_ctx)
{
	struct vbdev_adaptcomp *ac = event_ctx;

	SPDK_NOTICELOG("adaptcomp: bdev event type=%d bdev=%s adaptcomp=%s\n",
		       type,
		       bdev ? spdk_bdev_get_name(bdev) : "unknown",
		       ac ? ac->name : "unknown");
}

static void
adaptcomp_history_update(struct vbdev_adaptcomp *ac, double rs)
{
	if (ac->history_count < SPDK_COUNTOF(ac->history_window)) {
		ac->history_window[ac->history_pos] = rs;
		ac->history_sum += rs;
		ac->history_count++;
		ac->history_pos = (ac->history_pos + 1) % SPDK_COUNTOF(ac->history_window);
		return;
	}

	ac->history_sum -= ac->history_window[ac->history_pos];
	ac->history_window[ac->history_pos] = rs;
	ac->history_sum += rs;
	ac->history_pos = (ac->history_pos + 1) % SPDK_COUNTOF(ac->history_window);
}

static double
adaptcomp_history_avg(struct vbdev_adaptcomp *ac, double fallback)
{
	if (ac->history_count == 0) {
		return fallback;
	}
	return ac->history_sum / (double)ac->history_count;
}

static inline uint64_t
adaptcomp_offset_blocks_to_chunk(const struct vbdev_adaptcomp *ac, uint64_t offset_blocks)
{
	return offset_blocks / ac->chunk_size_blocks;
}

static void
adaptcomp_mark_chunks(struct vbdev_adaptcomp *ac, uint64_t offset_blocks,
		      uint64_t num_blocks, bool use_compress)
{
	uint64_t first, last, i;
	uint8_t route;

	if (num_blocks == 0) {
		return;
	}

	first = adaptcomp_offset_blocks_to_chunk(ac, offset_blocks);
	last = adaptcomp_offset_blocks_to_chunk(ac, offset_blocks + num_blocks - 1);
	route = use_compress ? ADAPTCOMP_ROUTE_COMP : ADAPTCOMP_ROUTE_BYPASS;

	for (i = first; i <= last && i < ac->num_chunks; i++) {
		ac->chunk_route[i] = route;
	}
}

static int
adaptcomp_get_read_route(struct vbdev_adaptcomp *ac, uint64_t offset_blocks,
			 uint64_t num_blocks, bool *use_compress)
{
	uint64_t first, last, i;
	uint8_t route;

	if (num_blocks == 0) {
		return -EINVAL;
	}

	first = adaptcomp_offset_blocks_to_chunk(ac, offset_blocks);
	last = adaptcomp_offset_blocks_to_chunk(ac, offset_blocks + num_blocks - 1);

	if (first >= ac->num_chunks || last >= ac->num_chunks) {
		return -EINVAL;
	}

	route = ac->chunk_route[first];
	for (i = first + 1; i <= last; i++) {
		if (ac->chunk_route[i] != route) {
			return -ENOTSUP;
		}
	}

	*use_compress = (route == ADAPTCOMP_ROUTE_COMP);
	return 0;
}

static bool
adaptcomp_should_compress(struct vbdev_adaptcomp *ac,
			  const void *buf,
			  uint64_t io_len_bytes,
			  double *rs_out,
			  double *h_out,
			  bool *borderline_out)
{
	uint64_t sample_len;
	int max_dst;
	char *tmp = NULL;
	int compressed;
	double rs, h;
	bool use_compress = false;
	bool borderline = false;

	if (io_len_bytes == 0 || buf == NULL) {
		*rs_out = 1.0;
		*h_out = 1.0;
		*borderline_out = false;
		return false;
	}

	sample_len = spdk_min(io_len_bytes, (uint64_t)4096);
	max_dst = LZ4_compressBound((int)sample_len);
	tmp = malloc((size_t)max_dst);
	if (tmp == NULL) {
		*rs_out = 1.0;
		*h_out = 1.0;
		*borderline_out = false;
		return false;
	}

	compressed = LZ4_compress_default((const char *)buf, tmp, (int)sample_len, max_dst);
	free(tmp);

	if (compressed <= 0) {
		*rs_out = 1.0;
		*h_out = adaptcomp_history_avg(ac, 1.0);
		*borderline_out = false;
		return false;
	}

	rs = (double)compressed / (double)sample_len;
	h = adaptcomp_history_avg(ac, rs);

	if (rs <= 0.85) {
		use_compress = true;
	} else if (rs >= 0.95) {
		use_compress = false;
	} else {
		borderline = true;
		if (io_len_bytes < 16 * 1024) {
			use_compress = false;
		} else if (h <= 0.90) {
			use_compress = true;
		} else {
			use_compress = false;
		}
	}

	adaptcomp_history_update(ac, rs);

	*rs_out = rs;
	*h_out = h;
	*borderline_out = borderline;
	return use_compress;
}

static void
adaptcomp_child_io_done(struct spdk_bdev_io *child_io, bool success, void *cb_arg)
{
	struct spdk_bdev_io *parent_io = cb_arg;

	spdk_bdev_free_io(child_io);
	spdk_bdev_io_complete(parent_io,
			      success ? SPDK_BDEV_IO_STATUS_SUCCESS :
					SPDK_BDEV_IO_STATUS_FAILED);
}

static int
adaptcomp_ch_create_cb(void *io_device, void *ctx_buf)
{
	struct vbdev_adaptcomp *ac = io_device;
	struct adaptcomp_channel *ch = ctx_buf;

	memset(ch, 0, sizeof(*ch));

	ch->comp_ch = spdk_bdev_get_io_channel(ac->comp_desc);
	if (ch->comp_ch == NULL) {
		return -ENOMEM;
	}

	ch->bypass_ch = spdk_bdev_get_io_channel(ac->bypass_desc);
	if (ch->bypass_ch == NULL) {
		spdk_put_io_channel(ch->comp_ch);
		ch->comp_ch = NULL;
		return -ENOMEM;
	}

	return 0;
}

static void
adaptcomp_ch_destroy_cb(void *io_device, void *ctx_buf)
{
	struct adaptcomp_channel *ch = ctx_buf;
	(void)io_device;

	if (ch->comp_ch) {
		spdk_put_io_channel(ch->comp_ch);
	}
	if (ch->bypass_ch) {
		spdk_put_io_channel(ch->bypass_ch);
	}
}

static struct spdk_io_channel *
vbdev_adaptcomp_get_io_channel(void *ctx)
{
	struct vbdev_adaptcomp *ac = ctx;
	return spdk_get_io_channel(ac);
}

static bool
vbdev_adaptcomp_io_type_supported(void *ctx, enum spdk_bdev_io_type io_type)
{
	(void)ctx;

	switch (io_type) {
	case SPDK_BDEV_IO_TYPE_READ:
	case SPDK_BDEV_IO_TYPE_WRITE:
	case SPDK_BDEV_IO_TYPE_FLUSH:
	case SPDK_BDEV_IO_TYPE_RESET:
		return true;
	default:
		return false;
	}
}

static int
vbdev_adaptcomp_destruct(void *ctx)
{
	struct vbdev_adaptcomp *ac = ctx;

	TAILQ_REMOVE(&g_adaptcomp_bdevs, ac, link);

	spdk_io_device_unregister(ac, NULL);

	if (ac->comp_desc) {
		spdk_bdev_close(ac->comp_desc);
	}
	if (ac->bypass_desc) {
		spdk_bdev_close(ac->bypass_desc);
	}

	free(ac->chunk_route);
	free(ac->name);
	free(ac);

	return 0;
}

static int
vbdev_adaptcomp_dump_info_json(void *ctx, struct spdk_json_write_ctx *w)
{
	struct vbdev_adaptcomp *ac = ctx;
	double avg_rs = ac->total_writes ? (ac->rs_sum / (double)ac->total_writes) : 0.0;

	spdk_json_write_named_object_begin(w, "adaptcomp");
	spdk_json_write_named_string(w, "comp_bdev", spdk_bdev_get_name(ac->comp_bdev));
	spdk_json_write_named_string(w, "bypass_bdev", spdk_bdev_get_name(ac->bypass_bdev));
	spdk_json_write_named_uint64(w, "chunk_size_bytes", ac->chunk_size_bytes);
	spdk_json_write_named_uint64(w, "total_writes", ac->total_writes);
	spdk_json_write_named_uint64(w, "compressed_writes", ac->compressed_writes);
	spdk_json_write_named_uint64(w, "bypass_writes", ac->bypass_writes);
	spdk_json_write_named_uint64(w, "borderline_writes", ac->borderline_writes);
	spdk_json_write_named_uint64(w, "total_reads", ac->total_reads);
	spdk_json_write_named_double(w, "avg_sample_ratio", avg_rs);
	spdk_json_write_object_end(w);

	return 0;
}

static void
vbdev_adaptcomp_write_config_json(struct spdk_bdev *bdev, struct spdk_json_write_ctx *w)
{
	struct vbdev_adaptcomp *ac = bdev->ctxt;

	spdk_json_write_object_begin(w);
	spdk_json_write_named_string(w, "method", "bdev_adaptcomp_create");
	spdk_json_write_named_object_begin(w, "params");
	spdk_json_write_named_string(w, "name", ac->name);
	spdk_json_write_named_string(w, "comp_bdev_name", spdk_bdev_get_name(ac->comp_bdev));
	spdk_json_write_named_string(w, "bypass_bdev_name", spdk_bdev_get_name(ac->bypass_bdev));
	spdk_json_write_named_uint64(w, "chunk_size_mb", ac->chunk_size_bytes / (1024ULL * 1024ULL));
	spdk_json_write_object_end(w);
	spdk_json_write_object_end(w);
}

static void
vbdev_adaptcomp_submit_request(struct spdk_io_channel *ch, struct spdk_bdev_io *bdev_io)
{
	struct adaptcomp_channel *ac_ch = spdk_io_channel_get_ctx(ch);
	struct vbdev_adaptcomp *ac = bdev_io->bdev->ctxt;
	uint64_t offset_blocks, num_blocks, io_len_bytes;
	int rc;

	switch (bdev_io->type) {
	case SPDK_BDEV_IO_TYPE_WRITE: {
		struct iovec *iovs = bdev_io->u.bdev.iovs;
		int iovcnt = bdev_io->u.bdev.iovcnt;
		void *sample_buf;
		bool use_compress, borderline = false;
		double rs = 1.0, h = 1.0;

		if (iovs == NULL || iovcnt <= 0 || iovs[0].iov_base == NULL || iovs[0].iov_len == 0) {
			spdk_bdev_io_complete(bdev_io, SPDK_BDEV_IO_STATUS_FAILED);
			return;
		}

		offset_blocks = bdev_io->u.bdev.offset_blocks;
		num_blocks = bdev_io->u.bdev.num_blocks;
		io_len_bytes = num_blocks * ac->blocklen;
		sample_buf = iovs[0].iov_base;

		use_compress = adaptcomp_should_compress(ac, sample_buf, io_len_bytes, &rs, &h, &borderline);

		ac->total_writes++;
		ac->rs_sum += rs;
		if (borderline) {
			ac->borderline_writes++;
		}

		if (use_compress) {
			ac->compressed_writes++;
			ac->bytes_to_comp += io_len_bytes;
			adaptcomp_mark_chunks(ac, offset_blocks, num_blocks, true);

			rc = spdk_bdev_writev_blocks(ac->comp_desc, ac_ch->comp_ch, iovs, iovcnt,
						     offset_blocks, num_blocks,
						     adaptcomp_child_io_done, bdev_io);
		} else {
			ac->bypass_writes++;
			ac->bytes_to_bypass += io_len_bytes;
			adaptcomp_mark_chunks(ac, offset_blocks, num_blocks, false);

			rc = spdk_bdev_writev_blocks(ac->bypass_desc, ac_ch->bypass_ch, iovs, iovcnt,
						     offset_blocks, num_blocks,
						     adaptcomp_child_io_done, bdev_io);
		}

		if (rc != 0) {
			spdk_bdev_io_complete(bdev_io, SPDK_BDEV_IO_STATUS_FAILED);
		}
		return;
	}

	case SPDK_BDEV_IO_TYPE_READ: {
		struct iovec *iovs = bdev_io->u.bdev.iovs;
		int iovcnt = bdev_io->u.bdev.iovcnt;
		bool use_compress = false;

		offset_blocks = bdev_io->u.bdev.offset_blocks;
		num_blocks = bdev_io->u.bdev.num_blocks;
		ac->total_reads++;

		rc = adaptcomp_get_read_route(ac, offset_blocks, num_blocks, &use_compress);
		if (rc != 0) {
			spdk_bdev_io_complete(bdev_io, SPDK_BDEV_IO_STATUS_FAILED);
			return;
		}

		if (use_compress) {
			rc = spdk_bdev_readv_blocks(ac->comp_desc, ac_ch->comp_ch, iovs, iovcnt,
						    offset_blocks, num_blocks,
						    adaptcomp_child_io_done, bdev_io);
		} else {
			rc = spdk_bdev_readv_blocks(ac->bypass_desc, ac_ch->bypass_ch, iovs, iovcnt,
						    offset_blocks, num_blocks,
						    adaptcomp_child_io_done, bdev_io);
		}

		if (rc != 0) {
			spdk_bdev_io_complete(bdev_io, SPDK_BDEV_IO_STATUS_FAILED);
		}
		return;
	}

	case SPDK_BDEV_IO_TYPE_FLUSH:
	case SPDK_BDEV_IO_TYPE_RESET:
		spdk_bdev_io_complete(bdev_io, SPDK_BDEV_IO_STATUS_SUCCESS);
		return;

	default:
		spdk_bdev_io_complete(bdev_io, SPDK_BDEV_IO_STATUS_FAILED);
		return;
	}
}

struct vbdev_adaptcomp *
bdev_adaptcomp_find_by_name(const char *name)
{
	struct vbdev_adaptcomp *ac;

	TAILQ_FOREACH(ac, &g_adaptcomp_bdevs, link) {
		if (strcmp(ac->name, name) == 0) {
			return ac;
		}
	}
	return NULL;
}

int
bdev_adaptcomp_create(const char *name,
		      const char *comp_bdev_name,
		      const char *bypass_bdev_name,
		      uint64_t chunk_size_mb,
		      struct vbdev_adaptcomp **_ac)
{
	struct vbdev_adaptcomp *ac = NULL;
	uint64_t chunk_size_bytes;
	int rc;

	if (name == NULL || comp_bdev_name == NULL || bypass_bdev_name == NULL || _ac == NULL) {
		return -EINVAL;
	}

	if (bdev_adaptcomp_find_by_name(name) != NULL) {
		return -EEXIST;
	}

	chunk_size_bytes = chunk_size_mb * 1024ULL * 1024ULL;
	if (chunk_size_bytes == 0) {
		return -EINVAL;
	}

	ac = calloc(1, sizeof(*ac));
	if (ac == NULL) {
		return -ENOMEM;
	}

	ac->name = strdup(name);
	if (ac->name == NULL) {
		rc = -ENOMEM;
		goto err;
	}

	rc = spdk_bdev_open_ext(comp_bdev_name, true, adaptcomp_bdev_event_cb, ac, &ac->comp_desc);
	if (rc != 0) {
		goto err;
	}

	rc = spdk_bdev_open_ext(bypass_bdev_name, true, adaptcomp_bdev_event_cb, ac, &ac->bypass_desc);
	if (rc != 0) {
		goto err;
	}

	ac->comp_bdev = spdk_bdev_desc_get_bdev(ac->comp_desc);
	ac->bypass_bdev = spdk_bdev_desc_get_bdev(ac->bypass_desc);

	if (ac->comp_bdev == NULL || ac->bypass_bdev == NULL) {
		rc = -EINVAL;
		goto err;
	}

	if (spdk_bdev_get_block_size(ac->comp_bdev) != spdk_bdev_get_block_size(ac->bypass_bdev)) {
		rc = -EINVAL;
		goto err;
	}

	ac->blocklen = spdk_bdev_get_block_size(ac->comp_bdev);
	ac->blockcnt = spdk_min(spdk_bdev_get_num_blocks(ac->comp_bdev),
				spdk_bdev_get_num_blocks(ac->bypass_bdev));

	if ((chunk_size_bytes % ac->blocklen) != 0) {
		rc = -EINVAL;
		goto err;
	}

	ac->chunk_size_bytes = chunk_size_bytes;
	ac->chunk_size_blocks = chunk_size_bytes / ac->blocklen;
	ac->num_chunks = spdk_divide_round_up(ac->blockcnt, ac->chunk_size_blocks);

	ac->chunk_route = calloc(ac->num_chunks, sizeof(uint8_t));
	if (ac->chunk_route == NULL) {
		rc = -ENOMEM;
		goto err;
	}

	ac->vbdev.name = ac->name;
	ac->vbdev.product_name = "adaptcomp";
	ac->vbdev.blocklen = ac->blocklen;
	ac->vbdev.blockcnt = ac->blockcnt;
	ac->vbdev.write_cache = 0;
	ac->vbdev.ctxt = ac;
	ac->vbdev.fn_table = &vbdev_adaptcomp_fn_table;
	ac->vbdev.module = &adaptcomp_if;

	spdk_io_device_register(ac, adaptcomp_ch_create_cb, adaptcomp_ch_destroy_cb,
				sizeof(struct adaptcomp_channel), ac->name);

	rc = spdk_bdev_register(&ac->vbdev);
	if (rc != 0) {
		spdk_io_device_unregister(ac, NULL);
		goto err;
	}

	TAILQ_INSERT_TAIL(&g_adaptcomp_bdevs, ac, link);
	*_ac = ac;
	return 0;

err:
	if (ac != NULL) {
		if (ac->comp_desc) {
			spdk_bdev_close(ac->comp_desc);
		}
		if (ac->bypass_desc) {
			spdk_bdev_close(ac->bypass_desc);
		}
		free(ac->chunk_route);
		free(ac->name);
		free(ac);
	}
	return rc;
}

int
bdev_adaptcomp_delete(const char *name)
{
	struct vbdev_adaptcomp *ac;

	ac = bdev_adaptcomp_find_by_name(name);
	if (ac == NULL) {
		return -ENOENT;
	}

	spdk_bdev_unregister(&ac->vbdev, NULL, NULL);
	return 0;
}
