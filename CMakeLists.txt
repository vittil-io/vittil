# vittil, the device SDK of Vittil.
#
# The files: vittil.c the task and vittil_start(); vittil_transport.c the
# transport (ESP-IDF's HTTP client, or the application's three functions
# with CONFIG_VITTIL_TRANSPORT_APP, in which case nothing of esp_http_client
# is referenced and the linker leaves it and its TLS out, the requirement
# below notwithstanding: a requirement is a build, not a link; vittil_roots.h
# is the root certificate for https on a release before 4.3, whose client
# cannot take ESP-IDF's bundle); vittil_ping.c the identity, the ping and the retry;
# vittil_upload.c the boot facts, the staged dump streamed from the coredump
# partition, the no-dump event; vittil_record.c the record and the log ring,
# the wrap of the coredump entry; vittil_writer.c the ELF writer with the
# fit pass; vittil_summary.c the crash summary, kept in RTC or noinit memory
# when there is no dump; vittil_qemu_eth.c the emulator's network.
# Requirements: espcoredump and esp_partition for the dump, esp_timer for
# the crash time, xtensa or riscv (IDF_TARGET_ARCH) for the exception frame,
# hal for the chip revision in the dump's header, esp_rom for the panic-time
# prints, bootloader_support for esp_app_format.h, which espcoredump's
# private port header includes, lwip for the network check before ESP-IDF
# 5.1. Some of them became components of their own after 4.0; a release
# that has no component by one of these names keeps the same code in the
# older one named beside it, which is required in its place.
# Under GNU make (ESP-IDF 3.3 to 4.4) the build file is component.mk.
idf_build_get_property(vittil_arch IDF_TARGET_ARCH)
idf_build_get_property(vittil_idf_path IDF_PATH)
set(vittil_requires)
foreach(pair esp_app_format:app_update esp_partition:spi_flash esp_netif:tcpip_adapter
             esp_system:esp32 esp_hw_support:esp_common esp_timer:esp_common hal:soc)
    string(REPLACE ":" ";" pair ${pair})
    list(GET pair 0 name)
    if(NOT EXISTS "${vittil_idf_path}/components/${name}")
        list(GET pair 1 name)
    endif()
    list(APPEND vittil_requires ${name})
endforeach()
# vittil_js.c, a JavaScript crash record through the SDK's task, only with
# CONFIG_VITTIL_JS_CRASH.
if(CONFIG_VITTIL_JS_CRASH)
    set(vittil_js "vittil_js.c")
endif()
# A release without espcoredump's port (3.3, 4.0: the SDK brings its own,
# vittil_port.c) has no ESP_PANIC_HANDLER_IRAM to place anything by, and no
# linker fragment: the writer is in flash there (vittil_record.c, the entry).
set(vittil_lf linker.lf)
if(NOT EXISTS "${vittil_idf_path}/components/espcoredump/include_core_dump/esp_core_dump_common.h")
    set(vittil_lf)
endif()
# Off (CONFIG_VITTIL_ENABLE, for a firmware that carries the SDK as an option
# of its own): no source and no linker fragment, and nothing below this call.
# The requirements stay: a build reads them before it has the settings.
set(vittil_srcs "vittil.c" "vittil_ping.c" "vittil_transport.c"
                "vittil_upload.c" "vittil_qemu_eth.c"
                "vittil_record.c" "vittil_writer.c" "vittil_port.c" "vittil_summary.c" "vittil_nvs.c"
                ${vittil_js})
if(NOT CONFIG_VITTIL_ENABLE)
    set(vittil_srcs)
    set(vittil_lf)
endif()
idf_component_register(SRCS ${vittil_srcs}
                       INCLUDE_DIRS "include"
                       LDFRAGMENTS ${vittil_lf}
                       PRIV_REQUIRES esp_http_client lwip esp_event esp_eth espcoredump
                                     log mbedtls soc freertos ${vittil_arch} esp_rom
                                     bootloader_support ${vittil_requires})
if(NOT CONFIG_VITTIL_ENABLE)
    return()
endif()

