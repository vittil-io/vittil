# Vittil SDK for ESP-IDF: guide

Setting up beyond the quickstart: an ESPHome device, the example, the ELF
upload, the partition table, older ESP-IDF releases and the SDK's log lines.

- [Vittil on an ESPHome device](#vittil-on-an-esphome-device)
- [The quickstart example](#the-quickstart-example)
- [ELF upload](#elf-upload)
- [Partition table](#partition-table)
- [Older ESP-IDF releases](#older-esp-idf-releases)
- [Log lines](#log-lines)

## Vittil on an ESPHome device

For ESPHome on an ESP32 with the esp-idf framework (`esp32: framework:
type: esp-idf`). Add this to your device's yaml:

```yaml
external_components:
  - source: github://vittil-io/vittil
    components: [vittil]

vittil:
  project_key: !secret vittil_project_key
```

and your project key, from [Settings](https://app.vittil.io/settings) in the
Vittil app, to `secrets.yaml`:

```yaml
vittil_project_key: "ecr_your_project_key"
```

Then install the firmware as usual (`esphome run your-device.yaml`). The
component does the steps of the [quickstart](../README.md#quickstart) for you: it adds the SDK, keeps crashes in a
64 KB coredump partition it adds to the partition table, starts Vittil at
boot and puts ESPHome's own log lines in the crash's log tail. It leaves
ESPHome's crash handler as it is. The firmware version shown in Vittil is
your `esphome: project: version`, when you set one.

Optional, a test crash: a button that calls `abort()`.

```yaml
button:
  - platform: template
    name: "Vittil Test Crash"
    entity_category: diagnostic
    disabled_by_default: true
    on_press:
      - lambda: abort();
```

The build uploads its ELF as in [ELF upload](#elf-upload), so the crashes
decode.

## The quickstart example

[examples/quickstart](../examples/quickstart) is a complete project: it starts
Vittil, connects to Wi-Fi with ESP-IDF's `example_connect()`, and crashes on
purpose when you press the board's BOOT button.

You need an Espressif development board of one of the targets (the example
reads its BOOT button), ESP-IDF 5.5 or later, a 2.4 GHz Wi-Fi network and
your project key (sign up at [app.vittil.io](https://app.vittil.io) and copy
it from [Settings](https://app.vittil.io/settings)).
The esp32h2 and esp32p4 have no Wi-Fi: the example connects them by Ethernet
(the esp32p4 board's own port, a W5500 SPI module on the esp32h2), set in
`idf.py menuconfig` (Example Connection Configuration).

1. Get the example:

   ```
   git clone https://github.com/vittil-io/vittil.git
   cd vittil/examples/quickstart
   ```

2. Before anything else, fill in the three empty values in
   `sdkconfig.defaults`. Its first two lines are the two lines of the
   [quickstart](../README.md#quickstart)'s step 2:

   ```
   CONFIG_VITTIL_PROJECT_KEY="ecr_your_project_key"
   CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y

   CONFIG_EXAMPLE_WIFI_SSID="your network"
   CONFIG_EXAMPLE_WIFI_PASSWORD="your password"
   ```

   The file is read only when `sdkconfig` is made, at the first build.
   Filled it in after that? Delete `sdkconfig` and build again.

3. Set your board's chip first (esp32 is the default), for example:

   ```
   idf.py set-target esp32c3
   ```

4. Connect the board by USB, then build, flash and open the monitor:

   ```
   idf.py build flash monitor
   ```

   Add `-p PORT` when idf.py does not find the board; Ctrl+] leaves the
   monitor. Once it shows `I quickstart: press BOOT for a test crash` and
   `I vittil: ping delivered (HTTP 200)`, your device shows Live on Devices
   in the Vittil app.

5. Press BOOT. The device crashes and reboots:

   ```
   W quickstart: BOOT pressed: test crash
   abort() was called at PC 0x... on core 0
   ...
   I vittil: reset PANIC, coredump staged: yes
   I vittil: coredump uploaded, erased from flash
   ```

   The crash is on Issues, decoded against the ELF the build uploaded.

Not working? See [Troubleshooting the example](#troubleshooting-the-example).

### Troubleshooting the example

If the example does not connect, it keeps running offline and says what to
fix. Change the value in `idf.py menuconfig` (Example Connection
Configuration), then run `idf.py build flash monitor` again.

    E quickstart: no Wi-Fi name: set CONFIG_EXAMPLE_WIFI_SSID ...
      the network name is empty

    E quickstart: Wi-Fi password is N characters, a WPA password has at least 8 ...
      the password is too short to be right

    E quickstart: the network did not connect ...
      after 7 tries: a wrong name or password, or a 5 GHz-only network

A key problem shows in the SDK's own lines, see [Log lines](#log-lines).

## ELF upload

A crash is decoded against the ELF of the build that crashed. After the
link, the build runs `tools/elf_upload.py`, which sends `build/<project>.elf`
to Vittil with the project key from `sdkconfig`. `idf.py build` and
`idf.py flash` both run it, and so does a CI build: nothing is added to your
build commands. A GNU make build (ESP-IDF 3.3 to 4.4) runs it the same way,
from `make` and `make flash`.

- It runs once per new ELF. A build that leaves the ELF unchanged sends
  nothing, and an ELF Vittil already has is not stored twice.
- It never fails the build and prints nothing when the upload cannot be
  made: no network, the server down, a refused key. The next build tries
  again.
- It is skipped when the project key is empty.

To turn it off, set `CONFIG_VITTIL_ELF_UPLOAD=n`. An ELF can still be
uploaded by hand, on the crash's Issue page (Upload ELF), or from a script:

```
curl -X PUT -H "Authorization: Bearer $VITTIL_PROJECT_KEY" \
     --data-binary @build/<project>.elf \
     https://app.vittil.io/api/firmware/<build>/elf
```

`<build>` is the first 9 characters of the ELF's SHA-256
(`CONFIG_APP_RETRIEVE_LEN_ELF_SHA`), the build the device reports at boot.

## Partition table

Vittil sends the full coredump when the firmware has a coredump partition.
ESP-IDF's usual partition tables add it by themselves once
`CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH` is on. On your own table, make sure it
has a line like this, or add one:

```
coredump, data, coredump,, 64K
```

Any partition of type data and subtype coredump works, whatever its name. A
smaller one works too: Vittil fits the dump to it.

A device already in the field cannot get a new partition: an OTA update does
not change the partition table. To get a coredump from such a device, set
`CONFIG_VITTIL_COREDUMP_NVS=y` together with
`CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y`. The dump is then written into the
partition named `nvs` and fitted to it (at most 64 KB is used). On the next
boot Vittil copies it to the heap and erases the partition before your
application starts NVS, then sends the copy and frees it. Your code does not
change. The cost is that a crash erases everything NVS held, as on a new
device, so use it only when your firmware can start from an empty NVS. A
table that has a coredump partition always uses that partition. The NVS
setting then does nothing, and NVS is never touched.

With no coredump partition and the NVS setting off, the device sends
the crash details. The start line at boot says which one a device sends.

## Older ESP-IDF releases

Vittil works on ESP-IDF 3.3 and later, with CMake and with GNU make. On a
release before 5.5, a few things differ from the
[quickstart](../README.md#quickstart).

Add the SDK as a folder in your project, in place of its step 1:

```
git clone https://github.com/vittil-io/vittil.git components/vittil
```

- Before 4.3: the coredump option has an older name,
  `CONFIG_ESP32_ENABLE_COREDUMP_TO_FLASH=y`.
- 4.1 and 4.2: the device sends the crash details. The full coredump is not
  supported there, and a build with it on stops with one line.
- 4.3 to 5.0: the coredump runs close to the limit of ESP-IDF's default
  coredump stack. If your build adds to the panic path, raise
  `CONFIG_ESP_COREDUMP_STACK_SIZE`.
- 3.3: an `abort()` shows without its "abort() was called at PC" line. The
  backtrace is complete. The ELF upload needs Python 3.

Tested on boards: an ESP32 on 3.3.6, 4.0.4, 4.2.5, 4.4.8, 5.0.9, 5.1.7, 5.5.5
and 6.1, an ESP32-S3 and an ESP32-C6 on 5.5.5.

## Log lines

All lines carry the tag `vittil`. A healthy device logs the start line at
boot, one line per report and the first ping, then nothing.

    W no project key: the server will refuse every send
      CONFIG_VITTIL_PROJECT_KEY is empty, or sdkconfig still holds an older value

    W CONFIG_VITTIL_PROJECT_KEY is not a Vittil project key ...
      copy the key again from Settings

    E project key refused (HTTP 401): nothing more is sent until the next boot
      a wrong or rotated key

    W coredump partition N bytes, a dump needs at least M ...
      the partition is too small for any dump; the device sends the crash details

    W ... waiting: no network for 60 s
      the SDK waits for your application's network

    W ... failed (...), retry 1 of 5 in 23 s
      the server was not reached; the SDK retries

Back to the [README](../README.md).
