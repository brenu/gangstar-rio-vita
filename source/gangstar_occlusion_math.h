#ifndef GANGSTAR_OCCLUSION_MATH_H
#define GANGSTAR_OCCLUSION_MATH_H
/* Which objects may be left out because something solid covers them.
 *
 * Each frame, after the solid world is drawn, the GPU tests a rectangle around
 * every object at the depth of its nearest point. The answer arrives a few
 * frames later, so the rectangle is widened by what movement could uncover in
 * the meantime, and anything not certain counts as visible. */
#include <math.h>
#include <stdint.h>
#define RIO_OCC_LAG 2.0f          // frames of movement allowed for; answers come after one
#define RIO_OCC_OLDEST 3u         // frames an answer may be old when it is used
#define RIO_OCC_NEAREST 300.0f    // how close (cm) something hiding an object is taken to be
#define RIO_OCC_GROW 40.0f        // cm added around every box: poses reach outside it
#define RIO_OCC_STREAK 8u         // hidden answers in a row before leaving it out: a passing car does not count
#define RIO_OCC_JUMP 300.0f       // cm in one frame: not the same object any more
#define RIO_OCC_FARTHEST 0.9995f  // the sea reaches past the far end of the depth range
#define RIO_OCC_TOO_WIDE 0.7f     // widened by this much of half the screen: do not try

#define RIO_OCC_SLACK 10.0f       // cm of camera movement always allowed for; also covers what moves in front

// eye, box: where things were; reach, drift: how far (cm) they may have moved since.
typedef struct { float x0, x1, y0, y1, depth; int clipped; float eye[3], box[6], reach, drift; } RioOccRect;
typedef struct {
    uintptr_t object;
    float box[6], moved;          // min, max; cm moved since the frame before
    RioOccRect asked[4];          // by frame & 3
    uint32_t asked_frame[4], asked_slot[4];
    uint32_t seen, answered;      // frames
    unsigned hidden;              // hidden answers in a row
    RioOccRect answer;            // what the last answer was about
} RioOccObject;

/* m: column-major view-projection. eye: camera. eye_moved: cm per frame.
 * Clip z runs from -w to w, as the engine builds it (0x681238). Returns 0 when the
 * object cannot be tested (too near, behind, or too much movement). */
static inline int rio_occ_rect(const float m[16], const float box[6], const float eye[3], const float eye_moved[3],
    float object_moved, RioOccRect *out) {
    const float grow = RIO_OCC_GROW + object_moved * RIO_OCC_LAG;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, depth = 1e9f;
    for (unsigned i = 0; i < 8; ++i) {
        const float x = i & 1 ? box[3] + grow : box[0] - grow, y = i & 2 ? box[4] + grow : box[1] - grow, z = i & 4 ? box[5] + grow : box[2] - grow;
        const float w = m[3] * x + m[7] * y + m[11] * z + m[15];
        if (!(w > 50.0f)) return 0;
        const float cx = (m[0] * x + m[4] * y + m[8] * z + m[12]) / w, cy = (m[1] * x + m[5] * y + m[9] * z + m[13]) / w;
        const float cz = (m[2] * x + m[6] * y + m[10] * z + m[14]) / w;
        if (cx < x0) x0 = cx;
        if (cx > x1) x1 = cx;
        if (cy < y0) y0 = cy;
        if (cy > y1) y1 = cy;
        if (cz < depth) depth = cz;
    }
    // Sideways movement of the camera, as seen past an edge RIO_OCC_NEAREST away.
    const float dx = (box[0] + box[3]) * 0.5f - eye[0], dy = (box[1] + box[4]) * 0.5f - eye[1], dz = (box[2] + box[5]) * 0.5f - eye[2];
    const float far2 = dx * dx + dy * dy + dz * dz, along = eye_moved[0] * dx + eye_moved[1] * dy + eye_moved[2] * dz;
    const float all2 = eye_moved[0] * eye_moved[0] + eye_moved[1] * eye_moved[1] + eye_moved[2] * eye_moved[2];
    const float side2 = far2 > 1.0f ? all2 - along * along / far2 : all2;
    const float sx = sqrtf(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]), sy = sqrtf(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
    const float reach = (side2 < 0 ? 0 : sqrtf(side2)) * RIO_OCC_LAG + RIO_OCC_SLACK;   // stays not-a-number if it is
    const float angle = reach / RIO_OCC_NEAREST;
    if (!(angle * sx < RIO_OCC_TOO_WIDE)) return 0;
    x0 -= angle * sx; x1 += angle * sx; y0 -= angle * sy; y1 += angle * sy;
    if (x0 >= 1 || x1 <= -1 || y0 >= 1 || y1 <= -1) return 0;   // nothing of it on screen to ask about
    out->clipped = x0 < -1 || x1 > 1 || y0 < -1 || y1 > 1;
    out->x0 = x0 < -1 ? -1 : x0; out->x1 = x1 > 1 ? 1 : x1; out->y0 = y0 < -1 ? -1 : y0; out->y1 = y1 > 1 ? 1 : y1;
    out->depth = depth;
    if (!(out->depth > -1 && out->depth < RIO_OCC_FARTHEST)) return 0;
    for (unsigned i = 0; i < 3; ++i) out->eye[i] = eye[i];
    for (unsigned i = 0; i < 6; ++i) out->box[i] = box[i];
    out->reach = reach; out->drift = object_moved * RIO_OCC_LAG + RIO_OCC_GROW * 0.5f;
    return 1;
}

