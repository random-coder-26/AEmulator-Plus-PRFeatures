/* freestanding integer-only corpus */
void *memcpy(void *d, const void *s, unsigned long n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory"); return r; }
void *memset(void *d, int c, unsigned long n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return r; }
void *memmove(void *d, const void *s, unsigned long n) { unsigned char *dd = d; const unsigned char *ss = s; if (dd < ss) { while (n--) *dd++ = *ss++; } else { dd += n; ss += n; while (n--) *--dd = *--ss; } return d; }
typedef unsigned long long u64; typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8; typedef long long i64; typedef int i32;
#ifdef M64
static long sc3(long n, long a, long b, long c) { long r; __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory"); return r; }
#define SYS_WRITE 1
#define SYS_EXIT 231
#else
static long sc3(long n, long a, long b, long c) { long r; __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory"); return r; }
#define SYS_WRITE 4
#define SYS_EXIT 252
#endif
static void out(const char *s, int n) { sc3(SYS_WRITE, 1, (long)s, n); }
static void puthex(u64 v) { char b[18]; for (int i = 0; i < 16; i++) b[i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15]; b[16] = '\n'; out(b, 17); }
static void puts_(const char *s) { int n = 0; while (s[n]) n++; out(s, n); }
static u64 mix(u64 h, u64 v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h; }

static u32 crc32(const u8 *p, int n) { u32 c = ~0u; while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1)); } return ~c; }
static u32 rotl32(u32 x, int r) { return (x << r) | (x >> (32 - r)); }
static u32 sha_like(const u8 *p, int n) { u32 a = 0x67452301, b = 0xefcdab89, c = 0x98badcfe, d = 0x10325476; for (int i = 0; i < n; i++) { u32 f = (b & c) | (~b & d); u32 t = rotl32(a, 5) + f + p[i] + 0x5a827999; a = d; d = c; c = rotl32(b, 30); b = t; } return a ^ b ^ c ^ d; }
static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
static void isort(i32 *a, int n) { for (int i = 1; i < n; i++) { i32 v = a[i]; int j = i - 1; while (j >= 0 && a[j] > v) { a[j + 1] = a[j]; j--; } a[j + 1] = v; } }
static void qs(i32 *a, int lo, int hi) { if (lo >= hi) return; i32 p = a[(lo + hi) / 2]; int i = lo, j = hi; while (i <= j) { while (a[i] < p) i++; while (a[j] > p) j--; if (i <= j) { i32 t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; } } qs(a, lo, j); qs(a, i, hi); }
static int sw(int x) { switch (x & 15) { case 0: return 7; case 1: return x * 3; case 2: return x ^ 0x55; case 3: return -x; case 4: return x >> 1; case 5: return x << 3; case 6: return 100; case 7: return x + 9; case 8: return x * x; case 9: return 1; default: return x; } }
typedef int (*fn_t)(int);
static int f_a(int x) { return x + 1; } static int f_b(int x) { return x * 2; } static int f_c(int x) { return x - 3; }
static u32 prng(u32 *s) { *s = *s * 1664525u + 1013904223u; return *s; }
static int collatz(u32 n) { int c = 0; while (n != 1) { n = (n & 1) ? 3 * n + 1 : n >> 1; c++; } return c; }
static u32 udiv_t(u32 a, u32 b) { return a / b + a % b; }
static i32 sdiv_t(i32 a, i32 b) { return a / b + a % b; }
static u16 sdiv16(i32 a, i32 b) { return (u16)((short)a / (short)b); }
static u8 udiv8(u32 a, u32 b) { return (u8)((u16)a / (u8)b); }
#ifdef M64
static u64 udiv64(u64 a, u64 b) { return a / b + a % b; }
static i64 sdiv64(i64 a, i64 b) { return a / b + a % b; }
static u64 mulhi(u64 a, u64 b) { return (u64)(((unsigned __int128)a * b) >> 64); }
static u64 div128(u64 hi, u64 lo, u64 d) { u64 q, r; hi %= d; __asm__("divq %4" : "=a"(q), "=d"(r) : "a"(lo), "d"(hi), "r"(d) : "cc"); return q ^ r; }
#endif
static int popc(u32 x) { return __builtin_popcount(x) + __builtin_ctz(x | 0x80000000u) + __builtin_clz(x | 1); }
static void bytes_copy(u8 *d, const u8 *s, int n) { while (n--) *d++ = *s++; }
static int mystrlen(const char *s) { int n = 0; while (*s++) n++; return n; }
static int mycmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (u8)*a - (u8)*b; }
struct node { struct node *next; int v; };
static struct node pool[64];
static int llist(void) { struct node *h = 0; for (int i = 0; i < 64; i++) { pool[i].v = i * i; pool[i].next = h; h = &pool[i]; } int s = 0; for (struct node *n = h; n; n = n->next) s += n->v ^ (s >> 3); return s; }
static u16 sums16(const u16 *p, int n) { u16 s = 0; while (n--) s += *p++ * 3; return s; }
static u8 sums8(const u8 *p, int n) { u8 s = 0; while (n--) s = (u8)(s * 7 + *p++); return s; }

