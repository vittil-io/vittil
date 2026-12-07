/*
 * vittil_js.h: a JavaScript crash record sent through the SDK's task
 * (CONFIG_VITTIL_JS_CRASH, off by default; with it off nothing here is
 * built). For a JavaScript runtime on top of the SDK, such as the Moddable
 * module: the runtime captures the failure and builds the record, the SDK
 * sends it the way it sends its own report (the same transport, key, wait
 * for the network and retries).
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Called once per vittil_js_send, from the SDK's task, when the send has
 * ended: `status` is the HTTP status of the last answer, or -1 when none
 * came (or when there was no record). It may call vittil_js_send again. */
typedef void (*vittil_js_done_t)(int status, void *arg);

/* Hand one record to the SDK: `body` is the whole JSON body for
 * /api/crashes, a string the caller keeps unchanged until `done`. It is sent
 * after the boot's own report when given before that has finished (before
 * vittil_start() too), otherwise at once. A NULL `body` sends nothing and
 * only calls `done`, at the same point. `done` may be NULL. One record at a
 * time: ESP_ERR_INVALID_STATE while the one before has not ended. Never
 * blocks; any task. */
esp_err_t vittil_js_send(const char *body, vittil_js_done_t done, void *arg);

/* The runtime's own instrumentation for the ping, beside the system heap's
 * that the SDK sends. Called from the SDK's task as each ping's body is
 * built: it writes its values at `dst` as name=value pairs, each one after
 * a tab written as its JSON escape (backslash, t), whole pairs only, at
 * most `n` bytes and no 0 after them, and returns the bytes written. It may
 * wait for the runtime's own task, as a send does. Set once, before
 * vittil_start(); NULL (the default) adds nothing. */
typedef size_t (*vittil_js_stats_t)(char *dst, size_t n);
void vittil_js_instrumentation(vittil_js_stats_t stats);

#ifdef __cplusplus
}
#endif
