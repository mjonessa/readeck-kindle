/* Kindle integration via lipc: Wi-Fi, battery, frontlight, RTC wake, firewall, network address.
 * Every call degrades gracefully off-device (no lipc), so the app runs on a desktop for tests. */
#ifndef RK_DEVICE_H
#define RK_DEVICE_H

#include <stdbool.h>
#include <stddef.h>

bool dev_is_kindle(void);
bool dev_wifi_connected(void);
/* Turns Wi-Fi on if needed and waits up to timeout_s. *turned_on says whether we switched it on. */
bool dev_wifi_ensure(int timeout_s, bool* turned_on, void (*status)(const char*));
void dev_wifi_off(void);
int  dev_battery(void);              /* 0-100, -1 unknown */
bool dev_charging(void);
int  dev_light_get(void);            /* 0-24, -1 unknown */
void dev_light_set(int level);
int  dev_warmth_get(void);           /* 0-24, -1 = no amber light */
void dev_warmth_set(int level);
int  dev_ip(char* out, size_t n);    /* wlan0 IPv4, 0 on success */
void dev_firewall(int port, bool open);
int  dev_rtc_wake_in(int seconds);   /* schedule a wake from suspend */
void dev_prevent_sleep(bool prevent);
void dev_poke_idle(bool force);    /* reset powerd's idle timer (at most once a minute unless forced) */
int  dev_model(char* out, size_t n); /* human-readable, best effort */

#endif
