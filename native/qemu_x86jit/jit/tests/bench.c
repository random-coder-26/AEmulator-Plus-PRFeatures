#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
static uint32_t crc(const uint8_t *p, size_t n) { uint32_t c = ~0u; static uint32_t T[256]; if (!T[1]) for (int i = 0; i < 256; i++) { uint32_t v = i; for (int k = 0; k < 8; k++) v = (v >> 1) ^ (0xEDB88320u & -(v & 1)); T[i] = v; } while (n--) c = T[(c ^ *p++) & 255] ^ (c >> 8); return ~c; }
static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static void mm(const double *a, const double *b, double *c, int n) { for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) { double s = 0; for (int k = 0; k < n; k++) s += a[i * n + k] * b[k * n + j]; c[i * n + j] = s; } }
static int mandel(int w, int h, int it) { int tot = 0; for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { double cr = 3.0 * x / w - 2.0, ci = 2.0 * y / h - 1.0, zr = 0, zi = 0; int k = 0; while (k < it && zr * zr + zi * zi < 4.0) { double t = zr * zr - zi * zi + cr; zi = 2 * zr * zi + ci; zr = t; k++; } tot += k; } return tot; }
int main(void) {
    double t0, t; uint64_t h = 0;
    t0 = now(); h += fib(29); t = now() - t0; printf("fib(29)        %.3f s\n", t);
    uint8_t *buf = malloc(1 << 20); for (int i = 0; i < (1 << 20); i++) buf[i] = i * 31 + (i >> 8);
    t0 = now(); for (int r = 0; r < 3; r++) h += crc(buf, 1 << 20); t = now() - t0; printf("crc32 3MB      %.3f s\n", t);
    int *a = malloc(200000 * 4); uint32_t s = 1; for (int i = 0; i < 200000; i++) { s = s * 1664525u + 1013904223u; a[i] = s >> 4; }
    t0 = now(); qsort(a, 200000, 4, cmp); h += a[100]; t = now() - t0; printf("qsort 200k     %.3f s\n", t);
    int n = 70; double *A = malloc(n * n * 8), *B = malloc(n * n * 8), *C = malloc(n * n * 8); for (int i = 0; i < n * n; i++) { A[i] = i % 13 * 0.5; B[i] = i % 7 * 0.25; }
    t0 = now(); for (int r = 0; r < 3; r++) mm(A, B, C, n); h += (uint64_t)C[5]; t = now() - t0; printf("matmul 70x3    %.3f s\n", t);
    t0 = now(); h += mandel(120, 80, 150); t = now() - t0; printf("mandelbrot     %.3f s\n", t);
    t0 = now(); for (int r = 0; r < 40; r++) { memcpy(buf + (1 << 19), buf, 1 << 19); h += buf[(1 << 19) + r]; h += strlen((char *)buf + 1) > 0; } t = now() - t0; printf("memcpy 20MB    %.3f s\n", t);
    printf("check %llx\n", (unsigned long long)h);
    return 0;
}
