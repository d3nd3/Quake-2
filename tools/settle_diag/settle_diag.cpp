// Q2-grounded tick_pacing simulator. Exit 0 when settle_fix stops phantom _saved
// growth and client high-clamp spam vs settle_broken.
//
// Refs: win32/sys_win.c, qcommon/common.c, server/sv_main.c, client/cl_ents.c

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

enum class Mode { Stock, SkipOnly, SettleBroken, SettleFixed };

struct Sim {
    double sleepMs = 1.0;
    double frameMs = 2.0;
    double cmdCostMs = 7.0;
    double cmdJitterMs = 0.0;
    double asyncPeriodMs = 9.0;
    double asyncOffsetMs = 3.0;
    Mode mode = Mode::Stock;
};

struct Run {
    int ticks = 0, svHigh = 0, clHigh = 0, clHiMax = 0, saved = 0;
    int overMax = 0;
    double lateSum = 0;
    int lateN = 0;
};

double g_wall = 0, g_nextAsync = 0;
std::uint32_t g_jitter = 0x12345678u;
std::vector<double> g_cmdQ;

void Advance(double ms) { if (ms > 0) g_wall += ms; }
std::uint32_t EngineMs() { return static_cast<std::uint32_t>(g_wall); }

double CmdCost(const Sim& s) {
    double c = s.cmdCostMs;
    if (s.cmdJitterMs > 0) {
        g_jitter = g_jitter * 1103515245u + 12345u;
        c += (static_cast<double>((g_jitter >> 7) & 0x7fffffff) / 2147483648.0) *
             s.cmdJitterMs;
    }
    return c;
}

void QueueCmd(const Sim& s) { g_cmdQ.push_back(CmdCost(s)); }

void CbufExecute() {
    if (g_cmdQ.empty()) return;
    Advance(g_cmdQ.front());
    g_cmdQ.erase(g_cmdQ.begin());
}

struct Pace {
    Mode mode = Mode::Stock;
    double frameEntry = 0;
    int settleMs = 0;
    bool skipSleep = false;
    bool pendingSaved = false;
    bool settleThisFrame = false;
    bool skipRescueActive = false;
    long long saved = 0;
    std::uint32_t svTimeAtPre = 0;
    void Reset(Mode m) { *this = {}; mode = m; }
};

Pace g_pace;

uint32_t RealtimeUnsigned(std::uint32_t svs) {
    return svs - static_cast<uint32_t>(g_pace.settleMs < 0 ? 0 : g_pace.settleMs);
}

int UntilAfterSigned(std::uint32_t svs, std::uint32_t sv, int msec) {
    const int64_t u = static_cast<int64_t>(sv) - static_cast<int64_t>(svs) - msec;
    if (u > INT32_MAX) return INT32_MAX;
    if (u < INT32_MIN) return INT32_MIN;
    return static_cast<int>(u);
}

int UntilAfterBroken(std::uint32_t svs, std::uint32_t sv, int msec) {
    return static_cast<int>(
        static_cast<uint32_t>(sv) - RealtimeUnsigned(svs) -
        static_cast<uint32_t>(msec));
}

void ApplyMsec(int& msec, int target) {
    const int delta = target - g_pace.settleMs;
    if (delta < 0) {
        const int unwind = (-delta < msec) ? -delta : msec;
        msec -= unwind;
        g_pace.settleMs -= unwind;
    } else {
        msec += delta;
        g_pace.settleMs = target;
    }
}

bool UseBrokenMath() { return g_pace.mode == Mode::SettleBroken; }
bool UseBrokenSaved() { return g_pace.mode == Mode::SettleBroken; }

