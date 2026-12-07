/*
 * vittil_js.c: a JavaScript crash record sent through the SDK's task
 * (vittil_js.h). Built only with CONFIG_VITTIL_JS_CRASH. One slot: the
 * record waits here until the task takes it, after the boot's own report or
 * when vittil_js_send wakes the task from its wait.
 */
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "vittil_js.h"
#include "vittil_priv.h"

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool waiting;          /* a record (or a bare `done`) is in the slot */
    const char *body;      /* the caller's, until done */
    vittil_js_done_t done;
    void *arg;
    TaskHandle_t task;     /* the SDK's task, once it has looked at the slot */
    vittil_js_stats_t stats; /* the runtime's values for the ping; set before vittil_start(), read by the task */
} js;

void vittil_js_instrumentation(vittil_js_stats_t stats)
{
    js.stats = stats;
}

size_t vittil_js_stats(char *dst, size_t n)
{
    return (js.stats && dst) ? js.stats(dst, n) : 0;
}

esp_err_t vittil_js_send(const char *body, vittil_js_done_t done, void *arg)
{
    portENTER_CRITICAL(&lock);
    if (js.waiting) {
        portEXIT_CRITICAL(&lock);
        return ESP_ERR_INVALID_STATE;
    }
    js.waiting = true;
    js.body = body;
    js.done = done;
    js.arg = arg;
    TaskHandle_t task = js.task;
    portEXIT_CRITICAL(&lock);
    if (task) {
        xTaskNotifyGive(task); /* past the boot's report: wake the task from its wait */
    }
    return ESP_OK;
}

static esp_err_t send_once(int *status)
{
    return vittil_post_small("/api/crashes", js.body, "JavaScript crash", status);
}

void vittil_js_round(void)
{
    portENTER_CRITICAL(&lock);
    js.task = xTaskGetCurrentTaskHandle();
    bool waiting = js.waiting;
    portEXIT_CRITICAL(&lock);
    if (!waiting) {
        return;
    }
    int status = -1;
    if (js.body) {
        vittil_round(send_once, "JavaScript crash", &status);
    }
    vittil_js_done_t done = js.done;
    void *arg = js.arg;
    portENTER_CRITICAL(&lock);
    js.waiting = false; /* before done, which may hand over the next */
    portEXIT_CRITICAL(&lock);
    if (done) {
        done(status, arg);
    }
}

void vittil_js_wait(TickType_t ticks)
{
    TimeOut_t start;
    vTaskSetTimeOutState(&start);
    while (ulTaskNotifyTake(pdTRUE, ticks)) {
        vittil_js_round();
        if (xTaskCheckForTimeOut(&start, &ticks)) { /* the rest of the wait, so a record never moves the ping */
            break;
        }
    }
}
