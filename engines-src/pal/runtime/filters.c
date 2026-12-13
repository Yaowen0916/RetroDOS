/* Display filters: see filters.h for the licensing note. All modes are original clean-room
 * implementations of the published principles, written for this project:
 *   xBRZ-style      rule-based corner cutting over a 3x3 neighbourhood (extended to 5x5 along the
 *                   axes to tell a continuing diagonal edge from an isolated notch), blending only
 *                   where a diagonal edge is detected, so small features and text stay sharp.
 *   hq2x-style      3x3 pattern classification with a YUV-flavoured colour-distance threshold,
 *                   blending the centre pixel toward its neighbours in most patterns (softer).
 *   Super Eagle     Eagle-style diagonal substitution on top of bilinear-like blending (softest).
 *   CRT             scanline darkening, aperture-grille channel mask, slight horizontal blur,
 *                   brightness compensation and a separable vignette. Flat screen (no curvature:
 *                   the output is a fixed 2x buffer, and curvature would need resampling).
 *   ScaleFX-style   edge interpolation that only ever picks a colour already present in the
 *                   source (no blending at all), so the output keeps the exact source palette.
 * Every mode writes a 2x RGB24 image; see filters.h for the exact buffer contract. */
#include "filters.h"

#include <string.h>

static const char *const names[FILTER_COUNT] = {
    "Original", "xBRZ", "hqx", "Super Eagle", "CRT", "ScaleFX",
};

const char *filter_name(int mode)
{
    return mode >= 0 && mode < FILTER_COUNT ? names[mode] : names[FILTER_NONE];
}

int filter_cycle(int mode)
{
    return mode >= 0 && mode < FILTER_COUNT - 1 ? mode + 1 : FILTER_NONE;
}

