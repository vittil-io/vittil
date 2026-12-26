# Vittil SDK for ESP-IDF

Crash reports from ESP32 devices in the field. When a device crashes, the
SDK sends the crash to [Vittil](https://vittil.io) on the next boot, where it
is decoded against your build's ELF: the cause, the backtrace with file and
line, the task, the registers, the variables and the last log lines.

- Requires ESP-IDF 3.3 or later. On a release before 5.5, see
  [Older ESP-IDF releases](docs/guide.md#older-esp-idf-releases).
- Targets: esp32, esp32s2, esp32s3, esp32c2, esp32c3, esp32c5, esp32c6,
  esp32c61, esp32h2, esp32p4.
- One call, `vittil_start()`, and two lines of configuration.

## Quickstart

1. Add the SDK to your project:

   ```
   idf.py add-dependency "vittil-io/vittil^0.2.0"
   ```

2. Sign up at [app.vittil.io](https://app.vittil.io) and copy your project
   key from [Settings](https://app.vittil.io/settings). Add these two lines
   to the end of `sdkconfig`.

   ```
   CONFIG_VITTIL_PROJECT_KEY="ecr_your_project_key"
   CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y
   ```

   Using a custom partition table? See [Partition table](docs/guide.md#partition-table).

3. Start Vittil in `app_main`:

   ```c
   #include "vittil.h"

   void app_main(void)
   {
       vittil_start();
       /* your code */
   }
   ```

   Your app brings up its network as usual (Wi-Fi, Ethernet or any other);
   Vittil sends once it is up.

4. Build and flash:

   ```
   idf.py build flash monitor
   ```

   The monitor shows, once at boot:

   ```
   I vittil: start: device <id>, fw <version>, build <sha>; server https://app.vittil.io, key set; a crash sends its coredump (partition 65536 bytes, fitted to it); ping every 1800 s
   I vittil: ping delivered (HTTP 200), every 1800 s from here
   ```

   Your device shows Live on Devices in the Vittil app. The build also
   uploads its ELF, which decodes the crashes, and says so once per new
   build:

   ```
   vittil: ELF <build> uploaded
   ```

5. Optional, a test crash: call `abort()` once. After the reboot the crash
   is on Issues, decoded.

Other ways to start:

- [An ESPHome device](docs/guide.md#vittil-on-an-esphome-device): a few lines in your device's yaml.
- [A Moddable app](moddable), XS JavaScript on an ESP32: catches the app's
  unhandled exceptions and rejections and memory full, with the stack, the
  failing frames' variables and the app's trace() lines, as well as native
  crashes. Its README has the two steps.
- [The example](docs/guide.md#the-quickstart-example): a complete project that crashes on purpose
  when you press the board's BOOT button.

## Documentation

- [Guide](docs/guide.md): an ESPHome device, the example and its
  troubleshooting, the ELF upload, the partition table, older ESP-IDF
  releases, the log lines.
- [Reference](docs/reference.md): how it works, every setting, the key and
  version at run time, your own transport, logger or runtime, the footprint.

## License

Apache-2.0. See [LICENSE](LICENSE).
