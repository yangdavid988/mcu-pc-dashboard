#include <platform_autoconf.h>

#ifndef CONFIG_USB_CDC_MODE

#include "core/wifi_reconnect.h"

/* rtw_reconn / wifi_user_config — SDK auto reconnect globals.
 * wifi_auto_reconnect.h provides struct rtw_auto_reconn_t definition
 * and the extern declaration for rtw_reconn.                           */
#if CONFIG_AUTO_RECONNECT
#include <wifi_auto_reconnect.h>
#endif

/* netif_ip4_addr() / ip4_addr_isany() — tell an L2 association apart from a
 * connection that actually has an address. */
#include "lwip/netif.h"
#include "lwip/ip4_addr.h"

/* WiFi status flag — shared with UI timer for waiting->monitor transition.
 * Declared extern here to avoid pulling in pc_dashboard.h (TAG conflict). */
extern volatile bool g_wifi_connected;

/* g_wifi_retry_exhausted is defined in pc_dashboard.c and declared extern via
 * wifi_reconnect.h — we reference it here but do not own the definition. */

/* Retry progress counters — updated by wifi_retry_periodic_check() */
#if CONFIG_AUTO_RECONNECT
volatile int g_wifi_retry_current = 0;
volatile int g_wifi_retry_max     = 0;
#endif

#define TAG "WIFI_RECONNECT"

/* How often the "is the link still usable?" probe runs while connected. */
#define WIFI_HEALTH_PROBE_MS 5000u

/* Watchdog bookkeeping, see wifi_retry_periodic_check(). s_link_down_ms marks
 * the start of an outage; the grace period is measured from it. */
static volatile bool     s_link_down    = false;
static volatile uint32_t s_link_down_ms = 0;
static volatile uint32_t s_health_probe_ms = 0;

static bool wifi_has_ip(void)
{
    const ip4_addr_t* ip = netif_ip4_addr(&xnetif[NETIF_WLAN_STA_INDEX]);

    return (ip != NULL) && !ip4_addr_isany(ip);
}

static bool wifi_l2_is_up(void)
{
    u8 join_status = 0;

    return (wifi_get_join_status(&join_status) == RTK_SUCCESS &&
            join_status == RTW_JOINSTATUS_SUCCESS);
}

/* True while the SDK auto-reconnect has work in flight.  cnt is not used: it
 * stays 0 in infinite mode and only counts past attempts.  All three flags are
 * read together because rtw_reconn_timer_hdl() clears b_waiting before
 * rtw_reconn_task_hdl() sets b_ongoing. */
static bool wifi_autoreconn_active(void)
{
#if CONFIG_AUTO_RECONNECT
    bool active;

    taskENTER_CRITICAL();
    active = (rtw_reconn.b_enable && (rtw_reconn.b_waiting || rtw_reconn.b_ongoing));
    taskEXIT_CRITICAL();

    return active;
#else
    return false;
#endif
}

/* Single place that declares the link up: clears everything the recovery state
 * machine keys off. */
static void wifi_mark_connected(const char* how)
{
    s_link_down            = false;
    g_wifi_retry_exhausted = false;
#if CONFIG_AUTO_RECONNECT
    g_wifi_retry_current = 0;
#endif
    g_wifi_connected = true;
    RTK_LOGI(TAG, "WiFi ready (%s)\n", how);
}

/* Single place that declares the link down; starts the watchdog grace period.
 * Only the first call of an outage takes effect — re-stamping on every poll
 * would restart the grace window forever. */
static void wifi_mark_down(void)
{
    if (!s_link_down)
    {
        s_link_down    = true;
        s_link_down_ms = rtos_time_get_current_system_time_ms();
    }
}

