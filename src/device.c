#include "device.h"

#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* Off-device behaviour for tests: RK_FAKE_DEVICE=1 reports a plausible Kindle state */
static bool fake(void) { return getenv("RK_FAKE_DEVICE") != NULL; }
static int  fake_light = 12, fake_warm = 6;

static int lipc_get(const char* svc, const char* prop, char* out, size_t n)
{
	char cmd[256];
	snprintf(cmd, sizeof(cmd), "lipc-get-prop %s %s 2>/dev/null", svc, prop);
	FILE* f = popen(cmd, "r");
	if (!f) return -1;
	out[0] = '\0';
	if (!fgets(out, (int) n, f)) out[0] = '\0';
	int rc = pclose(f);
	out[strcspn(out, "\r\n")] = '\0';
	return rc == 0 && out[0] ? 0 : -1;
}

static int lipc_get_int(const char* svc, const char* prop)
{
	char b[64];
	if (lipc_get(svc, prop, b, sizeof(b))) return -1;
	return atoi(b);
}

static void lipc_set_int(const char* svc, const char* prop, int v)
{
	char cmd[256];
	snprintf(cmd, sizeof(cmd), "lipc-set-prop -i %s %s %d >/dev/null 2>&1", svc, prop, v);
	if (system(cmd)) {}
}

bool dev_is_kindle(void) { return access("/usr/bin/lipc-get-prop", X_OK) == 0 || access("/usr/sbin/lipc-get-prop", X_OK) == 0; }

bool dev_wifi_connected(void)
{
	if (!dev_is_kindle()) return true; /* desktop: assume a network */
	char s[64];
	return !lipc_get("com.lab126.wifid", "cmState", s, sizeof(s)) && !strcmp(s, "CONNECTED");
}

bool dev_wifi_ensure(int timeout_s, bool* turned_on, void (*status)(const char*))
{
	if (turned_on) *turned_on = false;
	if (dev_wifi_connected()) return true;
	if (status) status("Turning on Wi-Fi\xE2\x80\xA6");
	if (lipc_get_int("com.lab126.cmd", "wirelessEnable") != 1) {
		lipc_set_int("com.lab126.cmd", "wirelessEnable", 1);
		if (turned_on) *turned_on = true;
	}
	for (int i = 0; i < timeout_s; i++) {
		sleep(1);
		if (dev_wifi_connected()) {
			sleep(2); /* let DHCP/DNS settle */
			return true;
		}
	}
	return false;
}

void dev_wifi_off(void)
{
	if (dev_is_kindle()) lipc_set_int("com.lab126.cmd", "wirelessEnable", 0);
}

int dev_battery(void)
{
	if (fake()) return 78;
	if (!dev_is_kindle()) return -1;
	return lipc_get_int("com.lab126.powerd", "battLevel");
}

bool dev_charging(void)
{
	if (!dev_is_kindle()) return false;
	return lipc_get_int("com.lab126.powerd", "isCharging") == 1;
}

int dev_light_get(void)
{
	if (fake()) return fake_light;
	if (!dev_is_kindle()) return -1;
	return lipc_get_int("com.lab126.powerd", "flIntensity");
}

void dev_light_set(int v)
{
	if (v < 0) v = 0;
	if (v > 24) v = 24;
	if (fake()) { fake_light = v; return; }
	if (dev_is_kindle()) lipc_set_int("com.lab126.powerd", "flIntensity", v);
}

int dev_warmth_get(void)
{
	if (fake()) return fake_warm;
	if (!dev_is_kindle()) return -1;
	return lipc_get_int("com.lab126.powerd", "currentAmberLevel");
}

void dev_warmth_set(int v)
{
	if (v < 0) v = 0;
	if (v > 24) v = 24;
	if (fake()) { fake_warm = v; return; }
	if (dev_is_kindle()) lipc_set_int("com.lab126.powerd", "currentAmberLevel", v);
}

int dev_ip(char* out, size_t n)
{
	if (fake()) { snprintf(out, n, "192.168.2.40"); return 0; }
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0) return -1;
	const char* ifs[] = { "wlan0", "eth0", "usb0", NULL };
	int         rc    = -1;
	for (int i = 0; ifs[i] && rc; i++) {
		struct ifreq ifr;
		memset(&ifr, 0, sizeof(ifr));
		snprintf(ifr.ifr_name, IFNAMSIZ, "%s", ifs[i]);
		if (!ioctl(s, SIOCGIFADDR, &ifr)) {
			struct sockaddr_in* a = (struct sockaddr_in*) &ifr.ifr_addr;
			inet_ntop(AF_INET, &a->sin_addr, out, (socklen_t) n);
			rc = 0;
		}
	}
	close(s);
	return rc;
}

void dev_firewall(int port, bool open)
{
	if (!dev_is_kindle()) return;
	char cmd[200];
	snprintf(cmd, sizeof(cmd), "iptables %s INPUT -p tcp --dport %d -j ACCEPT >/dev/null 2>&1", open ? "-I" : "-D", port);
	if (system(cmd)) {}
}

int dev_rtc_wake_in(int seconds)
{
	if (!dev_is_kindle()) return -1;
	lipc_set_int("com.lab126.powerd", "rtcWakeup", seconds);
	return 0;
}

/* powerd's idle timer only counts input the stock UI sees, and we grab the touchscreen and page
 * keys, so without this the Kindle falls asleep mid-article. KOReader does the same
 * (touchScreenSaverTimeout; the value is irrelevant). Backgrounded so a page turn never waits on it. */
void dev_poke_idle(bool force)
{
	static long last = -1000;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	if (!force && ts.tv_sec - last < 60) return;
	last = ts.tv_sec;
	if (dev_is_kindle() && system("lipc-set-prop -i com.lab126.powerd touchScreenSaverTimeout 1 >/dev/null 2>&1 &")) {}
}

void dev_prevent_sleep(bool prevent)
{
	if (dev_is_kindle()) lipc_set_int("com.lab126.powerd", "preventScreenSaver", prevent ? 1 : 0);
}

int dev_model(char* out, size_t n)
{
	if (fake()) { snprintf(out, n, "Kindle Oasis"); return 0; }
	char b[64];
	if (!lipc_get("com.lab126.system", "deviceModel", b, sizeof(b))) { snprintf(out, n, "%s", b); return 0; }
	snprintf(out, n, "Kindle");
	return -1;
}
