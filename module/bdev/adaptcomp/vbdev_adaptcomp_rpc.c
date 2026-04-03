#include "vbdev_adaptcomp.h"

#include "spdk/json.h"
#include "spdk/string.h"

struct rpc_bdev_adaptcomp_create {
    char *name;
    char *comp_bdev_name;
    char *bypass_bdev_name;
    uint64_t chunk_size_mb;
};

static void
free_rpc_bdev_adaptcomp_create(struct rpc_bdev_adaptcomp_create *req)
{
    free(req->name);
    free(req->comp_bdev_name);
    free(req->bypass_bdev_name);
}

static const struct spdk_json_object_decoder rpc_bdev_adaptcomp_create_decoders[] = {
    {"name", offsetof(struct rpc_bdev_adaptcomp_create, name), spdk_json_decode_string},
    {"comp_bdev_name", offsetof(struct rpc_bdev_adaptcomp_create, comp_bdev_name), spdk_json_decode_string},
    {"bypass_bdev_name", offsetof(struct rpc_bdev_adaptcomp_create, bypass_bdev_name), spdk_json_decode_string},
    {"chunk_size_mb", offsetof(struct rpc_bdev_adaptcomp_create, chunk_size_mb), spdk_json_decode_uint64, true},
};

static void
rpc_bdev_adaptcomp_create(struct spdk_jsonrpc_request *request,
                          const struct spdk_json_val *params)
{
    struct rpc_bdev_adaptcomp_create req = {};
    struct vbdev_adaptcomp *ac = NULL;
    struct spdk_json_write_ctx *w;
    int rc;

    req.chunk_size_mb = 1;

    if (params == NULL || spdk_json_decode_object(params,
            rpc_bdev_adaptcomp_create_decoders,
            SPDK_COUNTOF(rpc_bdev_adaptcomp_create_decoders),
            &req)) {
        spdk_jsonrpc_send_error_response(request, SPDK_JSONRPC_ERROR_INVALID_PARAMS, "invalid parameters");
        goto cleanup;
    }

    rc = bdev_adaptcomp_create(req.name, req.comp_bdev_name, req.bypass_bdev_name,
                               req.chunk_size_mb, &ac);
    if (rc != 0) {
        spdk_jsonrpc_send_error_response_fmt(request, rc,
                                             "bdev_adaptcomp_create failed: rc=%d", rc);
        goto cleanup;
    }

    w = spdk_jsonrpc_begin_result(request);
    spdk_json_write_string(w, ac->name);
    spdk_jsonrpc_end_result(request, w);

cleanup:
    free_rpc_bdev_adaptcomp_create(&req);
}

SPDK_RPC_REGISTER("bdev_adaptcomp_create", rpc_bdev_adaptcomp_create, SPDK_RPC_RUNTIME)

struct rpc_bdev_adaptcomp_delete {
    char *name;
};

static void
free_rpc_bdev_adaptcomp_delete(struct rpc_bdev_adaptcomp_delete *req)
{
    free(req->name);
}

static const struct spdk_json_object_decoder rpc_bdev_adaptcomp_delete_decoders[] = {
    {"name", offsetof(struct rpc_bdev_adaptcomp_delete, name), spdk_json_decode_string},
};

static void
rpc_bdev_adaptcomp_delete(struct spdk_jsonrpc_request *request,
                          const struct spdk_json_val *params)
{
    struct rpc_bdev_adaptcomp_delete req = {};
    int rc;

    if (params == NULL || spdk_json_decode_object(params,
            rpc_bdev_adaptcomp_delete_decoders,
            SPDK_COUNTOF(rpc_bdev_adaptcomp_delete_decoders),
            &req)) {
        spdk_jsonrpc_send_error_response(request, SPDK_JSONRPC_ERROR_INVALID_PARAMS, "invalid parameters");
        goto cleanup;
    }

    rc = bdev_adaptcomp_delete(req.name);
    if (rc != 0) {
        spdk_jsonrpc_send_error_response_fmt(request, rc,
                                             "bdev_adaptcomp_delete failed: rc=%d", rc);
        goto cleanup;
    }

    spdk_jsonrpc_send_bool_response(request, true);

cleanup:
    free_rpc_bdev_adaptcomp_delete(&req);
}

SPDK_RPC_REGISTER("bdev_adaptcomp_delete", rpc_bdev_adaptcomp_delete, SPDK_RPC_RUNTIME)

struct rpc_bdev_adaptcomp_get_stats {
    char *name;
};

static void
free_rpc_bdev_adaptcomp_get_stats(struct rpc_bdev_adaptcomp_get_stats *req)
{
    free(req->name);
}

static const struct spdk_json_object_decoder rpc_bdev_adaptcomp_get_stats_decoders[] = {
    {"name", offsetof(struct rpc_bdev_adaptcomp_get_stats, name), spdk_json_decode_string},
};

static void
rpc_bdev_adaptcomp_get_stats(struct spdk_jsonrpc_request *request,
                             const struct spdk_json_val *params)
{
    struct rpc_bdev_adaptcomp_get_stats req = {};
    struct vbdev_adaptcomp *ac;
    struct spdk_json_write_ctx *w;
    double avg_rs;

    if (params == NULL || spdk_json_decode_object(params,
            rpc_bdev_adaptcomp_get_stats_decoders,
            SPDK_COUNTOF(rpc_bdev_adaptcomp_get_stats_decoders),
            &req)) {
        spdk_jsonrpc_send_error_response(request, SPDK_JSONRPC_ERROR_INVALID_PARAMS, "invalid parameters");
        goto cleanup;
    }

    ac = bdev_adaptcomp_find_by_name(req.name);
    if (ac == NULL) {
        spdk_jsonrpc_send_error_response_fmt(request, -ENOENT,
                                             "adaptcomp bdev '%s' not found", req.name);
        goto cleanup;
    }

    avg_rs = ac->total_writes ? (ac->rs_sum / (double)ac->total_writes) : 0.0;

    w = spdk_jsonrpc_begin_result(request);
    spdk_json_write_object_begin(w);
    spdk_json_write_named_string(w, "name", ac->name);
    spdk_json_write_named_uint64(w, "chunk_size_bytes", ac->chunk_size_bytes);
    spdk_json_write_named_uint64(w, "total_writes", ac->total_writes);
    spdk_json_write_named_uint64(w, "compressed_writes", ac->compressed_writes);
    spdk_json_write_named_uint64(w, "bypass_writes", ac->bypass_writes);
    spdk_json_write_named_uint64(w, "borderline_writes", ac->borderline_writes);
    spdk_json_write_named_uint64(w, "total_reads", ac->total_reads);
    spdk_json_write_named_uint64(w, "bytes_to_comp", ac->bytes_to_comp);
    spdk_json_write_named_uint64(w, "bytes_to_bypass", ac->bytes_to_bypass);
    spdk_json_write_named_double(w, "avg_sample_ratio", avg_rs);
    spdk_json_write_object_end(w);
    spdk_jsonrpc_end_result(request, w);

cleanup:
    free_rpc_bdev_adaptcomp_get_stats(&req);
}

SPDK_RPC_REGISTER("bdev_adaptcomp_get_stats", rpc_bdev_adaptcomp_get_stats, SPDK_RPC_RUNTIME)