int user_wifi_connect()
{
    struct rtw_network_info connect_param = { 0 };
    /*Connect parameter set*/
    memcpy(connect_param.ssid.val, (char*) SSID, strlen(SSID)); /**< SSID value, terminated with a null character.*/
    connect_param.ssid.len     = strlen(SSID);
    connect_param.password     = (unsigned char*) PASSWORD; // u8
    connect_param.password_len = strlen(PASSWORD);
    int ret;

    /* Single connect attempt.  The boot retry loop lives in wifi_connect_task();
     * at runtime the SDK auto reconnect covers it, and
     * wifi_retry_periodic_check() takes over once the SDK gives up. */
    RTK_LOGI(TAG, "Wifi connect start\n");
    ret = wifi_connect(&connect_param, 1); // 1 /* step2: malloc and set synchronous connection related variables*/
    if (ret != RTK_SUCCESS)
    {
        RTK_LOGI(TAG, "Connect Failed:%d\r\n", ret);
        if ((ret == -RTK_ERR_WIFI_CONN_INVALID_KEY))
        {
            RTK_LOGI(TAG, "(password format wrong)\r\n");
        }
        else if (ret == -RTK_ERR_WIFI_CONN_SCAN_FAIL)
        {
            RTK_LOGI(TAG, "(not found AP)\r\n");
        }
        else if (ret == -RTK_ERR_BUSY)
        {
            RTK_LOGI(TAG, "(busy)\r\n");
        }
        else
        {
            RTK_LOGI(TAG, "(other)\r\n");
        }
        return RTK_FAIL;
    }

    /*DHCP*/
    RTK_LOGI(TAG, "Wifi connect success, Start DHCP\n");
    ret = COMPAT_REQUEST_IP(NETIF_WLAN_STA_INDEX);
    if (ret == DHCP_ADDRESS_ASSIGNED)
    {
        RTK_LOGI(TAG, "DHCP Success\r\n");
        wifi_mark_connected("connect + DHCP");
        return RTK_SUCCESS;
    }
    else
    {
        RTK_LOGI(TAG, "DHCP Fail\r\n");
        wifi_disconnect();
        return RTK_FAIL;
    }
}

/* Status LEDs removed: LED1_PIN/LED2_PIN (_PA_14/_PA_15) are claimed by every
 * panel driver for LCD data lines, and gpio_led_init() never had a caller.
 * Re-adding needs genuinely free pins from the schematic. */

