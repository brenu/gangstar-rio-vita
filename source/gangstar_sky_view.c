/* Draws only the pieces of the sky that can be in view, with the same picture.
 *
 * CustomSkyBoxSceneNode::render (0x473118) draws 73 separate pieces all around the
 * camera, every frame, wherever it looks. The loop's call to each piece's render
 * comes here first, and a piece whose box is wholly past one side of the view is
 * left out. Anything unexpected is drawn. */
#if defined(GANGSTAR_SKY_VIEW) && defined(__vita__)
#include "gangstar_redirect.h"
#include "gangstar_sky_view_math.h"
#include "utils/logger.h"
#define CAMERA_FRUSTUM 0x681814u   // CCameraSceneNode::getViewFrustum: return this + 320
#define MESH_RENDER 0x7cb704u      // collada CMeshSceneNode::render
static unsigned pieces, left_out, unsure;
int gangstar_sky_state;            // for the check: 1 a piece to draw, 2 one to leave out
static inline uint32_t w(uintptr_t at) { return *(const uint32_t *)at; }

static int outside(uintptr_t node) {
    const uintptr_t base = so_mod.text_base;
    const uintptr_t manager = ((uintptr_t (*)(void))(base + 0x50153c))();
    const uintptr_t camera = manager ? ((uintptr_t (*)(uintptr_t))(base + 0x503f50))(manager) : 0;
    if (!camera || w(w(camera) + 316) != base + CAMERA_FRUSTUM || w(w(node) + 40) == 0 || !w(node + 268)) { ++unsure; return 0; }
    const float *const box = ((const float *(*)(uintptr_t))w(w(node) + 68))(node);
    if (!box || !(box[0] <= box[3] && box[1] <= box[4] && box[2] <= box[5])) { ++unsure; return 0; }
    const float *const eye = (const float *)(camera + 320), *const planes = eye + 3;   // eye, then six planes
    unsigned sides = 0; int out = 0;
    for (unsigned i = 0; i < 6; ++i) if (rio_sky_is_side(planes + i * 4, eye)) { ++sides; out |= rio_sky_outside(planes + i * 4, (const float *)(node + 16), box); }
    if (sides != 4) { ++unsure; return 0; }
    return out;
}
static uintptr_t render_piece(uintptr_t node, uintptr_t part) {
    ++pieces;
    const int out = w(w(node) + 68) == so_mod.text_base + 0x7cb0e8u ? outside(node) : (++unsure, 0);
    left_out += (unsigned)out;
#ifdef GANGSTAR_SKY_VIEW_VERIFY
    gangstar_sky_state = out ? 2 : 1;
#else
    if (out) return 0;
#endif
    const uintptr_t r = ((uintptr_t (*)(uintptr_t, uintptr_t))w(w(node) + 40))(node, part);
    gangstar_sky_state = 0;
    return r;
}
void gangstar_sky_view_install(void) {
    // mov lr, pc; ldr pc, [r3, #40]: lr is already right when the second one runs.
    if (*(const uint32_t *)(so_mod.text_base + 0x47364c) != 0xe1a0e00fu || !gangstar_redirect(0x473650, 0xe593f028u, render_piece, 0))
        l_warn("RIO_SKY_VIEW engine code not recognised");
}
void gangstar_sky_view_report(unsigned frames) {
    if (!frames) return;
    l_warn("RIO_SKY_VIEW per_frame pieces=%u left_out=%u unsure=%u", pieces / frames, left_out / frames, unsure / frames);
    pieces = left_out = unsure = 0;
}
#endif
