# Q2 source cross-references for the settle bug

These are the exact locations in this tree that the simulator models.

## WinMain loop — msec sampled before drain

`win32/sys_win.c:630-658`

```c
while (1) {
    Sleep(1);                    // dedicated path
    do {
        newtime = Sys_Milliseconds();
        time = newtime - oldtime;
    } while (time < 1);
    Qcommon_Frame(time);
    oldtime = newtime;           // AFTER Qcommon_Frame
}
```

**Settle insight:** `oldtime` is updated after the frame, so the next
iteration's `msec` spans the same drain wall time. Any settle credit folded
into `msec` on iteration N is unwound by the engine's own sampling on N+1.

## Qcommon_Frame — drain before SV_Frame

`qcommon/common.c:1543-1554`

```c
Cbuf_Execute();
SV_Frame(msec);
```

**Settle insight:** `msec` was fixed at loop top, before `Cbuf_Execute` ran.
Wall time consumed in the drain is not in `msec` when `SV_Frame` decides
whether to tick.

## SV_Frame — clock accumulation and tick gate

`server/sv_main.c:760-800`

```c
svs.realtime += msec;
if (svs.realtime < sv.time) {
    if (sv.time - svs.realtime > 100) { /* sv lowclamp */ svs.realtime = sv.time - 100; }
    return;
}
SV_RunGameFrame();
```

## SV_RunGameFrame — server highclamp

`server/sv_main.c:732-746`

```c
sv.framenum++;
sv.time = sv.framenum * 100;
ge->RunFrame();
if (sv.time < svs.realtime) {
    Com_Printf("sv highclamp\n");
    svs.realtime = sv.time;
}
```

**Settle insight:** overshoot at tick fire is `svs.realtime - sv.time` before
the clamp. Buggy settle inflates this by `(elapsed - untilAfterMsec)`.

## Client high clamp — what players see

`client/cl_ents.c:1443-1448`

```c
if (cl.time > cl.frame.servertime) {
    Com_Printf("high clamp %i\n", cl.time - cl.frame.servertime);
    cl.time = cl.frame.servertime;
    cl.lerpfrac = 1.0;
}
```

**Settle insight:** `N` in `high clamp N` is how far the client clock ran
ahead of the latest snapshot's `servertime`. Irregular snapshot wall spacing
(>100 ms between ticks) produces `N = gap - 100`, typically 5–7 when settle
overshoots or phase-locks badly against sofplus drain timing.

## Command buffer — 8 KB limit (same in SoF)

`qcommon/cmd.c:68-69`

```c
sizebuf_t cmd_text;
byte cmd_text_buf[8192];
```
