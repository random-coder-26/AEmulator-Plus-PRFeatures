/* AEmulator Plus: the decoder runs with a static context; these are never used to allocate. */
#include <stddef.h>
void *malloc(size_t n);
void *calloc(size_t n, size_t m);
void free(void *p);
