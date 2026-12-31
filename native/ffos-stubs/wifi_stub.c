/*
 * Added for AEmulator Plus, 2026-12-29. Apache License 2.0, as the AOSP header it follows (hardware_legacy/wifi.h).
 *
 * The Wi-Fi half of libhardware_legacy.so for a tree that has no Wi-Fi hardware. Gecko's WifiUtils (dom/wifi) dlopens
 * libhardware_legacy.so and resolves wifi_load_driver, wifi_unload_driver, wifi_start_supplicant, wifi_stop_supplicant,
 * wifi_connect_to_supplicant, wifi_close_supplicant_connection, wifi_wait_for_event and wifi_command at start-up, and
 * MOZ_CRASHes ("Symbol not found in shared library : wifi_load_driver") when one is missing: they have to exist. Every call
 * that would touch the hardware fails, which Gecko reports as "Wi-Fi could not be enabled". The AOSP wifi.c needs the
 * supplicant and netutils sources and has nothing to talk to here.
 */
#include <stddef.h>
#include <hardware_legacy/wifi.h>

/* FirefoxOs.installStandIns recognises its own libraries by this string, to replace them when the app ships a newer build */
__attribute__((used, visibility("default"))) const char aemu_ffos_standin[] = "aemu-ffos-standin libhardware_legacy 4";

int wifi_load_driver() { return -1; }
int wifi_unload_driver() { return 0; }
int is_wifi_driver_loaded() { return 0; }
int wifi_start_supplicant(int p2pSupported) { (void)p2pSupported; return -1; }
int wifi_stop_supplicant(int p2pSupported) { (void)p2pSupported; return 0; }
int wifi_connect_to_supplicant() { return -1; }
void wifi_close_supplicant_connection() {}
int wifi_wait_for_event(char *buf, size_t len) { if (buf && len) buf[0] = 0; return -1; }
int wifi_command(const char *command, char *reply, size_t *reply_len) { (void)command; if (reply && reply_len && *reply_len) { reply[0] = 0; *reply_len = 0; } return -1; }
const char *wifi_get_fw_path(int fw_type) { (void)fw_type; return NULL; }
int wifi_change_fw_path(const char *fwpath) { (void)fwpath; return -1; }
int wifi_set_mode(int mode) { (void)mode; return -1; }
