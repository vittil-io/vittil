# vittil under GNU make, the build system of ESP-IDF 3.3 and an option up to
# 4.4. CMakeLists.txt is the build file everywhere else and says what each
# file is. Here: the sources are this directory's, the public header is in
# include/, and vittil_js.c is built only with CONFIG_VITTIL_JS_CRASH.
# The ping needs no flag. The crash summary and the coredump hook in with
# the linker flags CMakeLists.txt explains, picked the same way: by what
# the release's panic_internal.h declares, and the dump's entry by the name
# it has on every release make builds (esp_core_dump_to_flash).
# Off (CONFIG_VITTIL_ENABLE, for a firmware that carries the SDK as an option
# of its own): nothing is built and no flag reaches the link.
ifndef CONFIG_VITTIL_ENABLE
COMPONENT_CONFIG_ONLY := 1
else
COMPONENT_ADD_INCLUDEDIRS := include
# the coredump: ESP-IDF's own option, or the ESP32's on a release before 4.3
VITTIL_DUMP :=
ifdef CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
VITTIL_DUMP := y
endif
ifdef CONFIG_ESP32_ENABLE_COREDUMP_TO_FLASH
VITTIL_DUMP := y
endif
# the panic's entries are needed: for the summary, or for the dump's record
VITTIL_PANIC := $(VITTIL_DUMP)
ifdef CONFIG_VITTIL_SUMMARY
VITTIL_PANIC := y
endif
VITTIL_COREDUMP_H := $(IDF_PATH)/components/espcoredump/include_core_dump
# a release with espcoredump's port (4.3 on), or one where the SDK brings its own (3.3, 4.0)
VITTIL_STOCK_PORT := $(wildcard $(VITTIL_COREDUMP_H)/esp_core_dump_common.h)
# linker.lf places by ESP_PANIC_HANDLER_IRAM, which those two do not have
ifneq ($(VITTIL_STOCK_PORT),)
COMPONENT_ADD_LDFRAGMENTS += linker.lf
endif
ifndef CONFIG_VITTIL_JS_CRASH
COMPONENT_OBJEXCLUDE := vittil_js.o
endif
VITTIL_PANIC_H := $(IDF_PATH)/components/esp_system/include/esp_private/panic_internal.h
ifeq ($(wildcard $(VITTIL_PANIC_H)),)
# before 4.2 the raw entries serve the summary and the dump's record
ifneq ($(VITTIL_PANIC),)
COMPONENT_ADD_LDFLAGS += -Wl,--wrap=panicHandler -Wl,--wrap=xt_unhandled_exception -Wl,--wrap=__assert_func
endif
else
ifdef CONFIG_VITTIL_SUMMARY
COMPONENT_ADD_LDFLAGS += -Wl,--wrap=esp_panic_handler
endif
endif
ifneq ($(VITTIL_DUMP),)
COMPONENT_ADD_LDFLAGS += -Wl,--wrap=esp_core_dump_to_flash -Wl,--wrap=esp_core_dump_init
# a table with no coredump partition is answered with the NVS partition (vittil_nvs.c)
ifdef CONFIG_VITTIL_COREDUMP_NVS
COMPONENT_ADD_LDFLAGS += -Wl,--wrap=esp_partition_find_first -u __wrap_esp_partition_find_first
endif
endif
# the writer: espcoredump's private headers, and its ELF writer or, where it
# has none, its one writer
ifdef CONFIG_VITTIL_WRITER
CFLAGS += -I$(VITTIL_COREDUMP_H) $(addprefix -I,$(wildcard $(VITTIL_COREDUMP_H)/port/xtensa))
# -u: see CMakeLists.txt
ifneq ($(VITTIL_STOCK_PORT),)
COMPONENT_ADD_LDFLAGS += -Wl,--wrap=esp_core_dump_write_elf -u __wrap_esp_core_dump_write_elf
else
COMPONENT_ADD_LDFLAGS += -Wl,--wrap=esp_core_dump_write -u __wrap_esp_core_dump_write
endif
endif
ifneq ($(VITTIL_PANIC),)
ifneq ($(wildcard $(VITTIL_PANIC_H)),)
ifeq ($(shell grep -c g_panic_abort_details $(VITTIL_PANIC_H)),0)
COMPONENT_ADD_LDFLAGS += -Wl,--wrap=panic_abort
CFLAGS += -DVITTIL_ABORT_LINE_WRAP=1
endif
endif
endif
# the emulator's peripherals made quiet before a restart (vittil_qemu_eth.c)
ifdef CONFIG_VITTIL_QEMU_ETH
COMPONENT_ADD_LDFLAGS += -Wl,--wrap=esp_restart_noos
endif
endif # CONFIG_VITTIL_ENABLE