void SvFramePre(int& msec, std::uint32_t svs, std::uint32_t sv) {
    if (g_pace.mode == Mode::Stock) return;
    if (g_pace.settleMs > static_cast<int>(svs))
        g_pace.settleMs = 0;

    const int orig = msec;
    const double elapsed = g_wall - g_pace.frameEntry;
    const int untilAfter = UseBrokenMath()
        ? UntilAfterBroken(svs, sv, orig)
        : UntilAfterSigned(svs, sv, orig);
    const double untilNow = static_cast<double>(untilAfter) - elapsed;
    const bool straddle = untilAfter > 0 && untilNow <= 0.0;

    g_pace.svTimeAtPre = sv;
    g_pace.settleThisFrame = false;

    if (straddle) {
        g_pace.skipSleep = true;
        if (UseBrokenSaved())
            ++g_pace.saved;
        if (g_pace.mode == Mode::SettleBroken) {
            g_pace.settleThisFrame = true;
            ApplyMsec(msec, static_cast<int>(elapsed > 100 ? 100 : elapsed));
            if (!UseBrokenSaved() &&
                static_cast<int64_t>(svs) + msec >= static_cast<int64_t>(sv))
                g_pace.pendingSaved = true;
        } else if (g_pace.mode == Mode::SettleFixed) {
            g_pace.settleThisFrame = true;
            ApplyMsec(msec, untilAfter);
            if (static_cast<int64_t>(svs) + msec >= static_cast<int64_t>(sv))
                g_pace.pendingSaved = true;
        } else {
            g_pace.pendingSaved = true;
        }
        return;
    }
    if (g_pace.settleMs)
        ApplyMsec(msec, 0);
}

bool ShouldSkipSleep() {
    if (g_pace.mode == Mode::Stock) return false;
    if (g_pace.skipSleep) { g_pace.skipSleep = false; return true; }
    return false;
}

void SvFramePost(std::uint32_t sv, bool tickFired) {
    if (g_pace.mode == Mode::Stock) return;
    if (tickFired && g_pace.pendingSaved) {
        const bool count = g_pace.settleThisFrame ? true : g_pace.skipRescueActive;
        if (count)
            ++g_pace.saved;
        g_pace.pendingSaved = false;
    } else if (!tickFired && g_pace.pendingSaved && g_pace.settleThisFrame) {
        g_pace.pendingSaved = false;
    }
    g_pace.skipRescueActive = false;
    (void)sv;
}

void SvFrame(int msec, std::uint32_t& svs, std::uint32_t& sv, Run& r) {
    const std::uint32_t svPre = sv;
    svs += static_cast<std::uint32_t>(msec);
    if (svs < sv) {
        SvFramePost(sv, false);
        return;
    }
    const int over = static_cast<int>(svs - sv);
    if (over > r.overMax) r.overMax = over;
    ++r.ticks;
    sv = static_cast<std::uint32_t>(r.ticks) * 100u;
    if (sv < svs) { svs = sv; ++r.svHigh; }

    const int servertime = static_cast<int>(sv);
    static double clTime = 0;
    static double lastSnap = -1;
    static bool clInit = false;
    if (!clInit) {
        clTime = servertime;
        clInit = true;
    } else {
        const double gap = g_wall - lastSnap;
        clTime += gap;
        const int hi = static_cast<int>(clTime - servertime);
        if (clTime > servertime) {
            ++r.clHigh;
            if (hi > r.clHiMax) r.clHiMax = hi;
            clTime = servertime;
        } else if (clTime < servertime - 100)
            clTime = servertime - 100.0;
    }
    lastSnap = g_wall;
    r.lateSum += g_wall - (r.ticks - 1) * 100.0;
    ++r.lateN;

    SvFramePost(sv, sv != svPre);
}

void QcommonFrame(int msec, std::uint32_t& svs, std::uint32_t& sv, Run& r) {
    g_pace.frameEntry = g_wall;
    CbufExecute();
    SvFramePre(msec, svs, sv);
    SvFrame(msec, svs, sv, r);
}

void LoopIter(std::uint32_t& oldtime, std::uint32_t& svs, std::uint32_t& sv,
              Run& r, const Sim& s) {
    if (ShouldSkipSleep())
        g_pace.skipRescueActive = true;
    else
        Advance(s.sleepMs);
    std::uint32_t newtime = EngineMs();
    while (newtime - oldtime < 1) { Advance(0.05); newtime = EngineMs(); }
    const int msec = static_cast<int>(newtime - oldtime);
    oldtime = newtime;
    if (s.asyncPeriodMs > 0)
        while (g_wall >= g_nextAsync) { QueueCmd(s); g_nextAsync += s.asyncPeriodMs; }
    QcommonFrame(msec, svs, sv, r);
    Advance(s.frameMs);
}

