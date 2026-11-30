/* Wide + telephoto pair as one side-by-side NV21 frame (contract: docs/units/camera-bridge.md,
 * "Stereo mode").
 *
 * Layout of a W x H output: left half (W/2 x H) is the wide image, right half the telephoto, each
 * a centre crop of its source in native pixels (no resampling). A source smaller than a half is
 * centred on black. The first STEREO_HEADER_BYTES bytes of luma row 0 carry a little-endian
 * header (stereo_header_write) with both sensor timestamps and the crop geometry.
 *
 * The ring hands composed frames from one producer (ArcSoft's Process call on the HAL's fusion
 * thread) to one consumer (the bridge's copier). It holds no lock; the caller serialises. */
#ifndef INSTRUMENTS_STEREO_PAIR_H
#define INSTRUMENTS_STEREO_PAIR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STEREO_MAGIC 0x52545349u /* "ISTR" little-endian */
#define STEREO_VERSION 1u
#define STEREO_HEADER_BYTES 64u
#define STEREO_WIDE_FRESH 1u  /* wide timestamp changed since the previous pair */
#define STEREO_TELE_FRESH 2u  /* telephoto timestamp changed since the previous pair */
#define STEREO_RING_SLOTS 8 /* the fused output trails ArcSoft's Process by up to ~8 frames */

typedef struct {
    const uint8_t *y, *vu; /* NV21: full-res luma, then interleaved V,U at half resolution */
    uint32_t w, h, y_stride, vu_stride;
} nv21_src_t;

typedef struct {
    uint32_t version, seq, flags;
    int64_t wide_ts, tele_ts, process_ts; /* ns; sensor timestamps as the HAL passes them */
    uint16_t wide_w, wide_h, tele_w, tele_h; /* source sizes */
    uint16_t wide_x, wide_y, tele_x, tele_y; /* source pixel at the top-left of each half */
    uint16_t half_w, half_h;
} stereo_header_t;

/* Freshness bits for a pair given the previous pair's timestamps. A zero timestamp is never fresh. */
uint32_t stereo_freshness(int64_t prev_wide, int64_t prev_tele, int64_t wide, int64_t tele);

/* Composes wide | tele into dst (W*H luma then W*H/2 VU, NV21, packed) and writes the header,
 * filling hdr's geometry fields. W must be a multiple of 4, H even. Returns 0, or -1 on bad input. */
int stereo_compose_nv21(const nv21_src_t *wide, const nv21_src_t *tele, uint8_t *dst, uint32_t W, uint32_t H,
                        stereo_header_t *hdr);

/* Encodes/decodes the 64-byte header (bytes 60..63 hold an FNV-1a check of bytes 0..59).
 * read returns 0, or -1 when the magic, version or check does not match. */
void stereo_header_write(const stereo_header_t *h, uint8_t out[STEREO_HEADER_BYTES]);
int stereo_header_read(const uint8_t in[STEREO_HEADER_BYTES], stereo_header_t *h);

enum { SRING_FREE = 0, SRING_WRITING, SRING_READY, SRING_READING };

typedef struct {
    uint8_t state[STEREO_RING_SLOTS];
    uint32_t seq[STEREO_RING_SLOTS];
    int64_t ts[STEREO_RING_SLOTS]; /* the key sring_take_at matches (the wide sensor timestamp) */
    uint32_t next_seq;
} stereo_ring_t;

void sring_init(stereo_ring_t *r);
/* A slot to write: a free one, else the oldest ready one (dropped). -1 if every slot is busy. */
int sring_claim(stereo_ring_t *r);
/* Marks a written slot ready and returns its sequence number (1, 2, ...). */
uint32_t sring_commit(stereo_ring_t *r, int slot);
/* The newest ready slot, now being read; older ready slots are dropped (freed). -1 if none. */
int sring_take_newest(stereo_ring_t *r);
/* sring_commit with the slot's timestamp key. */
uint32_t sring_commit_at(stereo_ring_t *r, int slot, int64_t ts);
/* The ready slot whose key is within tol of ts, now being read. Ready slots keyed before ts - tol
 * are dropped (their consumer frame never came). -1 if no slot is ready yet; -2 if the oldest ready
 * slot is keyed after ts + tol (the pair for ts was lost; that slot stays ready). */
int sring_take_at(stereo_ring_t *r, int64_t ts, int64_t tol);
void sring_release(stereo_ring_t *r, int slot);

#ifdef __cplusplus
}
#endif

#endif