void wifi_connect_task()
{
    RTK_LOGI(TAG, "start\r\n");
#if CONFIG_AUTO_RECONNECT
    wifi_set_autoreconnect(1);
    RTK_LOGI(TAG, "SDK auto reconnect enabled\n");
#endif

    /* The delay is required: it keeps this wait from spinning (it used to come
     * from the LED toggle). */
    while (!(wifi_is_running(STA_WLAN_INDEX)))
    {
        rtos_time_delay_ms(200);
    }

    /* Retry initial connect — SDK auto reconnect only applies AFTER a
     * DISCONNECT event, so we must retry the initial connect ourselves.  */
#if CONFIG_AUTO_RECONNECT
    g_wifi_retry_max = wifi_user_config.auto_reconnect_count;
    for (int retry = 0; retry <= g_wifi_retry_max; retry++)
    {
        /* Update UI counter (rtw_reconn.cnt is 0 before first DISCONNECT) */
        g_wifi_retry_current = retry;
#else
    /* No SDK auto-reconnect — try once only */
    {
#endif
        /* Success is published by user_wifi_connect() via wifi_mark_connected() */
        if (user_wifi_connect() == RTK_SUCCESS)
        {
            goto connect_done;
        }

#if CONFIG_AUTO_RECONNECT
        rtos_time_delay_ms(5000);
    }

    /* All retries exhausted */
    g_wifi_retry_exhausted = true;
    g_wifi_retry_current   = g_wifi_retry_max;
    RTK_LOGE(TAG, "All %d connect attempts failed!\r\n", g_wifi_retry_max + 1);
#else
    RTK_LOGE(TAG, "user_wifi_connect failed!\r\n");
#endif /* CONFIG_AUTO_RECONNECT */

connect_done:
    rtos_task_delete(NULL);
}

struct rtw_event_hdl_func_t event_external_hdl[1] = {
    { RTW_EVENT_JOIN_STATUS, wifi_join_status_event_hdl },
};
u16 array_len_of_event_external_hdl = sizeof(event_external_hdl) / sizeof(struct rtw_event_hdl_func_t);


void wifi_join_status_event_hdl(u8* evt_info)
{
    struct rtw_event_join_status_info* join_status_info = (struct rtw_event_join_status_info*) evt_info;
    u8                                 join_status      = join_status_info->status;

    if (join_status == RTW_JOINSTATUS_SUCCESS)
    {
        /* Association only — this fires before DHCP and never fires when DHCP
         * fails, so "connected" also needs an address.  wifi_retry_periodic_check()
         * promotes us within ~1 s once the address appears. */
        s_link_down = false;
        RTK_LOGI(TAG, "WiFi associated - waiting for DHCP\n");
    }
    else if (join_status == RTW_JOINSTATUS_DISCONNECT)
    {
        struct rtw_event_disconnect* disconnect = &join_status_info->priv.disconnect;
        g_wifi_connected = false;
        wifi_mark_down();

        if (disconnect->disconn_reason > RTW_DISCONN_RSN_APP_BASE &&
            disconnect->disconn_reason < RTW_DISCONN_RSN_APP_BASE_END)
        {
            return;
        }

        RTK_LOGI(TAG, "WiFi disconnected - SDK auto reconnect ongoing\n");
    }
}

/* ========================================================================
 * Periodic check — called once per MQTT loop iteration.
 *
 * The only place that decides whether the link is usable, and the only place
 * that drives recovery: probe while connected, promote when it comes back,
 * take over once the SDK has stopped retrying.
 * ======================================================================== */
void wifi_retry_periodic_check(void)
{
    uint32_t now = rtos_time_get_current_system_time_ms();

    /* Probe L2 + IPv4 while connected.  lwIP keeps the address through a normal
     * DHCP renewal, so this does not flap. */
    if (g_wifi_connected)
    {
        if ((uint32_t) (now - s_health_probe_ms) < WIFI_HEALTH_PROBE_MS)
            return;
        s_health_probe_ms = now;

        if (wifi_l2_is_up() && wifi_has_ip())
            return;

        RTK_LOGW(TAG, "health probe failed (L2=%d IP=%d) - link considered down\n",
                 (int) wifi_l2_is_up(), (int) wifi_has_ip());
        g_wifi_connected = false;
        wifi_mark_down();
    }

    /* Mirror the SDK counters for the UI popup.  Guard: rtw_reconn.cnt is 0
     * before the first DISCONNECT, when wifi_connect_task drives the count. */
#if CONFIG_AUTO_RECONNECT
    if (rtw_reconn.cnt > 0)
        g_wifi_retry_current = rtw_reconn.cnt;
    g_wifi_retry_max = wifi_user_config.auto_reconnect_count;
#endif

    /* Link came back on its own via the SDK */
    if (wifi_l2_is_up() && wifi_has_ip())
    {
        wifi_mark_connected("link recovered");
        return;
    }

    /* A disconnect event may never arrive (initial connect failed, or the AP
     * vanished without a deauth) — start the grace clock regardless. */
    wifi_mark_down();

#if CONFIG_AUTO_RECONNECT
    if ((rtw_reconn.cnt > wifi_user_config.auto_reconnect_count) &&
        !wifi_autoreconn_active())
    {
        g_wifi_retry_exhausted = true;
        g_wifi_retry_current   = wifi_user_config.auto_reconnect_count;
    }
#endif

    /* Recovery watchdog.  The SDK stops for good after auto_reconnect_count
     * attempts (~60 s at the default interval) and only a fresh wifi_connect()
     * re-arms it, so without this the device stays offline until power-cycled.
     *
     * Skip while the SDK is mid-attempt: dhcp_start() is not re-entrant. */
    if ((uint32_t) (now - s_link_down_ms) < WIFI_RECONNECT_GRACE_MS)
        return;
    if (wifi_autoreconn_active())
        return;

    if (wifi_l2_is_up() && !wifi_has_ip())
    {
        RTK_LOGW(TAG, "watchdog: L2 up but no IP after %d s - re-requesting DHCP\n",
                 (int) ((now - s_link_down_ms) / 1000u));
        COMPAT_REQUEST_IP(NETIF_WLAN_STA_INDEX);
    }
    else
    {
        RTK_LOGW(TAG, "watchdog: WiFi down %d s, SDK stopped retrying - reconnecting\n",
                 (int) ((now - s_link_down_ms) / 1000u));
        g_wifi_retry_exhausted = false;
        user_wifi_connect();
    }

    /* Measure the next grace period from completion of the attempt. */
    s_link_down_ms = rtos_time_get_current_system_time_ms();
}

#endif /* !CONFIG_USB_CDC_MODE */
