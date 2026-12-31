#pragma once
#include <stdint.h>

#define WP8G_MAGIC 0x47385057u /* "WP8G" */

enum {
    WP8G_OP_PING        = 1,
    WP8G_OP_CREATE_RES  = 2,
    WP8G_OP_DESTROY_RES = 3,
    WP8G_OP_CLEAR_RTV   = 4,
    WP8G_OP_UPDATE_SUB  = 5,
    WP8G_OP_COPY_RES    = 6,
    WP8G_OP_DRAW        = 7,
    WP8G_OP_PRESENT     = 8,
    WP8G_OP_FLUSH       = 9,
    WP8G_OP_DRAW_EX     = 10,
    WP8G_OP_COPY_BOX    = 11,
};

typedef struct {
    uint32_t magic;
    uint32_t op;
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
    uint32_t e;
    uint32_t f;
} Wp8gEsc;

typedef struct {
    uint32_t magic;
    uint32_t op;
    uint32_t indexed;
    uint32_t count;
    uint32_t start;
    int32_t  base;
    uint32_t rtv_alloc, rtv_w, rtv_h;
    uint32_t srv_alloc, srv_w, srv_h, srv_stride;
    uint32_t vb_alloc, vb_stride, vb_offset;
    uint32_t ib_alloc, ib_fmt, ib_offset;
    uint32_t cb_alloc;
    float    vp[4];
} Wp8gDraw;
