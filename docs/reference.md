# Vittil SDK for ESP-IDF: reference

How the SDK works, every setting, your own transport, logger or runtime,
and what the SDK costs.

- [How it works](#how-it-works)
- [Configuration](#configuration)
- [Your own transport, logger or runtime](#your-own-transport-logger-or-runtime)
- [Footprint](#footprint)

## How it works

`vittil_start()` reads the device's identity (the factory MAC as the device
id, the firmware version and the ELF's SHA-256 from the app descriptor) and
starts one task. The task:

- reports the last crash, once per boot: a coredump staged in flash is
  uploaded and erased when the server has it (kept for the next boot
  otherwise); the crash details are sent when there is no coredump; a crash
  reset that left neither is reported with its reset reason;
- then pings the server every 30 minutes, so the device shows Live, and
  Offline after a day of silence. Each ping carries the system heap as it
  is then (free, least free since boot, largest block): the device's page
  shows the last 12 readings, and a crash keeps the readings from before it.

`vittil_start()` never blocks. Call it once, before or after your network is
up: the task waits for the network and never brings it up itself. Set the
clock (SNTP) to get crash times; otherwise a crash is stamped when it
arrives.

What a crash sends depends on the device's setup:

- A coredump, with a coredump partition (or in the NVS partition, with
  `CONFIG_VITTIL_COREDUMP_NVS`): every task's backtrace, stacks and
  local variables, the global and static variables, the last log lines (not
  the heap). When the partition is too small, the variables are cut first
  (.bss, then .data, from their ends), then the other tasks' stacks; the
  crashed task and the log lines are never cut, and the Issue names what was
  left out.
- The crash details, when no coredump is kept: the cause and fault address,
  the abort or assert line, the crashed task's registers and backtrace, the
  last log lines (about six), the firmware version and build. They are kept in memory a
  reboot does not clear and checked by a CRC32 at the next boot.
- The reset reason alone, when the crash details are turned off too.

Every request is HTTPS to app.vittil.io with your project key. The key can
only send crashes, pings and ELFs into its own project, and it is never
written to the log.

## Configuration

`idf.py menuconfig`, under Vittil. Only the project key is needed. The key
can also come from the `VITTIL_PROJECT_KEY` environment variable when the
build first creates `sdkconfig`, for a CI. `sdkconfig.defaults` is read only
for settings `sdkconfig` does not hold yet, so on a project built before,
put the two quickstart lines in `sdkconfig` itself.

With coredump to flash on, Vittil turns on three coredump settings itself:
the dump on its own stack, the first crash of a crash loop kept until it is
uploaded, and the global and static variables in the dump.

Under Advanced, each with its help in menuconfig:

    CONFIG_VITTIL_ELF_UPLOAD         y      upload the ELF at every build that changes it
    CONFIG_VITTIL_PING               y      the ping; n sends the crash report and nothing else
    CONFIG_VITTIL_PING_INTERVAL_S    1800   seconds between pings; vittil_set_ping_interval() changes it at run time
    CONFIG_VITTIL_LOG_RING_BYTES     2048   log kept for the coredump, about 25 lines
    CONFIG_VITTIL_WRITER             y      fit the dump to the partition, with the variables
    CONFIG_VITTIL_COREDUMP_NVS       n      no coredump partition: keep the dump in the NVS partition
    CONFIG_VITTIL_SUMMARY            y      the crash details when there is no coredump
    CONFIG_VITTIL_SUMMARY_LOG_BYTES  512    log kept with the crash details, about six lines
    CONFIG_VITTIL_TRANSPORT_APP      n      send through the application's own transport
    CONFIG_VITTIL_JS_CRASH           n      send a JavaScript runtime's crash record

A firmware that carries the SDK as an option of its own, off until its users
turn it on, has that option select `VITTIL_ENABLE` and defines
`VITTIL_HOST_OPTION` in its Kconfig:

    config MYFW_VITTIL
        bool "Vittil crash reports"
        default n
        select VITTIL_ENABLE

    config VITTIL_HOST_OPTION
        bool
        default y

With the option off nothing of the SDK is compiled or linked, and the
firmware is the one it would be without the component. Without those two
symbols `CONFIG_VITTIL_ENABLE` is on, and can be turned off by hand.

### Key and version at run time

An application that does not have its key at build time, or whose version
is not the app descriptor's (`PROJECT_VER`), sets them before
`vittil_start()`:

```c
vittil_set_key("ecr_...");    /* in place of CONFIG_VITTIL_PROJECT_KEY */
vittil_set_version("1.2.0");  /* sent with every crash and ping */
vittil_start();
```

Both are copied. A key that is not a Vittil project key, or an empty
version, is refused with `ESP_ERR_INVALID_ARG` and one log line, and
nothing changes; after `vittil_start()` both return `ESP_ERR_INVALID_STATE`.
The build uploads the ELF only with the key in `CONFIG_VITTIL_PROJECT_KEY`.

## Your own transport, logger or runtime

An application can carry Vittil's requests on its own HTTP path, hand its
own logger's lines to the crash's log tail, or send the reports from a
runtime of its own.

### Transport

By default Vittil sends through ESP-IDF's HTTP client over HTTPS. An
application that already uses it shares the whole stack with Vittil. One
that has no HTTPS of its own links ESP-IDF's HTTP client, TLS and root
certificate bundle for Vittil, which is most of the flash Vittil appears to
cost on such a build.

An application that has an HTTP path of its own (its own client, its own
certificates) can carry Vittil's requests instead. Set
`CONFIG_VITTIL_TRANSPORT_APP=y` and register three functions before
`vittil_start()`; ESP-IDF's HTTP client is then not linked for Vittil:

```c
#include "vittil.h"

/* Open a POST of len bytes to url, with the headers
 * Content-Type: application/json and Authorization: auth (NULL: no header).
 * Return the connect error; Vittil logs and retries it. */
static esp_err_t my_begin(const char *url, const char *auth, size_t len, void **handle);
/* Send one piece of the body; ESP_FAIL when the connection dropped it. */
static esp_err_t my_write(void *handle, const void *data, size_t len);
/* Finish and free the handle on every path. whole: the body went entirely,
 * read the answer and return its HTTP status (-1 when none came).
 * Not whole: the body is short, free without reading and return -1. */
static int my_end(void *handle, bool whole);

static const vittil_transport_t my_transport = { my_begin, my_write, my_end };

void app_main(void)
{
    vittil_set_transport(&my_transport);
    vittil_start();
}
```

Vittil calls them from its own task, one request at a time: a ping's body
is under 256 bytes, a coredump's up to the partition's size, written in
pieces of 3,072 bytes. `vittil_start()` refuses to start until a transport
is registered. The URL is `https://app.vittil.io/api/...`; the transport
verifies the server itself.

A firmware that always sends through its own path defines
`VITTIL_HOST_TRANSPORT` in its Kconfig, and the application's transport is
the default for every build of it:

    config VITTIL_HOST_TRANSPORT
        bool
        default y

### Your own logger

The crash's log tail is the last lines of the device's log: the SDK hooks
ESP-IDF's log output (`esp_log_set_vprintf`) at `vittil_start()`, so every
`ESP_LOGx` line goes into the tail by itself. A logger that owns that hook
itself, or prints by its own path (ESPHome's logger, a custom one), hands
its lines to the SDK, one call per line, and they are the tail:

```c
#include "vittil.h"

/* Called by your logger with each line it writes. */
static void my_logger_line(const char *line, size_t len)
{
    vittil_log_line(line, len);
}
```

Nothing is printed by the call. A line is cut at 159 bytes; the tail holds
the newest `CONFIG_VITTIL_LOG_RING_BYTES` of what both paths wrote. The
dashboard reads a line in ESP-IDF's shape, `I (1234) tag: message`, into its
columns; any other shape is shown as it came.

### A runtime that sends the reports itself

A runtime with its own networking (a JavaScript engine, say) can send the
crash details itself instead of calling `vittil_start()`. The details are
kept by the panic hook whether or not the SDK was started; at the next boot
the runtime takes them, posts them to `/api/crashes` as `summary_b64` with the
crashed build's id as `build_id`, and clears them once the server answers:

```c
vittil_crash_summary_t summary;
if (vittil_crash_summary(&summary)) {
    /* base64 of summary.size bytes at summary.bytes as "summary_b64",
     * summary.build_id as "build_id", "<device>-s%08x" of summary.crc as
     * "event_id", summary.uptime_us / 1000 as "uptime_ms" */
    vittil_crash_summary_clear(); /* after the server has it */
}
```

`vittil_log_line()` works without `vittil_start()` too, so the runtime's own
log lines ride with the crash details.

### A JavaScript runtime's crash record

A JavaScript runtime on top of the SDK (the [Moddable module](../moddable) is
one) catches its own failures and hands the SDK the record to send. Set
`CONFIG_VITTIL_JS_CRASH=y`; off, nothing of it is built:

```c
#include "vittil_js.h"

static void sent(int status, void *arg); /* the HTTP status, -1 when not sent */

vittil_js_send(body, sent, NULL); /* the whole JSON body for /api/crashes */
```

The SDK's task posts it after the boot's own report when it is handed over
before that has finished (before `vittil_start()` too), otherwise at once,
with the SDK's key, its wait for the network and its retries. The body
stays unchanged until `sent` is called, on the SDK's task. One record at a
time: a second before the first has ended is refused with
`ESP_ERR_INVALID_STATE`. With a NULL body nothing is sent and `sent` only
says the round has ended.

## Footprint

Measured on the quickstart example, ESP-IDF 5.5.5, esp32:

- Flash: 12.3 KB of code.
- RAM: 9.0 KB of .bss, most of it the task's 6 KB stack, and 2.3 KB of .data
  for the log ring. Reserved at boot.
- IRAM: 1,022 bytes, the code that runs inside the panic handler.
- RTC memory: 1,088 bytes for the crash details.
- Heap: the HTTP client and TLS while a request is open, and 7.2 KB more
  during an upload; all of it freed when the request ends.
- Network: one ping every 30 minutes; one upload per crash.

These are Vittil's own bytes. On an application with no HTTPS of its own,
ESP-IDF's HTTP client, TLS and root certificate bundle are linked for
Vittil as well, about 200 KB of flash; an application that already uses
HTTPS shares them, and one with its own HTTP path can carry Vittil's
requests itself (see [Transport](#transport)).

Back to the [README](../README.md).
