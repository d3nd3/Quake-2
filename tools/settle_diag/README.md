# settle_diag — Q2-grounded settle bug simulator

Branch: `diag/settle-bug`

Replays the stock Quake 2 dedicated-server loop against the SoF Buddy
`tick_pacing` settle correction, using this tree's real engine structure as
the reference model.

## Q2 source map

| Mechanism | File | What it does |
|---|---|---|
| Main loop | `win32/sys_win.c` | `Sleep(1)` → sample `msec` → `Qcommon_Frame` → `oldtime=newtime` |
| Frame | `qcommon/common.c` | `Cbuf_Execute()` then `SV_Frame(msec)` |
| Tick clock | `server/sv_main.c` | `svs.realtime += msec`; tick when caught up |
| Server clamp | `server/sv_main.c` | `sv highclamp` when `sv.time < svs.realtime` |
| Client clamp | `client/cl_ents.c` | `high clamp N` when `cl.time > cl.frame.servertime` |

The settle bug lives in the gap between **msec sampled before** `Cbuf_Execute`
and **wall time consumed during** the drain.

## Modes

| Mode | Behavior |
|---|---|
| `stock` | Vanilla Q2 — no Sleep skip, no settle |
| `skip_only` | Skip next `Sleep(1)` on boundary-straddling drain |
| `settle_broken` | Unsigned until + Pre++saved + credit `elapsed` (live bug stack) |
| `settle_fix` | Raw signed until + saved-on-tick-only + credit `untilAfterMsec` |

## Run

```bash
tools/settle_diag/run.sh              # settle_diag + saved_audit (simulators)
tools/settle_diag/run_q2_dedicated.sh # build q2ded + in-tree tickpace autotest
```

### In-tree Q2 dedicated (`diag/settle-bug`)

Settle logic lives in the real engine path, not a sidecar simulator:

| Piece | File |
|---|---|
| Settle fix | `server/tickpace.c` |
| Hooks | `qcommon/common.c` (`Qcommon_Frame`) |
| Win32-style loop | `linux/sys_linux.c` (`_tickpace_winloop`) |
| Headless build | `tools/settle_diag/build_q2ded.sh` → `q2ded` |

Cvars: `_tickpace`, `_tickpace_settle`, `_tickpace_broken` (0=fixed, 1=regression),
`_tickpace_saved`, `_tickpace_winloop`, `_tickpace_autotest*`, `_tickpace_drain_*`.

Autotest loads `demo1` (only map in this tree's `pak0`). Workload is SoF-like:
most sub-ticks have no synthetic drain; a 7 ms cbuf burst runs only when the
frame is 1–8 ms from the tick boundary (where real cmd work would straddle).
Writes
`tickpace_autotest.result` and quits. `SV_Frame` uses SoF-style early `return`
when `svs.realtime < sv.time` (no `NET_Sleep`).

`saved_audit` is the deep `_saved` harness:

- **2706-combo fuzz sweep** (cost 4–25 ms, period 5–45 ms, jitter 0–2)
- Accounting: `saved <= straddles` always; `settleNoTick == 0`
- Idle 10 min: `saved=0`
- Phantom unsigned straddle: broken Pre++ **500** vs fixed **0**
- Skip rescue: `saved++` only when `ConsumeSkipNextSleep` fired that frame
- Settle: `saved++` only on same-frame tick with `rescueLateMs > 0`
- 37 ms / 25 ms regime: `saved/ticks ≈ 0.67` (session bug was **~1.0**)
- 10 min continuous: rate plateaus (~49/min live-like), no runaway

## Pass/fail (`run.sh` exits 0)

- **idle**: `settle_fix` `_saved` stays 0
- **phantom straddle** (`svs=105`, corrupt `settleMs`): broken inflates saved
  500×; fixed does not
- **live-like**: `settle_fix` saved tracks `skip_only`; stable per-minute rate
- **direct straddle**: buggy over=5–7, fixed over=0

## Proof (2026-03-20)

sof_buddy-server harness (`tools/tests/tick_pacing/run.sh`):

```
direct straddle: buggy over=5 fixed over=0
live-like A/B:   buggy over_max=6 | fixed over_max=1
live-like prod:  settle over_max=1 late=3.3ms (elapsed bug was 5-7)
```

The fix is crediting `untilAfterMsec` in `tick_pacing.cpp`, not post-drain
`elapsed`. Re-run `tools/settle_diag/run.sh` for the Q2-side replay.

## Key findings (diag/settle-bug branch)

### Straddle trace proves the credit quantity bug

With a 7 ms drain straddling the boundary (`until=3`, `elapsed=7`):

| Mode | Credit | Overshoot at tick |
|---|---|---|
| `settle_bug` | **+7** (full elapsed) | **2–4 ms** |
| `settle_fix` | **+3** (untilAfterMsec) | **0 ms** |

Overshoot of 2–4 ms before server clamp → irregular snapshot wall spacing →
client `high clamp 5–7` (gap+ tracks max clamp).

### Skip-only vs settle in live-like scenario

60 s run with 7 ms cmds every 9 ms:

| Mode | cl_hi count | max clamp | gap+ |
|---|---|---|---|
| `skip_only` | 1 | 9 | 9 |
| `settle_bug` | 12 | 8 | 9 |
| `settle_fix` | 12 | 8 | 9 |

Settle (even fixed) can increase cl_hi vs skip-only in some drain regimes.
The live server's 5–7 spam with tickpace on may be settle-specific or a
combination of skip + settle + sofplus phase-locking not captured here.

### Q2 source anchors

See `Q2_REFS.md` for exact file:line references into this tree.

## Relation to sof_buddy-server

The same logic is tested in `sof_buddy-server/tools/tests/tick_pacing/`.
This harness exists so the bug can be reasoned about against readable,
unmodified Q2 source without the DLL hook layer.
