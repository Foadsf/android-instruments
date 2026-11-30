#include "instruments/stereo_pair.h"

#include <string.h>

uint32_t stereo_freshness(int64_t prev_wide, int64_t prev_tele, int64_t wide, int64_t tele) {
    return (wide != 0 && wide != prev_wide ? STEREO_WIDE_FRESH : 0u) |
           (tele != 0 && tele != prev_tele ? STEREO_TELE_FRESH : 0u);
}

static int src_ok(const nv21_src_t *s) {
    return s && s->y && s->vu && s->w >= 2 && s->h >= 2 && !(s->w & 1) && !(s->h & 1) && s->y_stride >= s->w &&
           s->vu_stride >= s->w && s->w <= 0xffff && s->h <= 0xffff;
}

/* Centre placement along one axis, kept even for 4:2:0 chroma: n samples copied, source offset
 * so, destination offset dof. */
static void centre(uint32_t src, uint32_t dst, uint32_t *n, uint32_t *so, uint32_t *dof) {
    *n = src < dst ? src : dst;
    *so = ((src - *n) / 2) & ~1u;
    *dof = ((dst - *n) / 2) & ~1u;
}

/* One half: black, then the centred crop of s at column x0 of dst. */
static void put_half(const nv21_src_t *s, uint8_t *dst, uint32_t W, uint32_t H, uint32_t x0, uint16_t *ox,
                     uint16_t *oy) {
    const uint32_t hw = W / 2;
    uint32_t nx, sx, dx, ny, sy, dy;
    centre(s->w, hw, &nx, &sx, &dx);
    centre(s->h, H, &ny, &sy, &dy);
    uint8_t *vu = dst + (size_t)W * H;
    for (uint32_t r = 0; r < H; ++r) memset(dst + (size_t)r * W + x0, 0, hw);
    for (uint32_t r = 0; r < H / 2; ++r) memset(vu + (size_t)r * W + x0, 128, hw);
    for (uint32_t r = 0; r < ny; ++r)
        memcpy(dst + (size_t)(dy + r) * W + x0 + dx, s->y + (size_t)(sy + r) * s->y_stride + sx, nx);
    for (uint32_t r = 0; r < ny / 2; ++r)
        memcpy(vu + (size_t)(dy / 2 + r) * W + x0 + dx, s->vu + (size_t)(sy / 2 + r) * s->vu_stride + sx, nx);
    *ox = (uint16_t)sx;
    *oy = (uint16_t)sy;
}

int stereo_compose_nv21(const nv21_src_t *wide, const nv21_src_t *tele, uint8_t *dst, uint32_t W, uint32_t H,
                        stereo_header_t *hdr) {
    if (!src_ok(wide) || !src_ok(tele) || !dst || !hdr || W < 2 * 32 || (W & 3) || H < 2 || (H & 1) ||
        W > 0xffff || H > 0xffff)
        return -1;
    put_half(wide, dst, W, H, 0, &hdr->wide_x, &hdr->wide_y);
    put_half(tele, dst, W, H, W / 2, &hdr->tele_x, &hdr->tele_y);
    hdr->version = STEREO_VERSION;
    hdr->wide_w = (uint16_t)wide->w;
    hdr->wide_h = (uint16_t)wide->h;
    hdr->tele_w = (uint16_t)tele->w;
    hdr->tele_h = (uint16_t)tele->h;
    hdr->half_w = (uint16_t)(W / 2);
    hdr->half_h = (uint16_t)H;
    stereo_header_write(hdr, dst);
    return 0;
}

