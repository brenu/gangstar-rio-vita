#include "gangstar_script_pace.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    RioScriptPace p; memset(&p, 0, sizeof(p));
    const uint64_t B = RIO_SCRIPT_PACE_BUDGET_US;
    // Within the budget nothing is held.
    assert(!rio_script_pace_check(&p, 1, 0x100, 1000));
    assert(!rio_script_pace_check(&p, 1, 0x200, 1000 + B - 1));
    // Over the budget the next command is held, also when asked again that frame.
    assert(rio_script_pace_check(&p, 1, 0x300, 1000 + B));
    assert(rio_script_pace_check(&p, 1, 0x300, 1000 + B + 5));
    assert(rio_script_pace_check(&p, 1, 0x400, 1000 + B + 9));
    // Next frame: a new budget, so the held commands run.
    assert(!rio_script_pace_check(&p, 2, 0x300, 50000));
    assert(!rio_script_pace_check(&p, 2, 0x400, 50001));
    // A command held on the previous frame is never held again, even over budget.
    assert(rio_script_pace_check(&p, 2, 0x500, 50000 + B));
    assert(!rio_script_pace_check(&p, 3, 0x600, 90000));
    assert(!rio_script_pace_check(&p, 3, 0x500, 90000 + B * 3));
    // ... but another command still is.
    assert(rio_script_pace_check(&p, 3, 0x700, 90000 + B * 3));
    // Skipped frame numbers start a fresh budget.
    assert(!rio_script_pace_check(&p, 9, 0x700, 200000));
    // The ring wraps without losing the progress guarantee for the latest holds.
    for (unsigned i = 0; i < 40; ++i) {
        unsigned f = 100 + 2 * i; uint64_t t = 1000000 + i * 100000;
        assert(!rio_script_pace_check(&p, f, 0x1000, t));
        assert(rio_script_pace_check(&p, f, 0x2000 + i, t + B));
        assert(!rio_script_pace_check(&p, f + 1, 0x1000, t + 50000));
        assert(!rio_script_pace_check(&p, f + 1, 0x2000 + i, t + 50000 + B));
    }
    // Only Script::update calls made from inside ScriptManager::update may be paced.
    assert(rio_script_pace_caller(0x5554d0, 0x5553b8, 4480));
    assert(rio_script_pace_caller(0x5553b8, 0x5553b8, 4480));
    assert(!rio_script_pace_caller(0x5553b8 + 4480, 0x5553b8, 4480));
    assert(!rio_script_pace_caller(0x59eee0, 0x5553b8, 4480));   // NativeReleaseShop
    assert(!rio_script_pace_caller(0x5553b4, 0x5553b8, 4480));
    assert(!rio_script_pace_caller(0x5554d0, 0, 4480));
    puts("Script pacing: ScriptManager-only callers, budget, same-frame hold, next-frame release, no two-frame hold, fresh frames and ring wrap passed");
    return 0;
}