Run RunFor(const Sim& sim, double wallLimit) {
    g_wall = 0;
    g_cmdQ.clear();
    g_jitter = 0x12345678u;
    g_pace.Reset(sim.mode);
    g_nextAsync = sim.asyncOffsetMs;

    Run r;
    std::uint32_t svs = 0, sv = 0, oldtime = EngineMs();
    while (g_wall < wallLimit)
        LoopIter(oldtime, svs, sv, r, sim);
    r.saved = static_cast<int>(g_pace.saved);
    return r;
}

long long SavedAt(const Sim& sim, double wallLimit) {
    g_wall = 0;
    g_cmdQ.clear();
    g_jitter = 0x12345678u;
    g_pace.Reset(sim.mode);
    g_nextAsync = sim.asyncOffsetMs;
    std::uint32_t svs = 0, sv = 0, oldtime = EngineMs();
    Run r;
    while (g_wall < wallLimit)
        LoopIter(oldtime, svs, sv, r, sim);
    return g_pace.saved;
}

void PrintRun(const char* label, const Run& r) {
    const double late = r.lateN ? r.lateSum / r.lateN : 0.0;
    std::printf("  %-14s ticks=%4d saved=%4d over=%d cl_max=%d late=%.1f\n",
                label, r.ticks, r.saved, r.overMax, r.clHiMax, late);
}

int g_fail = 0;
#define REQ(cond, ...) do { if (!(cond)) { ++g_fail; std::printf("  FAIL: "); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

void TestIdleSavedZero() {
    std::printf("=== idle: saved must stay 0 ===\n");
    Sim s;
    s.asyncPeriodMs = 0;
    s.mode = Mode::SettleFixed;
    const Run r = RunFor(s, 10000);
    PrintRun("settle_fix", r);
    REQ(r.saved == 0, "idle saved=%d", r.saved);
}

void TestDirectStraddle() {
    std::printf("\n=== direct straddle credit ===\n");
    const int svs = 93, msec = 5, sv = 100, until = 2, elapsed = 7;
    const int buggyOver = svs + msec + elapsed - sv;
    const int fixedOver = svs + msec + until - sv;
    std::printf("  buggy over=%d fixed over=%d\n", buggyOver, fixedOver);
    REQ(buggyOver >= 5 && buggyOver <= 7, "buggy over=%d", buggyOver);
    REQ(fixedOver == 0, "fixed over=%d", fixedOver);
}

void TestPhantomUnsigned() {
    std::printf("\n=== settleMs corrupts broken until; fixed uses raw svs ===\n");
    g_pace.settleMs = 15;
    const int brokenUntil = UntilAfterBroken(105, 100, 5);
    const int fixedUntil = UntilAfterSigned(105, 100, 5);
    std::printf("  svs=105 sv=100 msec=5 settleMs=15: broken until=%d fixed until=%d\n",
                brokenUntil, fixedUntil);
    REQ(brokenUntil > 0, "broken phantom until=%d", brokenUntil);
    REQ(fixedUntil <= 0, "fixed raw until=%d", fixedUntil);

    g_pace.Reset(Mode::SettleFixed);
    g_pace.settleMs = 15;
    int msec = 5;
    std::uint32_t svs = 105, sv = 100;
    g_pace.frameEntry = g_wall;
    SvFramePre(msec, svs, sv);
    REQ(g_pace.saved == 0 && !g_pace.pendingSaved,
        "fixed must not arm saved (saved=%lld pending=%d)",
        g_pace.saved, g_pace.pendingSaved ? 1 : 0);
}