static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
static void put64(uint8_t *p, int64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)((uint64_t)v >> (8 * i));
}
static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static int64_t get64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = v << 8 | p[i];
    return (int64_t)v;
}
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static uint32_t fnv1a(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

void stereo_header_write(const stereo_header_t *h, uint8_t out[STEREO_HEADER_BYTES]) {
    const uint16_t g[10] = {h->wide_w, h->wide_h, h->tele_w, h->tele_h, h->wide_x,
                            h->wide_y, h->tele_x, h->tele_y, h->half_w, h->half_h};
    put32(out, STEREO_MAGIC);
    put32(out + 4, h->version);
    put32(out + 8, h->seq);
    put32(out + 12, h->flags);
    put64(out + 16, h->wide_ts);
    put64(out + 24, h->tele_ts);
    put64(out + 32, h->process_ts);
    for (int i = 0; i < 10; ++i) put16(out + 40 + 2 * i, g[i]);
    put32(out + 60, fnv1a(out, 60));
}

int stereo_header_read(const uint8_t in[STEREO_HEADER_BYTES], stereo_header_t *h) {
    if (get32(in) != STEREO_MAGIC || get32(in + 4) != STEREO_VERSION || get32(in + 60) != fnv1a(in, 60)) return -1;
    h->version = get32(in + 4);
    h->seq = get32(in + 8);
    h->flags = get32(in + 12);
    h->wide_ts = get64(in + 16);
    h->tele_ts = get64(in + 24);
    h->process_ts = get64(in + 32);
    uint16_t *g[10] = {&h->wide_w, &h->wide_h, &h->tele_w, &h->tele_h, &h->wide_x,
                       &h->wide_y, &h->tele_x, &h->tele_y, &h->half_w, &h->half_h};
    for (int i = 0; i < 10; ++i) *g[i] = get16(in + 40 + 2 * i);
    return 0;
}

void sring_init(stereo_ring_t *r) { memset(r, 0, sizeof *r); }

int sring_claim(stereo_ring_t *r) {
    int oldest = -1;
    for (int i = 0; i < STEREO_RING_SLOTS; ++i) {
        if (r->state[i] == SRING_FREE) {
            r->state[i] = SRING_WRITING;
            return i;
        }
        if (r->state[i] == SRING_READY && (oldest < 0 || r->seq[i] < r->seq[oldest])) oldest = i;
    }
    if (oldest >= 0) r->state[oldest] = SRING_WRITING;
    return oldest;
}

uint32_t sring_commit(stereo_ring_t *r, int slot) {
    r->state[slot] = SRING_READY;
    r->seq[slot] = ++r->next_seq;
    return r->seq[slot];
}

int sring_take_newest(stereo_ring_t *r) {
    int best = -1;
    for (int i = 0; i < STEREO_RING_SLOTS; ++i)
        if (r->state[i] == SRING_READY && (best < 0 || r->seq[i] > r->seq[best])) best = i;
    if (best < 0) return -1;
    for (int i = 0; i < STEREO_RING_SLOTS; ++i)
        if (i != best && r->state[i] == SRING_READY) r->state[i] = SRING_FREE;
    r->state[best] = SRING_READING;
    return best;
}

uint32_t sring_commit_at(stereo_ring_t *r, int slot, int64_t ts) {
    r->ts[slot] = ts;
    return sring_commit(r, slot);
}

static int oldest_ready(const stereo_ring_t *r) {
    int best = -1;
    for (int i = 0; i < STEREO_RING_SLOTS; ++i)
        if (r->state[i] == SRING_READY && (best < 0 || r->seq[i] < r->seq[best])) best = i;
    return best;
}

int sring_take_at(stereo_ring_t *r, int64_t ts, int64_t tol) {
    for (int s = oldest_ready(r); s >= 0; s = oldest_ready(r)) {
        if (r->ts[s] < ts - tol) {
            r->state[s] = SRING_FREE;
        } else if (r->ts[s] > ts + tol) {
            return -2;
        } else {
            r->state[s] = SRING_READING;
            return s;
        }
    }
    return -1;
}

void sring_release(stereo_ring_t *r, int slot) {
    if (slot >= 0 && slot < STEREO_RING_SLOTS) r->state[slot] = SRING_FREE;
}
