# Vittil for Moddable

Crash reports from ESP32 devices running Moddable (XS JavaScript).

## Use

Clone this repository:

    git clone https://github.com/vittil-io/vittil

Include the module's manifest in the app's manifest. The `send` below uses
Moddable's fetch, so include that too:

    "include": [
        "<where you cloned it>/vittil/moddable",
        "$(MODDABLE)/modules/web/fetch"
    ]

Put your project key from [app.vittil.io](https://app.vittil.io) and the
app's version in the same manifest. The key is an ESP-IDF setting, so its
value carries its own quotes:

    "esp32Config": {
        "CONFIG_VITTIL_PROJECT_KEY": "\"ecr_your_project_key\""
    },
    "config": {
        "vittil": {
            "version": "1.2.0"
        }
    }

With the key there, every build also uploads its ELF to Vittil, which is
what decodes a native crash. A `key` given to `start()` still works for the
reports; the build then uploads no ELF.

Then start it:

    import Vittil from "vittil";
    import config from "mc/config";
    import { fetch } from "fetch";

    async function send(url, headers, body) {
        const response = await fetch(url, { method: "POST", headers, body });
        return response.status;
    }

    await Vittil.start({ ...config.vittil, send });

Awaiting the start sends a waiting report before the app's own work. With
nothing waiting it returns at once. With a report waiting and no network or
no answer, Vittil waits for the network and retries for about 15 minutes, so
an app that must not wait calls `start()` without the await. A top-level
await needs `"defines": { "main": { "async": 1 } }` in the manifest.

From start on, every line the app prints with trace() still prints and is
also kept as the report's log tail (the last 1 KB). Nothing else changes in
the app.

`send(url, headers, body)` is the app's own HTTP POST, sync or async. It
returns the HTTP status or the response. Every request goes through it: the
crash reports and the ping. Neither the module nor the Vittil component
links HTTP or TLS of its own.

    start({ version, send, sendStream?, key?, build?, server? })
      sends whatever the last boot left, returns a Promise of the last
      crash report's status (undefined when nothing waited or no answer came)
    flush()
      sends a JavaScript record that is still waiting, now

## Ping

The device says who it is at start and every 30 minutes after, through the
same `send`, and the dashboard shows it Live or Offline. To turn it off, add
one line to the app's manifest:

    "esp32Config": {
        "CONFIG_VITTIL_PING": "n"
    }

`CONFIG_VITTIL_PING_INTERVAL_S` sets the interval in seconds (1800).

Each ping carries the instrumentation as it is at that moment (the values
listed under What it catches), so the pings are the device's history: the
dashboard keeps a device's last 12 readings, and a crash keeps the readings
from before it under each of its values. A shorter interval gives a finer
history. The values are read when the ping is built and written into its
body, about 300 bytes more in the request; nothing is kept in memory for
them between pings.

## Coredump

By default the device sends the crash details of a native crash and the
partition table stays as it is. An app that wants the full coredump (every
task's stack, the variables) brings three things:

    a partition table with a coredump partition
      "build": { "PARTITIONS_FILE": "./partitions.csv" }
    coredump to flash, in esp32Config
      "CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH": "y",
      "CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF": "y"
    a second function for start(), sendStream

A 64 KB dump is a body of about 87 KB, more than most devices can hold in
one piece. `sendStream(url, headers, read)` is `send` for such a body: in place
of the body it gets `read`, and `headers` has the body's Content-Length.

    read(count)
      the next count bytes of the body as an ArrayBuffer, fewer at the
      body's end, undefined after it. Throws when the body was cut short.

That is the shape of the HTTP client's onWritable:

    onWritable(count) {
        while (count)
            count = this.write(read(count));
    }

tests/coredump has a whole `sendStream` on Moddable's HTTP client (it also
closes the connection when `read` throws), with the partition table and the
manifest. `sendStream` returns what `send` returns.

Bodies up to 16 KB (the crash details, the JavaScript record, the ping)
still go through `send`. Without `sendStream` a dump is sent through `send`
only when its whole body fits in memory; otherwise it stays in flash.

## What it catches

    JavaScript failure:
      an unhandled exception, an unhandled rejection, or memory full.
      Caught by the XS abort hook (the manifest sets defines.xs.abortHook),
      saved to the "vittil" key-value domain before the restart. With it, the
      failing frames' arguments and locals, read from the XS stack while the
      hook runs (before the unwind): a short value each, a plain object's
      first fields. Not on a rejection, whose frames are gone by then.
      And what the device held at that moment: the system heap (free, least
      free since boot, largest block), the XS chunk heap and slot heap (used,
      peak, size), the stack and the keys (used, size), and in an
      instrumented build (mcconfig -i or -d) the open sockets, timers and
      files.
    native crash:
      a panic in C. Caught by the Vittil ESP-IDF component (pulled in by the
      manifest from the ESP Registry), kept in RTC memory, no core dump
      partition needed. The server decodes it against the build's ELF.
      With a coredump partition, the full coredump in its place (Coredump,
      above).

Both are sent after the next start as a POST to /api/crashes, by the Vittil
component's task: the native crash first, then the JavaScript record, each
with the component's wait for the network and its retries. A 2xx, or any
4xx but 429, clears the JavaScript record; anything else keeps it for the
next flush or start. A native crash that was not delivered is kept for the
next boot.

## Files

    vittil.js       the module
    vittil.c        the calls into the ESP-IDF component (its start, with
                    the app's send as its transport, whole or streamed,
                    and the JavaScript record), frames(), the frame walk,
                    and instrumentation(), the memory numbers, at a failure
                    and in each ping (both use XS's internal xsAll.h)
    manifest.json   storage, the abort hook, the component and its two
                    settings (the app's transport, the JavaScript record),
                    and the root certificates app.vittil.io chains to
                    (ca22, ca233, ca236) so the app's fetch can reach it
    tests/js        an exception, a rejection and memory full from a small
                    sensor loop, sent over fetch and TLS; config.vittil in
                    its manifest holds the key and the server
    tests/native    a C crash, sent the same way; its key is in esp32Config
    tests/coredump  the same C crash with a coredump partition, the dump
                    sent through sendStream

## Limits

- Release builds carry function names in the stack but no file and line.
- A JavaScript stack overflow skips the abort hook and is not reported.
- Variable values: none on a rejection; function-valued variables left out;
  an array or object to its first 8 items or fields, two levels down, the
  rest counted; strings cut at 32 characters; a buffer or typed array as its
  size and first 8 bytes in hex; an array of same-sized buffers as one line,
  "140 x ArrayBuffer 512 bytes = 71,680 bytes"; an instance as its class, a
  native handle with none as HostObject; at most 3,968 characters in all.
- A function that ends in a tail call (return f(...)) is not in the stack
  or the variables: XS drops its frame.
- An async function is listed twice in a stack, as XS lists it.
- A rejection is seen only after a garbage collection.
- Size: about 11 KB of the module's own in a release build.
