// Software H.264 (baseline) for the video player: one access unit in, one I420 frame out;
// the draw task converts it to RGB565 strip by strip on the other core.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"

typedef struct h264dec h264dec_t;

// Builds the colour tables (12 KB of internal RAM, for good): at boot, while that RAM is still in
// one piece, rather than at the first video, where they split what the draw task needs.
void h264dec_init(void);
// queue: how many frames the caller keeps at most, the one being decoded included (see h264dec_frame)
h264dec_t *h264dec_open(int queue);
// Every frame it gave out goes with it: none may still be in use
void h264dec_close(h264dec_t *d);

// A decoded picture: I420 from its top-left pixel, luma rows stride bytes apart, chroma stride / 2
typedef struct {
    const uint8_t *y, *u, *v;
    int stride;
} h264_pic_t;

// Decodes Annex-B data up to the end of its first picture, *used the bytes that took. With a
// picture (the coded size is rounded up to 16, its top-left w x h is the one to show) it fills
// *pic and returns 1; 0 if no picture came out, -1 on a decoder error (both: all of it used).
// The picture stays as it is until queue - 1 more have come out, so a caller that decodes only
// while it keeps fewer than queue can use it until it lets go (with VideoJet it is the
// decoder's own buffer, kept by hold: no copy).
int h264dec_frame(h264dec_t *d, const uint8_t *data, int len, int w, int h, h264_pic_t *pic, int *used);

// True if the chunk holds a keyframe (IDR slice), where decoding can start afresh.
bool h264_is_keyframe(const uint8_t *data, int len);

// Picture adjustments applied while converting, in hundredths: saturation and contrast
// (100 = as encoded, up to 200), brightness added to luma (-50..50).
void h264_set_picture(int saturation, int contrast, int brightness);
void h264_picture(int *saturation, int *contrast, int *brightness);

// I420 (stride = coded width) to the panel's big-endian RGB565, BT.601 studio range.
void h264_i420_to_rgb565be(const uint8_t *yuv, int stride, int coded_h, int w, int h, uint16_t *out);
// The same for h rows (even) given each plane's start: py at stride, pu and pv at stride / 2.
void h264_i420_rows_to_rgb565be(const uint8_t *py, const uint8_t *pu, const uint8_t *pv, int stride, int w, int h,
                                uint16_t *out);
// A w x h I420 picture (w and h even; luma stride ys, even, chroma ys / 2) turned rot quarter turns, as the panel
// gets it: its rows [first, first + lines), (rot & 1 ? h : w) wide (board_turn).
void h264_i420_turned_to_rgb565be(const uint8_t *py, const uint8_t *pu, const uint8_t *pv, int ys, int w, int h, int rot,
                                  int first, int lines, uint16_t *out);
// A w x h I420 picture (strides as above) a quarter turn (rot 1 or 3) and stretched to W x H on the way (nearest pixel; W == w
// and H == h: 1:1), as the panel gets it sideways (the block H wide and W tall), a tile at a time: its rows [r0, r0 + rn) and columns [c0, c0 + cn) into out, stride (even, at least cn) apart, with room pixels after
// the tile's rows for the scaled way's converted source block. rn a multiple of 4, c0 and cn even. Each 64-byte line read from
// the frame is then used for many pixels, where a strip of a few source columns uses a few of its bytes.
void h264_i420_sideways_tile(const uint8_t *py, const uint8_t *pu, const uint8_t *pv, int ys, int w, int h, int W, int H,
                             int rot, int r0, int rn, int c0, int cn, uint16_t *out, int stride, int room);
// The widest tile (even) for rn rows that, with its source block, fits in room pixels
int h264_sideways_tile_cols(int w, int h, int W, int H, int rn, int room);

#if CONFIG_CHANNELSTV_STAGE_TIMING
// Microseconds the scaling functions spent picking pixels (not converting), for the stage timings
extern volatile int64_t h264_scale_us;
// The sideways picture of a made-up frame the tile way, checked against the tables (not while playing)
int h264_convcheck(char *buf, size_t len, int w, int h, int W, int H, int rot);
#endif
