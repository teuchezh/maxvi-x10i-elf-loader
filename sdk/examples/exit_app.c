/*
 * exit_app.c - test that api->app_exit() returns control to the loader
 * immediately (longjmp-style unwind), even from deep inside a call chain.
 */
#include "maxvi_abi.h"

volatile uint32_t exit_app_marker[4];

static int32_t deep_function(mv_api_t *api)
{
    exit_app_marker[0] = 0xE8170001u;
    api->app_exit(api, 5);
    exit_app_marker[1] = 0xBAD00001u;   /* must never be written */
    return 99;
}

int32_t app_main(mv_app_ctx_t *ctx)
{
    exit_app_marker[2] = ctx->api->magic;
    (void)deep_function(ctx->api);
    exit_app_marker[3] = 0xBAD00002u;
    return 99;
}
