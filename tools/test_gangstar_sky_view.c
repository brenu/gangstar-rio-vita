// The sky view test must never leave out a box with any point inside the view.
#include "../source/gangstar_sky_view_math.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
static float r(float a, float b) { return a + (b - a) * (float)rand() / (float)RAND_MAX; }
int main(void) {
    unsigned out = 0, reachable = 0;
    for (unsigned n = 0; n < 200000; ++n) {
        // One side of a view: a unit normal through the eye.
        float p[4] = {r(-1, 1), r(-1, 1), r(-1, 1), 0}, eye[3] = {r(-3e4f, 3e4f), r(-3e4f, 3e4f), r(0, 3e3f)};
        const float l = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]); if (l < 0.1f) continue;
        for (int i = 0; i < 3; ++i) p[i] /= l;
        p[3] = -(p[0] * eye[0] + p[1] * eye[1] + p[2] * eye[2]);
        assert(rio_sky_is_side(p, eye));
        float m[16] = {0}; for (int i = 0; i < 12; ++i) if (i % 4 < 3) m[i] = r(-20, 20);
        for (int i = 0; i < 3; ++i) m[12 + i] = eye[i] + r(-100, 100);
        m[15] = 1;
        float box[6]; for (int i = 0; i < 3; ++i) { box[i] = r(-3000, 3000); box[i + 3] = box[i] + r(0, 2000); }
        if (!rio_sky_outside(p, m, box)) { ++reachable; continue; }
        ++out;
        for (unsigned c = 0; c < 8; ++c) {
            const double x = box[c & 1 ? 3 : 0], y = box[c & 2 ? 4 : 1], z = box[c & 4 ? 5 : 2]; double d = p[3];
            for (int i = 0; i < 3; ++i) d += p[i] * (m[i] * x + m[4 + i] * y + m[8 + i] * z + m[12 + i]);
            assert(d > 0);   // every corner is outside
        }
    }
    const float bad = NAN, p[4] = {1, 0, 0, bad}, m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, box[6] = {5, 5, 5, 6, 6, 6};
    assert(!rio_sky_outside(p, m, box));
    assert(out > 10000 && reachable > 10000);
    printf("sky view: %u left out, %u kept\n", out, reachable); return 0;
}
