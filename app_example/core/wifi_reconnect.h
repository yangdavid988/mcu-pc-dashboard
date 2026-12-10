#ifndef _WIFI_RECONNECT_H_
#define _WIFI_RECONNECT_H_
#include "FreeRTOS.h"
#include "basic_types.h"
#include "os_wrapper.h"
#include "platform_stdlib.h"
#include "config/sdk_compat.h"
#include "task.h"
/* lwip_netconf.h / wifi_api.h unavailable when WiFi Kconfig symbols
   are disabled (USB CDC mode).  Everything below this guard compiles
   only for MQTT / WiFi builds.                                           */
#ifndef CONFIG_USB_CDC_MODE
#include "lwip_netconf.h"
#include "wifi_api.h"
#endif
#include <platform_autoconf.h>
#include "config/threshold_config.h" /* RETRY_LIMIT, RETRY_INTERVAL */

#define SSID           "YOUR_WIFI_SSID" // Replace with your Wi-Fi SSID
#define PASSWORD       "YOUR_WIFI_PASSWORD"

int  user_wifi_connect(void);
void wifi_connect_task(void);
void wifi_join_status_event_hdl(u8* evt_info);

/* Retry state - shared with MQTT task and UI timer */
extern volatile bool g_wifi_retry_exhausted;
extern volatile int  g_wifi_retry_current; /* rtw_reconn.cnt */
extern volatile int  g_wifi_retry_max;     /* wifi_user_config.auto_reconnect_count */

/* Grace period before the recovery watchdog overrides the SDK auto-reconnect.
 * The SDK stops after auto_reconnect_count attempts (~60 s at the default
 * interval) and only a fresh wifi_connect() re-arms it.  Also used by the UI. */
#define WIFI_RECONNECT_GRACE_MS 60000u

/* Call once per MQTT loop iteration: probes the link while connected, and
 * drives recovery once the SDK has given up. */
void wifi_retry_periodic_check(void);

#endif
