/*
 * tickpace.c — settle fix ported from sof_buddy tick_pacing for Q2 dedicated tests.
 */
#include "server.h"
#include "../qcommon/tickpace.h"
#include <limits.h>
#include <stdio.h>
#include <unistd.h>

#define LATE_RING 20

static cvar_t *tickpace, *tickpace_settle, *tickpace_broken, *tickpace_saved;
static cvar_t *tickpace_late, *tickpace_winloop;
static cvar_t *tickpace_autotest, *tickpace_autotest_secs;
static cvar_t *tickpace_drain_ms, *tickpace_drain_period;

static struct {
	int frame_entry;
	int qcf_msec;
	qboolean in_frame;
	int settle_ms;
	qboolean skip_sleep;
	qboolean pending_saved;
	qboolean straddle;
	qboolean skip_rescue;
	qboolean measuring;
	unsigned sv_time_pre;
	double pending_late;
	double rescue_late;
	double late_ring[LATE_RING];
	int late_n, late_head;
	long long saved;
	int straddle_count;
	int tick_count;
	int autotest_start;
	qboolean cmd_this_tick;
} g;

static int MsUntilSigned(int msec)
{
	const long long u = (long long)sv.time - (long long)svs.realtime - msec;
	if (u > INT_MAX) return INT_MAX;
	if (u < INT_MIN) return INT_MIN;
	return (int)u;
}

static int MsUntilBroken(int msec)
{
	unsigned svs_u = svs.realtime;
	unsigned settle_u = g.settle_ms < 0 ? 0u : (unsigned)g.settle_ms;
	unsigned rt = svs_u - settle_u;
	return (int)((unsigned)sv.time - rt - (unsigned)msec);
}

static void ApplyMsec(int *msec, int target)
{
	const int delta = target - g.settle_ms;
	if (delta < 0) {
		const int unwind = (-delta < *msec) ? -delta : *msec;
		*msec -= unwind;
		g.settle_ms -= unwind;
	} else {
		*msec += delta;
		g.settle_ms = target;
	}
}

static void PushLate(double ms)
{
	g.late_ring[g.late_head] = ms;
	g.late_head = (g.late_head + 1) % LATE_RING;
	if (g.late_n < LATE_RING)
		g.late_n++;
}

static float LateAvg(void)
{
	double sum = 0;
	int i;
	if (!g.late_n)
		return 0.f;
	for (i = 0; i < g.late_n; i++)
		sum += g.late_ring[i];
	return (float)(sum / g.late_n);
}

static qboolean Enabled(void)
{
	return tickpace && tickpace->value;
}

static qboolean SettleOn(void)
{
	return tickpace_settle && tickpace_settle->value;
}

static qboolean Broken(void)
{
	return tickpace_broken && tickpace_broken->value;
}

void TickPace_Init(void)
{
	tickpace = Cvar_Get("_tickpace", "0", 0);
	tickpace_settle = Cvar_Get("_tickpace_settle", "1", 0);
	tickpace_broken = Cvar_Get("_tickpace_broken", "0", 0);
	tickpace_saved = Cvar_Get("_tickpace_saved", "0", 0);
	tickpace_late = Cvar_Get("_tickpace_late_avg", "0", 0);
	tickpace_winloop = Cvar_Get("_tickpace_winloop", "0", 0);
	tickpace_autotest = Cvar_Get("_tickpace_autotest", "0", 0);
	tickpace_autotest_secs = Cvar_Get("_tickpace_autotest_secs", "60", 0);
	tickpace_drain_ms = Cvar_Get("_tickpace_drain_ms", "7", 0);
	tickpace_drain_period = Cvar_Get("_tickpace_drain_zone", "8", 0);
}

int TickPace_WinLoop(void)
{
	return tickpace_winloop && tickpace_winloop->value;
}

int TickPace_ConsumeSkipNextSleep(void)
{
	if (!Enabled())
		return 0;
	if (g.skip_sleep) {
		g.skip_sleep = false;
		g.skip_rescue = true;
		return 1;
	}
	return 0;
}

void TickPace_QcommonFrame(int msec)
{
	g.frame_entry = Sys_Milliseconds();
	g.qcf_msec = msec;
	g.in_frame = true;
}

