// AEmulator Plus, 2026-12-26 (test): fill compressed system files when the guest opens them. See zpack.c.
void zpk_init(const char *root);
void zpk_hydrate(long fd);
