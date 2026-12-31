/* AEmulator Plus addition. GPL-3.0.
 * The ARM EABI memory helpers clang calls. Bionic exports them to apps as LIBC_N (Android 7.0) symbols, so a library that
 * imports them does not load on 5.x - 6.0 ("cannot locate symbol __aeabi_memclr4"). These hidden copies are linked into
 * each library instead. Compile with -fno-builtin, so that the calls below stay plain libc calls. */
#include <stddef.h>
#include <string.h>
#define H __attribute__((visibility("hidden")))
#define COPY(n) H void __aeabi_memcpy##n(void *d, const void *s, size_t l) { memcpy(d, s, l); } \
                H void __aeabi_memmove##n(void *d, const void *s, size_t l) { memmove(d, s, l); }
/* (memset's last two arguments are the other way round here) */
#define SET(n)  H void __aeabi_memset##n(void *d, size_t l, int c) { memset(d, c, l); } \
                H void __aeabi_memclr##n(void *d, size_t l) { memset(d, 0, l); }
COPY() COPY(4) COPY(8)
SET() SET(4) SET(8)
