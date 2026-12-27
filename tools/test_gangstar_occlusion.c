#include "gangstar_occlusion_math.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
// A camera at the origin looking along +x, y to the left, z up; near 10, far 100000.
static void look(float m[16]) {
    memset(m, 0, 64);
    const float n = 10, f = 100000, a = (f + n) / (f - n), b = -2 * f * n / (f - n);
    m[4] = -1.5f; m[9] = 2.5f; m[2] = a; m[14] = b; m[3] = 1;
}
static const float still[3] = {0, 0, 0}, origin[3] = {0, 0, 0};
static void answer(RioOccObject *o, uint32_t f, const float *box, const RioOccRect *r, unsigned pixels) {
    rio_occ_see(o, f, box); rio_occ_asked(o, f, 0, r); rio_occ_answer(o, f, pixels);
}
int main(void) {
    float m[16]; RioOccRect r, wide, side; look(m);
    const float ahead[6] = {2000, -50, -100, 2100, 50, 100};
    assert(rio_occ_rect(m, ahead, origin, still, 0, &r) && !r.clipped);
    // The rectangle covers every corner of the box, and is at least as near.
    for (int i = 0; i < 8; ++i) {
        const float x = ahead[i & 1 ? 3 : 0], y = ahead[i & 2 ? 4 : 1], z = ahead[i & 4 ? 5 : 2];
        const float cx = -1.5f * y / x, cy = 2.5f * z / x, cz = (m[2] * x + m[14]) / x;
        assert(cx >= r.x0 && cx <= r.x1 && cy >= r.y0 && cy <= r.y1 && cz >= r.depth);
    }
    // Moving sideways or an object that moves widens it; moving straight at it hardly does.
    const float left[3] = {0, 6, 0}, on[3] = {6, 0, 0}, fast[3] = {0, 90, 0};
    assert(rio_occ_rect(m, ahead, origin, left, 0, &wide) && wide.x0 < r.x0 - 0.05f && wide.x1 > r.x1 + 0.05f);
    assert(rio_occ_rect(m, ahead, origin, on, 0, &side) && fabsf(side.x0 - r.x0) < 0.001f);
    assert(rio_occ_rect(m, ahead, origin, still, 20, &side) && side.x0 < r.x0 && side.depth < r.depth);
    assert(!rio_occ_rect(m, ahead, origin, fast, 0, &side));
    const float sea[6] = {120000, -90000, -500, 300000, 90000, -500}; assert(!rio_occ_rect(m, sea, origin, still, 0, &side));
    // Behind, around the camera, off screen, not a number: cannot be tested.
    const float behind[6] = {-2100, -50, -100, -2000, 50, 100}, around[6] = {-100, -100, -100, 100, 100, 100}, off[6] = {2000, 9000, 0, 2100, 9100, 100};
    assert(!rio_occ_rect(m, behind, origin, still, 0, &side) && !rio_occ_rect(m, around, origin, still, 0, &side) && !rio_occ_rect(m, off, origin, still, 0, &side));
    const float broken[6] = {NAN, 0, 0, NAN, 0, 0}, lost[3] = {NAN, 0, 0};
    assert(!rio_occ_rect(m, broken, origin, still, 0, &side) && !rio_occ_rect(m, ahead, origin, lost, 0, &side));
    // Hidden only after enough hidden answers in a row; one pixel undoes it at once.
    RioOccObject o; memset(&o, 0, sizeof(o));
    for (uint32_t f = 10; f < 10 + RIO_OCC_STREAK; ++f) { assert(!rio_occ_hidden(&o, f, &r)); answer(&o, f, ahead, &r, 0); }
    uint32_t f = 9 + RIO_OCC_STREAK;
    assert(rio_occ_hidden(&o, f + 2, &r) && !rio_occ_hidden(&o, f + 2, 0));
    assert(!rio_occ_hidden(&o, f + 6, &r));                     // the answer is too old
    RioOccObject p = o; answer(&p, f + 1, ahead, &r, 1); assert(!rio_occ_hidden(&p, f + 2, &r));
    // A camera cut, or a sudden start, makes older answers worthless; driving straight on does not.
    const float cut[3] = {0, 5000, 0}, start[3] = {0, 30, 0}, nudge[3] = {0, 3, 0}, forward[3] = {200, 0, 0};
    assert(rio_occ_rect(m, ahead, cut, still, 0, &side) && !rio_occ_hidden(&o, f + 2, &side));
    assert(rio_occ_rect(m, ahead, start, still, 0, &side) && !rio_occ_hidden(&o, f + 2, &side));
    assert(rio_occ_rect(m, ahead, nudge, still, 0, &side) && rio_occ_hidden(&o, f + 2, &side));
    assert(rio_occ_rect(m, ahead, forward, still, 0, &side) && rio_occ_hidden(&o, f + 2, &side));
    float walked[6]; for (int i = 0; i < 6; ++i) walked[i] = ahead[i] + 60;
    assert(rio_occ_rect(m, walked, origin, still, 0, &side) && !rio_occ_hidden(&o, f + 2, &side));
    // Not seen for a frame, or somewhere else entirely: starts over.
    p = o; rio_occ_see(&p, f + 2, ahead); assert(!rio_occ_hidden(&p, f + 2, &r));
    float far_away[6]; for (int i = 0; i < 6; ++i) far_away[i] = ahead[i] + 1000;
    p = o; rio_occ_see(&p, f + 1, far_away); assert(!rio_occ_hidden(&p, f + 1, &r));
    p = o; rio_occ_see(&p, f + 1, broken); assert(!rio_occ_hidden(&p, f + 1, &r));
    // Answers out of order, twice, or for a question from another frame change nothing.
    p = o; rio_occ_answer(&p, f, 5); rio_occ_answer(&p, f - 1, 5); rio_occ_answer(&p, f + 4, 5); assert(p.hidden == o.hidden);
    // Partly off the screen: only while the view stands still.
    const float edge[6] = {2000, 1200, -100, 2100, 1400, 100}; memset(&p, 0, sizeof(p));
    assert(rio_occ_rect(m, edge, origin, still, 0, &side) && side.clipped);
    for (f = 10; f < 10 + RIO_OCC_STREAK; ++f) answer(&p, f, edge, &side, 0);
    assert(rio_occ_hidden(&p, f, &side));
    RioOccRect turned = side; turned.x1 += 0.05f; turned.x0 += 0.05f; assert(!rio_occ_hidden(&p, f, &turned));
    // An object is noted once a frame, so a second collection does not make it look still.
    memset(&p, 0, sizeof(p)); rio_occ_see(&p, 1, ahead); float step[6]; for (int i = 0; i < 6; ++i) step[i] = ahead[i] + 7;
    rio_occ_see(&p, 2, step); rio_occ_see(&p, 2, step); assert(p.moved == 7);
    puts("gangstar occlusion rules: ok");
    return 0;
}