void TickPace_AutotestBeforeCbuf(void)
{
	int cost, until, zone;
	if (!tickpace_autotest || !tickpace_autotest->value)
		return;
	if (!svs.initialized || sv.state != ss_game)
		return;
	if (g.cmd_this_tick)
		return;
	/* Heavy cbuf work only when a real cmd would land near the boundary. */
	zone = (int)tickpace_drain_period->value;
	if (zone <= 0)
		zone = 8;
	until = MsUntilSigned(g.qcf_msec);
	if (until < 1 || until > zone)
		return;
	cost = (int)tickpace_drain_ms->value;
	if (cost > 0)
		usleep((useconds_t)cost * 1000);
	g.cmd_this_tick = true;
}

void TickPace_SvFramePre(int *msec)
{
	const qboolean from_qcf = g.in_frame;
	g.in_frame = false;
	g.measuring = false;

	if (!Enabled() || !svs.initialized || sv.state != ss_game) {
		g.skip_sleep = false;
		if (g.settle_ms)
			ApplyMsec(msec, 0);
		return;
	}

	if (g.settle_ms > svs.realtime)
		g.settle_ms = 0;

	if (!from_qcf) {
		if (g.settle_ms)
			ApplyMsec(msec, 0);
		return;
	}

	{
		const int orig = *msec;
		const int elapsed = Sys_Milliseconds() - g.frame_entry;
		const int until = Broken() ? MsUntilBroken(orig) : MsUntilSigned(orig);
		const double until_now = (double)until - elapsed;
		const qboolean straddle = until > 0 && until_now <= 0.0;

		g.straddle = false;
		g.sv_time_pre = sv.time;

		if (straddle) {
			g.straddle = true;
			g.straddle_count++;
			g.pending_late = until_now <= 0.0 ? -until_now : 0.0;
			g.rescue_late = g.pending_late;
			g.skip_sleep = true;
			g.measuring = true;

			if (Broken() && SettleOn())
				g.saved++;
			else if (SettleOn()) {
				int target = Broken() ? elapsed : until;
				if (target > 100)
					target = 100;
				ApplyMsec(msec, target);
				if ((long long)svs.realtime + *msec >= (long long)sv.time)
					g.pending_saved = true;
			} else
				g.pending_saved = true;
			return;
		}
	}

	if (g.settle_ms)
		ApplyMsec(msec, 0);
}

void TickPace_SvFramePost(int msec)
{
	const qboolean ticked = sv.time != g.sv_time_pre;

	if (!Enabled())
		return;

	if (ticked) {
		g.tick_count++;
		if (tickpace_autotest && tickpace_autotest->value)
			g.cmd_this_tick = false;
	}

	if (g.measuring) {
		g.measuring = false;
		if (ticked) {
			if (g.pending_saved) {
				const qboolean count = SettleOn() ? g.straddle : g.skip_rescue;
				if (count && g.rescue_late > 0.0)
					g.saved++;
				g.pending_saved = false;
				g.rescue_late = 0.0;
			}
			PushLate(g.pending_late);
		} else if (g.pending_saved && SettleOn() && g.straddle)
			g.pending_saved = false;
	} else if (g.pending_saved && (ticked || SettleOn()))
		g.pending_saved = false;

	g.skip_rescue = false;
	Cvar_SetValue("_tickpace_saved", (float)g.saved);
	Cvar_SetValue("_tickpace_late_avg", LateAvg());
}

void TickPace_AutotestCheck(void)
{
	FILE *f;
	int elapsed, limit;
	if (!tickpace_autotest || !tickpace_autotest->value)
		return;
	if (!svs.initialized || sv.state != ss_game)
		return;
	if (!g.autotest_start)
		g.autotest_start = Sys_Milliseconds();
	elapsed = Sys_Milliseconds() - g.autotest_start;
	limit = (int)(tickpace_autotest_secs->value * 1000.0f);
	if (limit <= 0)
		limit = 60000;
	if (elapsed < limit)
		return;

	Com_Printf("TICKPACE_AUTOTEST done: saved=%lld ticks=%d straddles=%d late=%.2f broken=%d settle=%d\n",
		g.saved, g.tick_count, g.straddle_count, (double)LateAvg(),
		Broken() ? 1 : 0, SettleOn() ? 1 : 0);

	f = fopen("tickpace_autotest.result", "w");
	if (f) {
		fprintf(f, "saved=%lld\nticks=%d\nstraddles=%d\nlate=%.3f\n",
			g.saved, g.tick_count, g.straddle_count, (double)LateAvg());
		fclose(f);
	}
	Cbuf_AddText("quit\n");
}