# The record's fill in front of the stock coredump entry. panic.c calls
# esp_core_dump_write() from ESP-IDF 5.1 and esp_core_dump_to_flash() before
# it (vittil_idf.h names the same one to the compiler); the linker sends the
# call to its __wrap_ (vittil_record.c), which fills the record and calls
# the stock entry. Only when the dump goes to flash: panic.c calls the entry
# for a UART dump too, and a wrap without its __wrap_ definition is a link
# error.
set(vittil_dump ${CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH})
if(CONFIG_ESP32_ENABLE_COREDUMP_TO_FLASH) # the option's name on a release before 4.3
    set(vittil_dump y)
endif()
if(vittil_dump)
    # the partition read at startup, behind the stock's own esp_core_dump_init() (vittil_record.c)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_core_dump_init")
    if("${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}" VERSION_LESS 5.1)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_core_dump_to_flash")
    else()
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_core_dump_write")
    endif()
    if(CONFIG_VITTIL_COREDUMP_NVS)
        # a table with no coredump partition is answered with the NVS partition (vittil_nvs.c)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_partition_find_first"
                              "-u __wrap_esp_partition_find_first")
    endif()
else()
    message(WARNING "vittil: CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH is off, so a crash writes no coredump "
                    "(a crash summary is sent instead). Add CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y to sdkconfig.")
endif()

# The crash summary's hook in front of IDF's panic handler. The
# port's panic_handler.c calls esp_panic_handler(); the linker sends it to
# __wrap_esp_panic_handler (vittil_summary.c), which keeps the summary and
# calls the stock handler. Independent of the coredump settings: it is what
# a crash leaves when no dump can be written. Which entry the hook sits in
# front of is asked of the release's own header, not of its number:
#   no esp_private/panic_internal.h (before 4.2): the two entries that take
#     the raw frame, and newlib's assert for its line;
#   the header: esp_panic_handler.
set(vittil_panic_h "${vittil_idf_path}/components/esp_system/include/esp_private/panic_internal.h")
if(NOT EXISTS "${vittil_panic_h}")
    # before 4.2 the raw entries serve the summary and the dump's record
    if(CONFIG_VITTIL_SUMMARY OR vittil_dump)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=panicHandler"
                              "-Wl,--wrap=xt_unhandled_exception" "-Wl,--wrap=__assert_func")
    endif()
elseif(CONFIG_VITTIL_SUMMARY)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
endif()
# The abort or assert line, for the summary and for the record in a dump.
# A header with g_panic_abort_details: read from there. A header without it:
# panic_abort() is handed the line and keeps it where no other file can read
# it, so the linker sends its call to the SDK first (the cost: one more
# frame, the wrap's, in an abort's backtrace).
if((CONFIG_VITTIL_SUMMARY OR vittil_dump) AND EXISTS "${vittil_panic_h}")
    file(STRINGS "${vittil_panic_h}" vittil_abort_line REGEX "g_panic_abort_details")
    if(NOT vittil_abort_line)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=panic_abort")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE VITTIL_ABORT_LINE_WRAP=1)
    endif()
endif()

# The emulator transport on esp32c3: Espressif's QEMU maps its
# OpenCores Ethernet on the esp32c3 machine at 0x600CD000 on the Wi-Fi MAC's
# interrupt source (qemu esp-develop, hw/misc/esp32c3_reg.h and
# hw/riscv/esp32c3_intmatrix.h), while ESP-IDF's openeth driver takes both
# from the esp32's own headers, which the esp32c3's lack. Emulator builds
# only (CONFIG_VITTIL_QEMU_ETH); the two values go to the driver and to
# vittil_qemu_eth.c.
if(CONFIG_VITTIL_QEMU_ETH)
    # the emulator's peripherals made quiet before a restart (vittil_qemu_eth.c)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_restart_noos")
endif()
if(CONFIG_VITTIL_QEMU_ETH AND CONFIG_IDF_TARGET_ESP32C3)
    idf_component_get_property(vittil_eth_lib esp_eth COMPONENT_LIB)
    set(vittil_qemu_c3 DR_REG_EMAC_BASE=0x600CD000 ETS_ETH_MAC_INTR_SOURCE=ETS_WIFI_MAC_INTR_SOURCE)
    target_compile_definitions(${vittil_eth_lib} PRIVATE ${vittil_qemu_c3})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${vittil_qemu_c3})
endif()

