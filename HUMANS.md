# Quake-2, as this fork runs it

id Software's GPL 3.19 Quake 2 source, forked by d3nd3: a GLFW window/input path, a working 64-bit Linux build, SoF-flavoured movement, and a tick-pacing branch still in progress.

![Quake-2 system overview](docs/system.svg)

## Read it left to right

- **Left column is the fork's own delta.** id shipped a Win32/VC6 tree; what actually runs here is `linux/makefile` → `quake2` x86-64 + `ref_gl.so`. `gl_glfw.c` replaces the old X11-only windowing, and `in_linux.c` does the keyboard — both are fork work, not id code.
- **Gameplay is not in the engine.** `game/g_*.c` compiles to `gamex86_64.so`, which `Sys_GetGameAPI` loads at runtime out of `baseq2/`. Engine and rules version separately, so a rules change needs no engine rebuild — and the diagram draws that boundary explicitly.
- **`pmove.c` is why the SoF "straight moving" fix sits in the engine.** Client and server share it: the client predicts with it, the server re-runs it authoritatively. Put the fix anywhere else and prediction fights the server.
- **State is mostly local, and the repo commits binaries anyway.** `baseq2/` (paks, `config.cfg`, saves) is gitignored; `builddir/` keeps object files and a tracked makefile, so commit diffs are full of `.o` churn. Read the source files, not the diffstat.
- **`qcommon/tickpace.c` is diagnostics, not a feature.** On branch `diag/settle-bug` it wraps `Qcommon_Frame` and the win-loop sleep to measure tick pacing, with `tools/settle_diag/` recording results — the `master` path has none of it.

---

Source of truth: [`docs/system.d2`](docs/system.d2) · re-render with [`scripts/render-diagram.sh`](scripts/render-diagram.sh) (`docs/system.svg` light+dark, `docs/system.png` dark 0.5× for gpm desktop). Fork point: `id-Software/Quake-2`.
