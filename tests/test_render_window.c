/* sotc: src/runtime_render_window.c against scripts/sotc_modes.py (tests/test_render_size.py runs
 * this): render-window-test TABLE W H [SCALE] prints the render size it picks for a W x H window,
 * then each write as "offset hexbytes". */
#include <stdio.h>
#include <stdlib.h>
#include "runtime_render_window.h"

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: %s TABLE W H [SCALE]\n", argv[0]); return 2; }
    static RenderWindowTable table;
    char error[512];
    if (render_window_load(argv[1], &table, error, sizeof(error))) { fprintf(stderr, "%s\n", error); return 1; }
    const int w = atoi(argv[2]), h = atoi(argv[3]);
    int rw = 0, rh = 0;
    if (!render_window_size(&table, w, h, argc > 4 ? atof(argv[4]) : 1.0, &rw, &rh)) { printf("render none\n"); return 0; }
    printf("render %dx%d\n", rw, rh);
    int aspect = 0, vert_plus = 0;
    render_window_switches(&table, rw, rh, &aspect, &vert_plus);
    static RenderWindowWrite writes[RENDER_WINDOW_MAX_SITES + 1];
    const size_t n = render_window_writes(&table, rw, rh, aspect, vert_plus, writes, RENDER_WINDOW_MAX_SITES + 1);
    for (size_t i = 0; i < n; ++i) {
        printf("%llu ", (unsigned long long)writes[i].offset);
        for (uint64_t b = 0; b < writes[i].size; ++b) printf("%02x", writes[i].data[b]);
        printf("\n");
    }
    return 0;
}
