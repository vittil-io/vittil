/*
 * vittil_qemu_eth.c: the emulator transport. QEMU has no Wi-Fi; it emulates an
 * OpenCores Ethernet MAC that ESP-IDF drives with CONFIG_ETH_USE_OPENETH.
 * Compiled to nothing unless CONFIG_VITTIL_QEMU_ETH=y. Production builds leave
 * it off: the application owns its network and vittil only retries.
 *
 * With `-nic user,model=open_eth`, QEMU's user-mode network gives the guest
 * 10.0.2.15 by DHCP and reaches the host at 10.0.2.2.
 */
#include "sdkconfig.h"
#if CONFIG_VITTIL_QEMU_ETH

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_eth.h"
#include "esp_eth_netif_glue.h"
#include "vittil_idf.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

static const char *TAG = "vittil_qemu";
/* the file's state, one struct */
static struct {
    EventGroupHandle_t ev;
} vittil_qemu;
#define GOT_IP_BIT (1 << 0)

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
    ESP_LOGI(TAG, "got IP " IPSTR " gw " IPSTR, IP2STR(&ev->ip_info.ip), IP2STR(&ev->ip_info.gw));
    xEventGroupSetBits(vittil_qemu.ev, GOT_IP_BIT);
}

esp_err_t vittil_qemu_eth_start(void)
{
    vittil_qemu.ev = xEventGroupCreate();
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&netif_cfg);

    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.autonego_timeout_ms = 100;
    esp_eth_mac_t *mac = esp_eth_mac_new_openeth(&mac_config);
    esp_eth_phy_t *phy = vittil_idf_eth_phy_new(&phy_config);
    esp_eth_config_t config = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t eth = NULL;
    err = esp_eth_driver_install(&config, &eth);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "eth driver install failed: %s", esp_err_to_name(err));
        return err;
    }
    esp_netif_attach(netif, esp_eth_new_netif_glue(eth));
    esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &on_got_ip, NULL);
    esp_eth_start(eth);

    if (!(xEventGroupWaitBits(vittil_qemu.ev, GOT_IP_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(30000)) & GOT_IP_BIT)) {
        ESP_LOGW(TAG, "no IP after 30 s, uploads will retry");
    }
    return ESP_OK;
}

/* The rest of the file is for the reset after a panic: what the chip's
 * reset clears and the emulator's leaves as it was. Whatever interrupt line
 * is up at the reset stays up in the emulator, and the next boot enters its
 * handler the moment the line's CPU interrupt is enabled again. */
#include "esp_attr.h"
#include "soc/soc.h"
#include "soc/soc_caps.h"
#include "soc/timer_group_reg.h"
#include "rom/ets_sys.h"

/* Stop the emulated MAC. QEMU does not reset the OpenCores Ethernet on the
 * software reset that follows a panic: its receive/transmit and DMA stay on
 * and its interrupt line stays asserted (observed on 5.5: InstrFetchProhibited
 * at PC 0 during esp_timer init, boot 2 only, never without Ethernet).
 * Clearing RXEN/TXEN in MODER stops the DMA; masking and clearing INT_SOURCE
 * drops the pending IRQ. Register map: esp_eth's src/openeth/openeth.h
 * (MODER +0x00, INT_SOURCE +0x04, INT_MASK +0x08). Emulator-only, so
 * touching the peripheral without minding its clock gate is fine. */
static IRAM_ATTR void vittil_openeth_stop(void)
{
#ifdef DR_REG_EMAC_BASE
    REG_WRITE(DR_REG_EMAC_BASE + 0x00, 0xa000);     /* MODER: default, RXEN and TXEN off */
    REG_WRITE(DR_REG_EMAC_BASE + 0x08, 0);          /* INT_MASK: nothing enabled */
    REG_WRITE(DR_REG_EMAC_BASE + 0x04, 0x7f);       /* INT_SOURCE: write-1-to-clear all */
    /* and the MAC's line taken off the interrupt matrix (the number
     * ESP-IDF's intr_alloc parks a freed source on), so that whatever the
     * emulated MAC still raises after the reset reaches no CPU interrupt the
     * next boot enables before it has a handler for it. Through the
     * ROM's matrix call, every core, so esp32c3 (one core, its own matrix)
     * takes the same path as esp32's two DPORT map registers. */
    for (unsigned core = 0; core < SOC_CPU_CORES_NUM; core++) {
        intr_matrix_set((int)core, ETS_ETH_MAC_INTR_SOURCE, ETS_INVALID_INUM);
    }
#endif
}

/* The two timer groups' interrupts off and cleared, while they are still
 * routed. ESP-IDF's restart resets the timer groups (DPORT_TIMERS_RST in
 * esp_restart_noos); QEMU does not act on that. A panic runs with
 * interrupts off, so esp_timer's alarm is up by the time it resets
 * (observed on 4.4.8: two boots in three after a panic never left
 * esp_timer's handler, entered from its own esp_intr_alloc). */
static IRAM_ATTR void vittil_timers_quiet(void)
{
#ifdef TIMG_INT_ENA_TIMERS_REG
    for (int group = 0; group < 2; group++) {
        REG_WRITE(TIMG_INT_ENA_TIMERS_REG(group), 0);
        REG_WRITE(TIMG_INT_CLR_TIMERS_REG(group), UINT32_MAX);
    }
#endif
}

/* Before the reset: the linker sends every call of ESP-IDF's restart here
 * first (-Wl,--wrap=esp_restart_noos, emulator builds only), the panic's and
 * esp_restart's alike. */
extern void __real_esp_restart_noos(void) __attribute__((noreturn));

void IRAM_ATTR __attribute__((noreturn)) __wrap_esp_restart_noos(void)
{
    vittil_openeth_stop();
    vittil_timers_quiet();
    __real_esp_restart_noos();
}

/* And the MAC again early on boot, in case the reset re-armed it: a
 * constructor, which every release runs after its core start-up and before
 * esp_timer allocates its interrupt, the first one enabled. */
__attribute__((constructor)) static void vittil_openeth_early_reset(void)
{
    vittil_openeth_stop();
}

#endif /* CONFIG_VITTIL_QEMU_ETH */
