#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
int main(int argc, char **argv) {
    double v[200]; uint32_t s = 7;
    for (int i = 0; i < 200; i++) { s = s * 1103515245u + 12345u; v[i] = (s >> 8) / 1000.0 + sqrt((double)i); }
    qsort(v, 200, sizeof v[0], cmp);
    double sum = 0; for (int i = 0; i < 200; i++) sum += v[i] * (i % 7 + 1) / (1.0 + i);
    char buf[256]; snprintf(buf, sizeof buf, "sum=%.6f min=%.3f max=%.3f sin=%.5f", sum, v[0], v[199], sin(sum));
    printf("%s\n", buf);
    char *big = malloc(100000); memset(big, 'a' + argc, 99999); big[99999] = 0;
    printf("len=%zu cmp=%d strstr=%d\n", strlen(big), strcmp(big, big + 1), strstr(big, "ab") != 0);
    float f = 1.5f; int acc = 0; for (int i = 0; i < 1000; i++) { f = f * 1.001f + (float)(i & 3); acc += (int)f; }
    printf("f=%f acc=%d long=%ld %lld %u\n", f, acc, (long)(f * 1000), (long long)(sum * 1e6), (unsigned)strtoul("123456", 0, 10));
    for (int i = 0; i < 5; i++) printf("%d:%s ", i, i % 2 ? "odd" : "even"); printf("\n");
    free(big);
    return 0;
}