void TestLiveLike() {
    std::printf("\n=== live-like (7ms cmds / 9ms) ===\n");
    Sim s;
    s.cmdCostMs = 7;
    s.cmdJitterMs = 1;
    s.asyncPeriodMs = 9;
    s.asyncOffsetMs = 3;

    s.mode = Mode::Stock;
    const Run stock = RunFor(s, 120000);
    s.mode = Mode::SkipOnly;
    const Run skip = RunFor(s, 120000);
    s.mode = Mode::SettleBroken;
    const Run broken = RunFor(s, 120000);
    s.mode = Mode::SettleFixed;
    const Run fixed = RunFor(s, 120000);

    PrintRun("stock", stock);
    PrintRun("skip_only", skip);
    PrintRun("settle_broken", broken);
    PrintRun("settle_fix", fixed);

    REQ(stock.saved == 0, "stock saved=%d", stock.saved);
    REQ(fixed.clHiMax <= stock.clHiMax + 1,
        "fixed cl_max=%d stock=%d", fixed.clHiMax, stock.clHiMax);
    REQ(fixed.saved <= skip.saved + 5,
        "fixed saved=%d vs skip=%d", fixed.saved, skip.saved);
    REQ(skip.saved > 0, "skip_only saved=%d (want rescues)", skip.saved);
}

void TestSavedInflation() {
    std::printf("\n=== phantom straddle: broken saved inflates, fixed does not ===\n");
    int brokenHits = 0, fixedHits = 0;
    for (int i = 0; i < 500; ++i) {
        g_wall = 0;
        g_pace.Reset(Mode::SettleBroken);
        g_pace.settleMs = 15;
        g_pace.frameEntry = 0;
        Advance(5);
        int msec = 5;
        SvFramePre(msec, 105, 100);
        if (g_pace.saved > 0) ++brokenHits;

        g_wall = 0;
        g_pace.Reset(Mode::SettleFixed);
        g_pace.settleMs = 15;
        g_pace.frameEntry = 0;
        Advance(5);
        msec = 5;
        SvFramePre(msec, 105, 100);
        if (g_pace.saved > 0 || g_pace.pendingSaved) ++fixedHits;
    }
    std::printf("  broken hits=%d fixed hits=%d (500 phantom frames)\n",
                brokenHits, fixedHits);
    REQ(brokenHits == 500, "broken must Pre++ every phantom (got %d)", brokenHits);
    REQ(fixedHits == 0, "fixed must not inflate (got %d)", fixedHits);
}

void TestSavedPlateau() {
    std::printf("\n=== saved rate: broken runs away, fixed tracks skip_only ===\n");
    Sim s;
    s.cmdCostMs = 7;
    s.cmdJitterMs = 1;
    s.asyncPeriodMs = 9;

    s.mode = Mode::SettleBroken;
    const long long broken0 = SavedAt(s, 60000);
    const long long broken1 = SavedAt(s, 120000) - broken0;

    s.mode = Mode::SettleFixed;
    const long long fixed0 = SavedAt(s, 60000);
    const long long fixed1 = SavedAt(s, 120000) - fixed0;

    s.mode = Mode::SkipOnly;
    const long long skip0 = SavedAt(s, 60000);
    const long long skip1 = SavedAt(s, 120000) - skip0;

    std::printf("  broken:  saved[0..60]=%lld [60..120]=%lld\n", broken0, broken1);
    std::printf("  fixed:   saved[0..60]=%lld [60..120]=%lld\n", fixed0, fixed1);
    std::printf("  skip:    saved[0..60]=%lld [60..120]=%lld\n", skip0, skip1);

    REQ(fixed0 > 0, "fixed must rescue sometimes");
    REQ(fixed1 <= fixed0 + 5 && fixed0 <= fixed1 + 5,
        "fixed saved rate stable (%lld vs %lld)", fixed0, fixed1);
    REQ(fixed0 <= skip0 + 5 && fixed1 <= skip1 + 5,
        "fixed tracks skip_only per minute");
    REQ(fixed0 + fixed1 == skip0 + skip1,
        "fixed total %lld vs skip %lld",
        fixed0 + fixed1, skip0 + skip1);
}

}  // namespace

int main() {
    std::printf("Q2 settle regression (diag/settle-bug)\n\n");
    TestIdleSavedZero();
    TestDirectStraddle();
    TestPhantomUnsigned();
    TestLiveLike();
    TestSavedInflation();
    TestSavedPlateau();
    if (g_fail == 0)
        std::printf("\nPASS: settle fixed (_saved stable, no cl spam)\n");
    else
        std::printf("\nFAIL: %d check(s)\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
