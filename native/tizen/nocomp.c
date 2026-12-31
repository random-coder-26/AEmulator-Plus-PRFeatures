/*
 * Added for AEmulator Plus, 2026-12-27. GPL-3.0.
 *
 * Stands in for Enlightenment's e17-mod-tizen-comp module. Samsung's compositor needs Mali / TBM / vsync and paints nothing here
 * (a black screen); without one the X server draws the windows itself. A module that does nothing, rather than a setting: on a
 * first boot Enlightenment has no settings yet. 11 is E_MODULE_API_VERSION of this firmware's module.
 */
typedef struct { int version; const char *name; } E_Module_Api;
__attribute__((visibility("default"))) E_Module_Api e_modapi = { 11, "Comp" };
__attribute__((visibility("default"))) void *e_modapi_init(void *m) { return m; }
__attribute__((visibility("default"))) int e_modapi_shutdown(void *m) { (void)m; return 1; }
__attribute__((visibility("default"))) int e_modapi_save(void *m) { (void)m; return 1; }