static inline void rio_occ_forget(RioOccObject *o) {
    o->hidden = 0; o->answered = 0; for (unsigned i = 0; i < 4; ++i) o->asked_frame[i] = 0;
}

/* Notes where the object is this frame (frames start at 1). */
static inline void rio_occ_see(RioOccObject *o, uint32_t frame, const float box[6]) {
    if (o->seen == frame) return;
    float moved = 0; int jumped = 0;
    for (unsigned i = 0; i < 6; ++i) {
        const float d = fabsf(box[i] - o->box[i]);
        if (!(d < RIO_OCC_JUMP)) jumped = 1;   // also when it is not a number
        if (d > moved) moved = d;
        o->box[i] = box[i];
    }
    if (o->seen + 1 != frame || jumped) { rio_occ_forget(o); moved = 0; }
    o->moved = moved; o->seen = frame;
}
static inline void rio_occ_asked(RioOccObject *o, uint32_t frame, uint32_t slot, const RioOccRect *rect) {
    o->asked[frame & 3] = *rect; o->asked_frame[frame & 3] = frame; o->asked_slot[frame & 3] = slot;
}
static inline void rio_occ_answer(RioOccObject *o, uint32_t asked_frame, unsigned pixels) {
    const unsigned i = asked_frame & 3;
    if (o->asked_frame[i] != asked_frame || asked_frame <= o->answered) return;
    // A gap means something in between could not be asked about.
    o->hidden = pixels ? 0 : o->answered && asked_frame - o->answered > 2 ? 1 : o->hidden + 1;
    o->answered = asked_frame; o->answer = o->asked[i]; o->asked_frame[i] = 0;
}
/* Has anything moved further than the test allowed for? The camera only counts
 * sideways: moving straight at the object uncovers nothing. */
static inline int rio_occ_outran(const RioOccRect *then, const RioOccRect *now) {
    float d[3], e[3], far2 = 0, along = 0, all2 = 0;
    for (unsigned i = 0; i < 3; ++i) {
        d[i] = (then->box[i] + then->box[i + 3]) * 0.5f - then->eye[i]; e[i] = now->eye[i] - then->eye[i];
        far2 += d[i] * d[i]; along += d[i] * e[i]; all2 += e[i] * e[i];
    }
    if (!(all2 < RIO_OCC_JUMP * RIO_OCC_JUMP * 4)) return 1;
    const float side2 = far2 > 1.0f ? all2 - along * along / far2 : all2;
    if (!(side2 <= then->reach * then->reach + 0.5f)) return 1;
    for (unsigned i = 0; i < 6; ++i) if (!(fabsf(now->box[i] - then->box[i]) <= then->drift)) return 1;
    return 0;
}
/* now: the object's rectangle in this frame, or 0 if it could not be tested. */
static inline int rio_occ_hidden(const RioOccObject *o, uint32_t frame, const RioOccRect *now) {
    if (!now || o->hidden < RIO_OCC_STREAK || !o->answered || frame - o->answered > RIO_OCC_OLDEST) return 0;
    if (rio_occ_outran(&o->answer, now)) return 0;
    if (!o->answer.clipped && !now->clipped) return 1;
    // Part of it was off the screen and not tested: only while the view stands still.
    const float still = 0.01f;
    return fabsf(now->x0 - o->answer.x0) < still && fabsf(now->x1 - o->answer.x1) < still &&
           fabsf(now->y0 - o->answer.y0) < still && fabsf(now->y1 - o->answer.y1) < still;
}
#endif
