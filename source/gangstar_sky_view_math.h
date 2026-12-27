#ifndef GANGSTAR_SKY_VIEW_MATH_H
#define GANGSTAR_SKY_VIEW_MATH_H
/* Is a box entirely outside one side of the camera's view?
 *
 * plane: normal and distance, positive outside, as the engine keeps them (0x6b0998).
 * m: the object's column-major transform. box: min, max in the object's own space.
 * The box counts as larger than it is by RIO_SKY_MARGIN, and anything that is not
 * a number counts as inside. */
#include <math.h>
#define RIO_SKY_MARGIN 0.02f
static inline int rio_sky_outside(const float plane[4], const float m[16], const float box[6]) {
    float middle = plane[3], reach = 0;
    for (unsigned a = 0; a < 3; ++a) {
        const float along = plane[0] * m[a * 4] + plane[1] * m[a * 4 + 1] + plane[2] * m[a * 4 + 2];
        middle += plane[a] * m[12 + a] + along * (box[a] + box[a + 3]) * 0.5f;
        reach += fabsf(along * (box[a + 3] - box[a])) * 0.5f;
    }
    return middle > reach * (1.0f + RIO_SKY_MARGIN) + 1.0f;
}
/* The planes that meet at the camera are the sides of the view. The far one is left
 * out: the sky moves it while it draws. */
static inline int rio_sky_is_side(const float plane[4], const float eye[3]) {
    const float length2 = plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2];
    return length2 > 0.98f && length2 < 1.02f && fabsf(plane[0] * eye[0] + plane[1] * eye[1] + plane[2] * eye[2] + plane[3]) < 1.0f;
}
#endif
