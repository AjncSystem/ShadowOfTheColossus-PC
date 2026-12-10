/* sotc: the render size of the game window (runtime_render_window.h). */
#include "runtime_render_window.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int read_u64(FILE *f, uint64_t *value) { return fread(value, 8, 1, f) == 1 ? 0 : -1; }

int render_window_load(const char *path, RenderWindowTable *t, char *error, size_t error_size) {
    memset(t, 0, sizeof(*t));
    FILE *f = fopen(path, "rb");
    char magic[8];
    int ok = f && fread(magic, 1, 8, f) == 8 && !memcmp(magic, "SOTCRS01", 8) &&
             !read_u64(f, &t->pool) && !read_u64(f, &t->low_mem_pixels) && !read_u64(f, &t->min_w) &&
             !read_u64(f, &t->min_h) && !read_u64(f, &t->max_w) && !read_u64(f, &t->max_h) &&
             !read_u64(f, &t->align) && !read_u64(f, &t->base_w) && !read_u64(f, &t->base_h) &&
             !read_u64(f, &t->count) && t->count <= RENDER_WINDOW_MAX_SITES && t->align &&
             t->base_w && t->base_h && t->min_w && t->min_h && t->max_w >= t->min_w && t->max_h >= t->min_h;
    for (uint64_t i = 0; ok && i < t->count; ++i) {
        ok = !read_u64(f, &t->sites[i].offset) && fread(t->sites[i].kind, 1, 4, f) == 4;
        t->sites[i].kind[4] = 0;
    }
    ok = ok && !read_u64(f, &t->vert_plus_offset) && !read_u64(f, &t->code_size) &&
         t->code_size <= RENDER_WINDOW_MAX_CODE && fread(t->code, 1, t->code_size, f) == t->code_size &&
         !read_u64(f, &t->add_at) && !read_u64(f, &t->invk_at) && t->add_at + 4 <= t->code_size &&
         t->invk_at + 4 <= t->code_size && fgetc(f) == EOF;
    if (f) fclose(f);
    if (!ok) snprintf(error, error_size, "bad render size table %s (run scripts/sotc_modes.py --render window)", path);
    return ok ? 0 : -1;
}

int render_window_is_wide(const RenderWindowTable *t, int w, int h) {
    return (double)w * (double)t->base_h > (double)h * (double)t->base_w * 1.02;
}

int render_window_is_tall(const RenderWindowTable *t, int w, int h) {
    return (double)h * (double)t->base_w > (double)w * (double)t->base_h * 1.02;
}

void render_window_switches(const RenderWindowTable *t, int w, int h, int *aspect, int *vert_plus) {
    const char *vp = getenv("SOTC_VERT_PLUS"), *wa = getenv("SOTC_WIDE_ASPECT");
    *vert_plus = render_window_is_tall(t, w, h) && !(vp && strcmp(vp, "1"));
    *aspect = wa ? !strcmp(wa, "1") : render_window_is_wide(t, w, h) || *vert_plus;
}

/* The launcher's render_size: a size off the grid renders at the largest size of the same aspect
 * on it, else at the nearest one below. */
static void on_grid(const RenderWindowTable *t, int w, int h, int *rw, int *rh) {
    const int a = (int)t->align;
    if (w % a == 0 && h % a == 0) { *rw = w; *rh = h; return; }
    for (int y = h - h % a; y >= (int)t->min_h; y -= a) {
        if ((int64_t)y * w % ((int64_t)h * a) == 0) { *rw = (int)((int64_t)y * w / h); *rh = y; return; }
    }
    *rw = w - w % a;
    *rh = h - h % a;
}

/* The launcher's dlss_render: the height the scale asks for, on the grid with the exact aspect
 * when a height within 6% of it has one. */
static void scaled(const RenderWindowTable *t, int w, int h, double scale, int *rw, int *rh) {
    const int a = (int)t->align;
    const double target = h / scale;
    int best = -1;
    for (int y = (int)t->min_h; y <= h; y += a) {
        if ((int64_t)y * w % ((int64_t)h * a) == 0 && fabs(y - target) <= target * 0.06 &&
            (best < 0 || fabs(y - target) < fabs(best - target))) best = y;
    }
    int y = best >= 0 ? best : (int)fmax((double)t->min_h, nearbyint(target / a) * a);
    int x = (int)fmax((double)t->min_w, nearbyint((double)y * w / h / a) * a);
    *rw = x;
    *rh = y;
}