# The writer (vittil_writer.c) replaces the stock ELF writer only. The
# stock panic path calls it through esp_core_dump_write_elf() up to IDF 5.0
# and again from 6.0 (6.0 dropped the binary format and the store alias;
# core_dump_common.c calls the writer by its own name, from another object
# file, so the wrap reaches it), and through esp_core_dump_store() on 5.1 to
# 5.x; the flash layer, the checksum and the port stay stock and are reached
# through espcoredump's private headers. Some releases keep the port's
# header in include_core_dump/port/<arch>.
if(CONFIG_VITTIL_WRITER)
    idf_component_get_property(vittil_coredump_dir espcoredump COMPONENT_DIR)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${vittil_coredump_dir}/include_core_dump")
    # the architecture from the build, or from the settings on a release whose build does not name it
    set(vittil_port_arch "${vittil_arch}")
    if(NOT vittil_port_arch AND CONFIG_IDF_TARGET_ARCH_RISCV)
        set(vittil_port_arch riscv)
    elseif(NOT vittil_port_arch)
        set(vittil_port_arch xtensa)
    endif()
    if(EXISTS "${vittil_coredump_dir}/include_core_dump/port/${vittil_port_arch}")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${vittil_coredump_dir}/include_core_dump/port/${vittil_port_arch}")
    endif()
    if(NOT vittil_lf)
        # no ELF writer to stand in front of: the stock's one writer
        set(vittil_writer_wrap esp_core_dump_write)
    elseif(IDF_VERSION_MAJOR GREATER_EQUAL 6 OR "${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}" VERSION_LESS 5.1)
        set(vittil_writer_wrap esp_core_dump_write_elf)
    else()
        set(vittil_writer_wrap esp_core_dump_store)
    endif()
    # -u: the wrap is asked for by espcoredump alone, which the linker reads
    # after this library; without it an application that never calls
    # vittil_start() would not link
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${vittil_writer_wrap}"
                          "-u __wrap_${vittil_writer_wrap}")
endif()

# The ELF upload after the link (CONFIG_VITTIL_ELF_UPLOAD): tools/elf_upload.py
# sends the app's ELF with the key from sdkconfig.json and writes the stamp
# only when the server has it; on any failure it prints nothing and removes
# the stamp, so the next build tries again, and it never fails the build. The
# app target depends on it, so `idf.py flash` runs it as `idf.py build` does.
# Added at the end of the project's CMakeLists, once the ELF's target exists;
# a build without that target or the app target gets no upload. Not in
# emulator builds, whose server is the emulator's host.
if(CONFIG_VITTIL_ELF_UPLOAD AND NOT CONFIG_VITTIL_PROJECT_KEY STREQUAL "" AND NOT CONFIG_VITTIL_QEMU_ETH
   AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.19)
    # the deferred call reads its arguments in the project's scope: they go by a property
    idf_build_get_property(vittil_python PYTHON)
    idf_build_get_property(vittil_sdkconfig_json SDKCONFIG_JSON)
    set_property(GLOBAL PROPERTY VITTIL_ELF_UPLOAD_COMMAND
                 ${vittil_python} ${CMAKE_CURRENT_LIST_DIR}/tools/elf_upload.py)
    set_property(GLOBAL PROPERTY VITTIL_ELF_UPLOAD_SDKCONFIG_JSON ${vittil_sdkconfig_json})
    function(vittil_elf_upload_add)
        get_property(command GLOBAL PROPERTY VITTIL_ELF_UPLOAD_COMMAND)
        get_property(sdkconfig_json GLOBAL PROPERTY VITTIL_ELF_UPLOAD_SDKCONFIG_JSON)
        set(elf ${CMAKE_PROJECT_NAME}.elf)
        if(NOT TARGET ${elf} OR NOT TARGET app)
            return()
        endif()
        set(stamp ${CMAKE_BINARY_DIR}/vittil_elf_upload.stamp)
        add_custom_command(OUTPUT ${stamp}
            COMMAND ${command} $<TARGET_FILE:${elf}> ${sdkconfig_json} ${stamp}
            DEPENDS ${elf}
            COMMENT "vittil: ELF upload"
            VERBATIM)
        add_custom_target(vittil_elf_upload ALL DEPENDS ${stamp})
        add_dependencies(app vittil_elf_upload)
    endfunction()
    cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL vittil_elf_upload_add)
endif()
