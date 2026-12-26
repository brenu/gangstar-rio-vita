"""Regression for the benchmark: a 60 FPS menu must never pass as gameplay."""
from spawn_fps import gameplay_windows, windows


def row(fps=59.9, gameplay=300, frames=300):
    return {"fps": fps, "frames": frames, "gameplay_frames": gameplay}


menu = [row(gameplay=0) for _ in range(20)]
assert gameplay_windows(menu, 0, 3, 6) == (False, None)
transition = row(fps=1.0, gameplay=3, frames=200)
warmup = [row() for _ in range(3)]
measured = [row() for _ in range(6)]
found, selected = gameplay_windows(menu + [transition] + warmup + measured, 10, 3, 6)
assert found and selected == measured  # full-speed gameplay is accepted
assert gameplay_windows(menu + [transition] + warmup + measured[:-1], 10, 3, 6) == (True, None)
assert gameplay_windows([row()] * 10, 10, 0, 1) == (False, None)  # attach excludes old windows
try:
    gameplay_windows(menu + [transition] + warmup + [row(gameplay=0)] + measured, 10, 3, 6)
except ValueError:
    pass
else:
    raise AssertionError("menu during measurement was accepted")
try:
    gameplay_windows([{"frames": 300, "fps": 60}], 0, 0, 1)
except ValueError:
    pass
else:
    raise AssertionError("legacy ambiguous measurements were accepted")
assert windows(b"warning RIO_PERF_RELEASE frames=300 fps=59.9 gameplay_frames=300\n")[0] == row()
print("Spawn benchmark: menus and transitions excluded, 60 FPS gameplay accepted, warmup and attach boundaries verified")
