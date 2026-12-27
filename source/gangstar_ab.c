/* Diagnostic (GANGSTAR_AB): turns the change under test off and on again every
 * second in one run, so both sides see the same streets and traffic. */
#ifdef GANGSTAR_AB
#include "utils/logger.h"
#include <string.h>
#include <psp2/kernel/processmgr.h>
int gangstar_ab_off;
void gangstar_ab_frame(int playing) {
    static uint64_t last, began, us[2]; static uint32_t frames[2]; static unsigned settle, pairs;
    const uint64_t now = sceKernelGetProcessTimeWide(), took = now - last;
    last = now;
    if (!playing) { settle = 4; us[0] = us[1] = 0; frames[0] = frames[1] = pairs = 0; began = now; return; }
    if (settle) --settle;
    else if (took < 60000) { us[gangstar_ab_off] += took; ++frames[gangstar_ab_off]; }   // stalls are not the change's
    if (now - began < 1000000) return;
    if (gangstar_ab_off && ++pairs % 2 == 0 && frames[0] && frames[1]) {
        l_warn("RIO_AB on_us=%u off_us=%u frames=%u+%u", (unsigned)(us[0] / frames[0]), (unsigned)(us[1] / frames[1]), frames[0], frames[1]);
#ifdef GANGSTAR_VITAGL_VERTEX_COPY_AHEAD_COMPARE
        extern struct { uint64_t us, bytes; unsigned calls; } rio_copy_way[2];
        for (unsigned i = 0; i < 2; ++i) if (rio_copy_way[i].us)
            l_warn("RIO_COPY_WAY %s calls=%u kb=%u us=%u mb_per_s=%u us_per_frame=%u", i ? "system" : "ahead", rio_copy_way[i].calls, (unsigned)(rio_copy_way[i].bytes >> 10), (unsigned)rio_copy_way[i].us,
                (unsigned)(rio_copy_way[i].bytes / rio_copy_way[i].us), (unsigned)(rio_copy_way[i].us / frames[i]));
        rio_copy_way[0].us = rio_copy_way[1].us = rio_copy_way[0].bytes = rio_copy_way[1].bytes = 0; rio_copy_way[0].calls = rio_copy_way[1].calls = 0;
#endif
#ifdef GANGSTAR_STATIC_BUFFERS
        extern struct { uint64_t us; uint32_t calls, pages, remembered; } gangstar_static_way[2];
        for (unsigned i = 0; i < 2; ++i) if (gangstar_static_way[i].calls)
            l_warn("RIO_STATIC_WAY %s us_per_frame=%u calls_per_frame=%u pages_per_call=%u remembered_percent=%u", i ? "before" : "remembering", (unsigned)(gangstar_static_way[i].us / frames[i]),
                gangstar_static_way[i].calls / frames[i], gangstar_static_way[i].pages / gangstar_static_way[i].calls, gangstar_static_way[i].remembered * 100 / gangstar_static_way[i].calls);
        memset(gangstar_static_way, 0, sizeof(gangstar_static_way));
#endif
        us[0] = us[1] = 0; frames[0] = frames[1] = 0;
    }
    began = now; settle = 3; gangstar_ab_off = !gangstar_ab_off;
}
#endif
