/*
 * raw_entry.c - application without crt0: the entry point returns directly.
 * The loader must treat the return value in r0 as the exit code.
 */
#include "maxvi_abi.h"

volatile uint32_t raw_entry_marker[4];

int32_t raw_entry(mv_app_ctx_t *ctx)
{
    raw_entry_marker[0] = ctx->api->magic;
    raw_entry_marker[1] = ctx->api->abi_version;
    raw_entry_marker[2] = 0x600D0001u;
    return 7;
}
