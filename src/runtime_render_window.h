/* sotc: the render size of the game window (the launcher's output "Window", SOTC_OUTPUT_RES=window).
 * scripts/sotc_modes.py --render window writes out/render-sites.bin: every render size write with
 * its kind, and the game's base size and limits. Once bb-probe has opened the window, these
 * functions pick the render size for the window's pixel size and fill the writes in, as
 * sotc_modes.py does for a fixed size (render_values, aspect_switch). */
#ifndef RUNTIME_RENDER_WINDOW_H
#define RUNTIME_RENDER_WINDOW_H
#include <stddef.h>
#include <stdint.h>

#define RENDER_WINDOW_MAX_SITES 128

typedef struct {
    uint64_t pool;                /* the render target pool at the base size */
    uint64_t low_mem_pixels;      /* above this many pixels: cmdline-large.bin */
    uint64_t min_w, min_h, max_w, max_h, align;
    uint64_t base_w, base_h;      /* the game's own 16:9 size (the identity: no writes) */
    uint64_t count;
    struct { uint64_t offset; char kind[5]; } sites[RENDER_WINDOW_MAX_SITES];
} RenderWindowTable;

typedef struct { uint64_t offset; uint64_t size; unsigned char data[4]; } RenderWindowWrite;

/* Reads render-sites.bin; 0 on success, -1 with a message in error. */
int render_window_load(const char *path, RenderWindowTable *table, char *error, size_t error_size);
/* The render size for a window of w x h pixels: the window's size on the render grid (the largest
 * size of the same aspect on it, as the launcher's render_size), kept within the table's limits
 * with the window's shape. scale > 1: the upscaler renders that much smaller (the launcher's
 * dlss_render). 0 when the window is the game's base size (no render writes). */
int render_window_size(const RenderWindowTable *table, int w, int h, double scale, int *rw, int *rh);
/* 1 when w x h is wider than the base aspect by more than 2% (sotc_modes.py is_wide). */
int render_window_is_wide(const RenderWindowTable *table, int w, int h);
/* sotc_modes.py aspect_switch for render size w x h: whether the display aspect is written, with
 * SOTC_WIDE_ASPECT from the environment. */
int render_window_aspect(const RenderWindowTable *table, int w, int h);
/* The writes for render size w x h, as sotc_modes.py render_patches: the display aspect when
 * aspect is set. Returns the number written to out. */
size_t render_window_writes(const RenderWindowTable *table, int w, int h, int aspect,
                            RenderWindowWrite *out, size_t max);
#endif