/* Pixels travel as 0xRRGGBB so neighbourhood comparisons are single integer compares. */
/* Pixel x of a source row whose x is already clamped to the row. */
static inline uint32_t row_pixel(const uint8_t *row, int x)
{
    const uint8_t *p = row + (size_t)x * 3;
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

/* Write one packed pixel at p (3 bytes). */
static inline void put_pixel(uint8_t *p, uint32_t pixel)
{
    p[0] = (uint8_t)(pixel >> 16);
    p[1] = (uint8_t)(pixel >> 8);
    p[2] = (uint8_t)pixel;
}

/* Colour similarity with a YUV-flavoured weighting: green (most of the brightness) counts most,
 * then red, then blue. The threshold treats a small palette step (about 17/255 in a channel) as
 * similar and a large one (85/255) as different. */
static inline int similar(uint32_t a, uint32_t b)
{
    if (a == b) return 1;
    int dr = (int)(a >> 16) - (int)(b >> 16);
    int dg = (int)((a >> 8) & 0xff) - (int)((b >> 8) & 0xff);
    int db = (int)(a & 0xff) - (int)(b & 0xff);
    return 3 * dr * dr + 4 * dg * dg + 2 * db * db < 9 * 44 * 44;
}

/* Weighted average of two colours, weights summing to 16. */
static inline uint32_t blend2(uint32_t a, uint32_t b, int wa)
{
    int wb = 16 - wa;
    uint32_t r = (uint32_t)(wa * (int)(a >> 16) + wb * (int)(b >> 16) + 8) >> 4;
    uint32_t g = (uint32_t)(wa * (int)((a >> 8) & 0xff) + wb * (int)((b >> 8) & 0xff) + 8) >> 4;
    uint32_t bl = (uint32_t)(wa * (int)(a & 0xff) + wb * (int)(b & 0xff) + 8) >> 4;
    return (r << 16) | (g << 8) | bl;
}

/* Weighted average of three colours, weights summing to 16. */
static inline uint32_t blend3(uint32_t a, uint32_t b, uint32_t c, int wa, int wb)
{
    int wc = 16 - wa - wb;
    uint32_t r = (uint32_t)(wa * (int)(a >> 16) + wb * (int)(b >> 16) + wc * (int)(c >> 16) + 8) >> 4;
    uint32_t g = (uint32_t)(wa * (int)((a >> 8) & 0xff) + wb * (int)((b >> 8) & 0xff) +
                            wc * (int)((c >> 8) & 0xff) + 8) >>
                 4;
    uint32_t bl = (uint32_t)(wa * (int)(a & 0xff) + wb * (int)(b & 0xff) + wc * (int)(c & 0xff) + 8) >> 4;
    return (r << 16) | (g << 8) | bl;
}

/* One output sub-pixel: the quadrant of centre c towards horizontal neighbour h and vertical
 * neighbour v, with diagonal neighbour d. h2/v2 are the pixels two steps away along the axes
 * (only the xBRZ-style rules look at them; other modes pass c). */
static inline uint32_t corner(int mode, uint32_t c, uint32_t h, uint32_t v, uint32_t d, uint32_t h2, uint32_t v2)
{
    switch (mode) {
    case FILTER_XBRZ:
        if (similar(h, v) && !similar(h, c) && similar(d, h)) {
            /* A diagonal edge crosses this quadrant. If the edge colour continues two steps
             * along either axis it is a real edge, not an isolated notch: cut deeper. */
            return blend2(c, h, (similar(h2, h) || similar(v2, v)) ? 4 : 8);
        }
        if (similar(d, c) && similar(h, v) && !similar(h, c)) return c; /* 1px diagonal line: keep it */
        if (similar(h, c) && similar(v, c)) return blend3(c, h, v, 12, 2); /* gentle gradient smoothing */
        if (similar(h, d) && !similar(h, c) && !similar(v, c) && !similar(v, h)) return blend2(c, h, 12);
        if (similar(v, d) && !similar(v, c) && !similar(h, c) && !similar(h, v)) return blend2(c, v, 12);
        return c;
    case FILTER_HQX:
        if (similar(h, c) && similar(v, c)) return blend3(c, h, v, 8, 4);
        if (similar(h, v) && similar(d, h) && !similar(h, c)) return blend2(c, h, 6);
        if (similar(h, c)) return blend3(c, h, v, 10, 4);
        if (similar(v, c)) return blend3(c, v, h, 10, 4);
        return blend3(c, h, v, 12, 2);
    case FILTER_SUPEREAGLE:
        if (similar(h, d) && similar(v, d) && !similar(d, c)) return blend2(c, d, 5);
        /* Bilinear-like weights for a sample point a quarter pixel towards the corner:
         * centre 9/16, each edge neighbour 3/16, diagonal 1/16. */
        return blend3(c, blend2(h, v, 8), d, 9, 6);
    case FILTER_SCALEFX:
        /* Exact colours only, never a blend: cut the corner when both edge neighbours and the
         * diagonal agree on a colour different from the centre. */
        if (h == v && d == h && h != c) return h;
        return c;
    default:
        return c;
    }
}

static void apply_corners(int mode, const uint8_t *src, int w, int h, uint8_t *dst)
{
    /* Sliding 3x3 window: each step shifts the neighbourhood one pixel right and reads only the
     * new right column, so a frame costs about three pixel reads per source pixel. */
    for (int y = 0; y < h; y++) {
        const uint8_t *row_n = src + (size_t)(y > 0 ? y - 1 : 0) * (size_t)w * 3;
        const uint8_t *row_c = src + (size_t)y * (size_t)w * 3;
        const uint8_t *row_s = src + (size_t)(y + 1 < h ? y + 1 : h - 1) * (size_t)w * 3;
        const uint8_t *row_n2 = src + (size_t)(y > 1 ? y - 2 : 0) * (size_t)w * 3;
        const uint8_t *row_s2 = src + (size_t)(y + 2 < h ? y + 2 : h - 1) * (size_t)w * 3;
        uint8_t *top = dst + (size_t)(2 * y) * (size_t)(2 * w) * 3;
        uint8_t *bottom = top + (size_t)(2 * w) * 3;
        uint32_t nw = row_pixel(row_n, 0), n = nw, west = row_pixel(row_c, 0), c = west;
        uint32_t sw = row_pixel(row_s, 0), s = sw, w2 = c;
        for (int x = 0; x < w; x++) {
            int xr = x + 1 < w ? x + 1 : w - 1;
            uint32_t ne = row_pixel(row_n, xr), e = row_pixel(row_c, xr), se = row_pixel(row_s, xr);
            if (nw == c && n == c && ne == c && west == c && e == c && sw == c && s == c && se == c) {
                put_pixel(top, c);
                put_pixel(top + 3, c);
                put_pixel(bottom, c);
                put_pixel(bottom + 3, c);
            } else {
                uint32_t e2 = c, n2 = c, s2 = c;
                if (mode == FILTER_XBRZ) {
                    e2 = row_pixel(row_c, x + 2 < w ? x + 2 : w - 1);
                    n2 = row_pixel(row_n2, x);
                    s2 = row_pixel(row_s2, x);
                }
                put_pixel(top, corner(mode, c, west, n, nw, w2, n2));
                put_pixel(top + 3, corner(mode, c, e, n, ne, e2, n2));
                put_pixel(bottom, corner(mode, c, west, s, sw, w2, s2));
                put_pixel(bottom + 3, corner(mode, c, e, s, se, e2, s2));
            }
            top += 6;
            bottom += 6;
            nw = n; n = ne; w2 = west; west = c; c = e; sw = s; s = se;
        }
    }
}

static void apply_none(const uint8_t *src, int w, int h, uint8_t *dst)
{
    for (int y = 0; y < h; y++) {
        const uint8_t *row = src + (size_t)y * (size_t)w * 3;
        uint8_t *top = dst + (size_t)(2 * y) * (size_t)(2 * w) * 3;
        for (int x = 0; x < w; x++) {
            memcpy(top + (size_t)(2 * x) * 3, row + (size_t)x * 3, 3);
            memcpy(top + (size_t)(2 * x + 1) * 3, row + (size_t)x * 3, 3);
        }
        memcpy(top + (size_t)(2 * w) * 3, top, (size_t)(2 * w) * 3);
    }
}

/* CRT: each source pixel becomes 2x2 output pixels. The top output row is the bright beam centre,
 * the bottom row is the dark gap between scanlines; a 3-pixel aperture-grille mask attenuates two
 * of the three channels per output column; the left/right halves blur slightly towards the
 * neighbouring source pixel; brightness is boosted to compensate, and a separable vignette darkens
 * the edges. Factors are in 1/256 units. */
static void apply_crt(const uint8_t *src, int w, int h, uint8_t *dst)
{
    int dst_w = 2 * w, dst_h = 2 * h;
    /* Column vignette factors (256 = no darkening, about 205 at the left/right edges). */
    int column_factor[4096];
    for (int dx = 0; dx < dst_w && dx < 4096; dx++) {
        int centred = 2 * dx - (dst_w - 1);
        column_factor[dx] = 256 - 51 * centred * centred / (dst_w * dst_w);
    }
    /* The horizontally blurred source row, shared by the bright and dark output rows. */
    uint8_t blurred[4096 * 3];
    for (int y = 0; y < h; y++) {
        const uint8_t *src_row = src + (size_t)y * (size_t)w * 3;
        if (dst_w <= 4096) {
            for (int dx = 0; dx < dst_w; dx++) {
                int x = dx / 2;
                int side_x = x + ((dx & 1) ? 1 : -1);
                if (side_x < 0) side_x = 0;
                if (side_x >= w) side_x = w - 1;
                put_pixel(blurred + (size_t)dx * 3,
                          blend2(row_pixel(src_row, x), row_pixel(src_row, side_x), 12));
            }
        }
        for (int half = 0; half < 2; half++) {
            int dy = 2 * y + half;
            int scanline = half ? 192 : 320; /* dark gap / bright beam, with compensation */
            int centred = 2 * dy - (dst_h - 1);
            int row_factor = 256 - 51 * centred * centred / (dst_h * dst_h);
            uint8_t *row = dst + (size_t)dy * (size_t)dst_w * 3;
            for (int dx = 0; dx < dst_w; dx++) {
                int factor = scanline * row_factor / 256;
                if (dst_w <= 4096) factor = factor * column_factor[dx] / 256;
                const uint8_t *pixel = dst_w <= 4096 ? blurred + (size_t)dx * 3 : src_row + (size_t)(dx / 2) * 3;
                /* Aperture grille: the channel matching dx % 3 passes at full strength, the
                 * other two are attenuated to 200/256. */
                int mask_channel = dx % 3;
                for (int channel = 0; channel < 3; channel++) {
                    int value = pixel[channel] * factor / 256;
                    if (channel != mask_channel) value = value * 200 / 256;
                    row[(size_t)dx * 3 + channel] = (uint8_t)(value > 255 ? 255 : value);
                }
            }
        }
    }
}

void filter_apply(int mode, const uint8_t *src, int w, int h, uint8_t *dst)
{
    if (!src || !dst || w <= 0 || h <= 0) return;
    switch (mode) {
    case FILTER_XBRZ:
    case FILTER_HQX:
    case FILTER_SUPEREAGLE:
    case FILTER_SCALEFX:
        apply_corners(mode, src, w, h, dst);
        break;
    case FILTER_CRT:
        apply_crt(src, w, h, dst);
        break;
    default:
        apply_none(src, w, h, dst);
        break;
    }
}