int render_window_size(const RenderWindowTable *t, int w, int h, double scale, int *rw, int *rh) {
    if (w <= 0 || h <= 0) return 0;
    if ((uint64_t)w == t->base_w && (uint64_t)h == t->base_h && scale <= 1.0) return 0;
    /* Outside the limits: the same shape, as large (or as small) as they allow. */
    double fit = 1.0;
    if ((uint64_t)w > t->max_w || (uint64_t)h > t->max_h)
        fit = fmin((double)t->max_w / w, (double)t->max_h / h);
    else if ((uint64_t)w < t->min_w || (uint64_t)h < t->min_h)
        fit = fmax((double)t->min_w / w, (double)t->min_h / h);
    int fw = (int)floor(w * fit), fh = (int)floor(h * fit);
    if (fit > 1.0) { fw = (int)ceil(w * fit); fh = (int)ceil(h * fit); }
    if (scale > 1.0) scaled(t, fw, fh, scale, rw, rh);
    else on_grid(t, fw, fh, rw, rh);
    const int a = (int)t->align;
    if (*rw > (int)t->max_w) *rw = (int)t->max_w - (int)t->max_w % a;
    if (*rh > (int)t->max_h) *rh = (int)t->max_h - (int)t->max_h % a;
    if (*rw < (int)t->min_w) *rw = (int)t->min_w;
    if (*rh < (int)t->min_h) *rh = (int)t->min_h;
    return !((uint64_t)*rw == t->base_w && (uint64_t)*rh == t->base_h);
}

static void put_u32(unsigned char *to, uint32_t v) { memcpy(to, &v, 4); }
static void put_f32(unsigned char *to, double v) { const float f = (float)v; memcpy(to, &f, 4); }

static int value(const RenderWindowTable *t, const char *kind, int w, int h, unsigned char *to) {
    if (!strcmp(kind, "W")) put_u32(to, (uint32_t)w);
    else if (!strcmp(kind, "H")) put_u32(to, (uint32_t)h);
    else if (!strcmp(kind, "w")) put_f32(to, w);
    else if (!strcmp(kind, "h")) put_f32(to, h);
    else if (!strcmp(kind, "w2")) put_f32(to, w / 2.0);
    else if (!strcmp(kind, "h2")) put_f32(to, h / 2.0);
    else if (!strcmp(kind, "a") || !strcmp(kind, "A")) put_f32(to, (double)w / h);
    else if (!strcmp(kind, "v")) put_f32(to, (double)t->base_h * w / h);
    else if (!strcmp(kind, "P")) {
        /* sotc_modes.py render_pool: the base pool scaled by the pixels, in 64 KiB pages. */
        uint64_t pool = t->pool * (uint64_t)w * (uint64_t)h / (t->base_w * t->base_h);
        if (pool < t->pool) pool = t->pool;
        put_u32(to, (uint32_t)((pool + 0xffff) & ~(uint64_t)0xffff));
    } else return -1;
    return 0;
}

size_t render_window_writes(const RenderWindowTable *t, int w, int h, int aspect, int vert_plus,
                            RenderWindowWrite *out, size_t max) {
    size_t n = 0;
    for (uint64_t i = 0; i < t->count && n < max; ++i) {
        if (!strcmp(t->sites[i].kind, "A") && !aspect) continue;
        out[n].offset = t->sites[i].offset;
        out[n].size = 4;
        if (value(t, t->sites[i].kind, w, h, out[n].data)) continue;
        ++n;
    }
    if (vert_plus && n < max) {
        /* sotc_modes.py vert_plus_patch: ADD = 4 - bits(A), INVK = A * 9/16 (as a float). */
        const float a = (float)((double)w / h);
        uint32_t bits;
        memcpy(&bits, &a, 4);
        out[n].offset = t->vert_plus_offset;
        out[n].size = t->code_size;
        memcpy(out[n].data, t->code, t->code_size);
        put_u32(out[n].data + t->add_at, 4u - bits);
        put_f32(out[n].data + t->invk_at, (double)w / h * t->base_h / t->base_w);
        ++n;
    }
    return n;
}