void start_c(void) {
    u64 h = 1; u32 seed = 12345;
    static u8 buf[512]; static i32 arr[200]; static u8 buf2[512];
    for (int i = 0; i < 512; i++) buf[i] = (u8)prng(&seed);
    h = mix(h, crc32(buf, 512)); puthex(h);
    h = mix(h, sha_like(buf, 512)); puthex(h);
    h = mix(h, fib(20)); puthex(h);
    for (int i = 0; i < 200; i++) arr[i] = (i32)prng(&seed) >> 8;
    qs(arr, 0, 199); int ok = 1; for (int i = 1; i < 200; i++) if (arr[i - 1] > arr[i]) ok = 0; h = mix(h, ok + arr[0] + arr[199]); puthex(h);
    for (int i = 0; i < 100; i++) arr[i] = (i32)prng(&seed) >> 4; isort(arr, 100); h = mix(h, arr[50]); puthex(h);
    fn_t tab[3] = { f_a, f_b, f_c }; int acc = 1; for (int i = 0; i < 300; i++) { acc = tab[i % 3](acc); acc = sw(acc + i); } h = mix(h, acc); puthex(h);
    int cs = 0; for (u32 n = 1; n < 300; n++) cs += collatz(n); h = mix(h, cs); puthex(h);
    for (u32 i = 1; i < 60; i++) { h = mix(h, udiv_t(prng(&seed), i)); h = mix(h, (u32)sdiv_t((i32)prng(&seed), (i32)(i - 30 ? i - 30 : 7))); h = mix(h, sdiv16((i32)prng(&seed), (i32)i + 1)); h = mix(h, udiv8(prng(&seed), (i & 0x7f) + 1)); }
    puthex(h);
#ifdef M64
    for (u64 i = 1; i < 60; i++) { u64 a = ((u64)prng(&seed) << 32) | prng(&seed); h = mix(h, udiv64(a, i * 977)); h = mix(h, (u64)sdiv64((i64)a, (i64)(i * 31) - 700)); h = mix(h, mulhi(a, a + i)); h = mix(h, div128(i, a, a | 1)); h = mix(h, div128(a >> 3 ? 0 : 5, a, 1000003)); }
    puthex(h);
#endif
    for (u32 i = 1; i < 500; i++) h = mix(h, popc(prng(&seed) | 1));
    puthex(h);
    bytes_copy(buf2, buf, 512); h = mix(h, crc32(buf2, 512)); puthex(h);
    const char *s1 = "the quick brown fox", *s2 = "the quick brown fix"; h = mix(h, mystrlen(s1) * 100 + mycmp(s1, s2)); puthex(h);
    h = mix(h, llist()); puthex(h);
    h = mix(h, sums16((u16 *)buf, 200)); h = mix(h, sums8(buf, 400)); puthex(h);
    __builtin_memset(buf, 0x5a, 100); h = mix(h, crc32(buf, 200)); __builtin_memmove(buf + 3, buf, 150); h = mix(h, crc32(buf, 200)); puthex(h);
    puts_("done\n");
    sc3(SYS_EXIT, 0, 0, 0);
}
