// SPDX-License-Identifier: BSD-2-Clause-Patent
// cc -std=gnu11 -g -fsanitize=address,undefined -I package/yoga-usb tests/camera-shapes.c package/yoga-usb/surface_colour.c -o /tmp/camera-shapes && /tmp/camera-shapes
// The four shapes the camera extension offers (package/camera/SurfaceCameraExtension.mm: kShapes, and how it places each in the sensor's
// picture) are made from both sensors' pictures, every way turned, without reading or writing outside them.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_colour.h"
int main(void) {
    struct surface_colour_raw raw; memset(&raw, 0, sizeof raw);
    static const unsigned shapes[][3] = {{1280,720,1},{1920,1080,0},{960,720,1},{1440,1080,0}};
    static const unsigned sensors[][2] = {{1928,1092},{2104,1560}};
    for (int s = 0; s < 2; ++s) {
        raw.width = sensors[s][0]; raw.height = sensors[s][1]; raw.stride = (raw.width * 10 / 8 + 7) & ~7u;
        unsigned char *data = calloc(raw.stride, raw.height + 2);
        raw.bytes = data;
        struct surface_colour c; memset(&c, 0, sizeof c);
        for (int n = 0; n < 4; ++n) {
            unsigned w = shapes[n][0], h = shapes[n][1], t = shapes[n][2];
            unsigned across = t ? w / 2 * 3 : w, down = t ? h / 2 * 3 : h, left = ((raw.width - across) / 2) & ~1u, top = ((raw.height - down) / 2) & ~1u;
            unsigned char *y = malloc(w * h), *uv = malloc(w * h / 2);
            for (int turn = 0; turn < 4; ++turn) { int r = surface_colour_420(&c, &raw, left, top, w, h, t, turn, 0, h, y, w, uv, w); if (r) { printf("FAIL %ux%u thirds %u sensor %u: %d\n", w, h, t, raw.width, r); return 1; } }
            free(y); free(uv);
        }
        free(data);
    }
    puts("all four shapes from both sensors: converted");
    return 0;
}
