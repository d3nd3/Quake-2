// Deep _saved audit against Q2 loop model. Run via saved_audit.sh or:
//   g++ -std=gnu++17 -O2 -o saved_audit saved_audit.cpp && ./saved_audit
//
// Tracks every straddle / saved / tick and flags accounting bugs.

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

enum class SavedPolicy { PreOnStraddle, PostOnTick };
enum class CreditPolicy { None, UntilAfter, Elapsed };
enum class UntilPolicy { RawSigned, UnsignedSettle };

struct Sim {
    double sleepMs = 1.0;
    double frameMs = 2.0;
    double cmdCostMs = 7.0;
    double cmdJitterMs = 0.0;
    double asyncPeriodMs = 9.0;
    double asyncOffsetMs = 3.0;
    SavedPolicy savedPol = SavedPolicy::PostOnTick;
    CreditPolicy credit = CreditPolicy::UntilAfter;
    UntilPolicy untilPol = UntilPolicy::RawSigned;
};

struct Audit {
    long long ticks = 0, straddles = 0, saved = 0;
    long long savedNoStraddle = 0;      // tick fired with pending but no straddle this frame
    long long savedNoPending = 0;       // Pre++ path without pending semantics
    long long straddleNoTick = 0;       // straddle, no tick same frame
    long long straddleNoTickEver = 0;   // straddle then pending cleared without tick next frame
    long long orphanPending = 0;        // pending at end of run
    long long settleNoTick = 0;         // settle credited, no tick same frame
    int overMax = 0, clHiMax = 0;
    double savedPerMin = 0;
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
    Sim sim;
    double frameEntry = 0;
    int settleMs = 0;
    bool skipSleep = false;
    bool pendingSaved = false;
    bool straddleThisFrame = false;
    bool settleThisFrame = false;
    bool skipRescueActive = false;
    double rescueLateMs = 0.0;
    long long saved = 0;
    std::uint32_t svTimeAtPre = 0;
    int frameIdx = 0;
};

Pace g_p;

int UntilAfter(std::uint32_t svs, std::uint32_t sv, int msec) {
    if (g_p.sim.untilPol == UntilPolicy::RawSigned) {
        const int64_t u = static_cast<int64_t>(sv) - static_cast<int64_t>(svs) - msec;
        if (u > INT32_MAX) return INT32_MAX;
        if (u < INT32_MIN) return INT32_MIN;
        return static_cast<int>(u);
    }
    const uint32_t rt = svs - static_cast<uint32_t>(g_p.settleMs < 0 ? 0 : g_p.settleMs);
    return static_cast<int>(
        static_cast<uint32_t>(sv) - rt - static_cast<uint32_t>(msec));
}

void ApplyMsec(int& msec, int target) {
    const int delta = target - g_p.settleMs;
    if (delta < 0) {
        const int unwind = (-delta < msec) ? -delta : msec;
        msec -= unwind;
        g_p.settleMs -= unwind;
    } else {
        msec += delta;
        g_p.settleMs = target;
    }
}

void SvFramePre(int& msec, std::uint32_t svs, std::uint32_t sv, Audit& a) {
    g_p.straddleThisFrame = false;
    g_p.settleThisFrame = false;
    if (g_p.settleMs > static_cast<int>(svs))
        g_p.settleMs = 0;

    const int orig = msec;
    const double elapsed = g_wall - g_p.frameEntry;
    const int untilAfter = UntilAfter(svs, sv, orig);
    const double untilNow = static_cast<double>(untilAfter) - elapsed;
    const bool straddle = untilAfter > 0 && untilNow <= 0.0;

    g_p.svTimeAtPre = sv;

    if (straddle) {
        ++a.straddles;
        g_p.straddleThisFrame = true;
        g_p.rescueLateMs = untilNow <= 0.0 ? -untilNow : 0.0;
        g_p.skipSleep = true;
        if (g_p.sim.savedPol == SavedPolicy::PreOnStraddle)
            ++g_p.saved;

        if (g_p.sim.credit == CreditPolicy::Elapsed) {
            g_p.settleThisFrame = true;
            ApplyMsec(msec, static_cast<int>(elapsed > 100 ? 100 : elapsed));
            if (g_p.sim.savedPol == SavedPolicy::PostOnTick &&
                static_cast<int64_t>(svs) + msec >= static_cast<int64_t>(sv))
                g_p.pendingSaved = true;
        } else if (g_p.sim.credit == CreditPolicy::UntilAfter) {
            g_p.settleThisFrame = true;
            ApplyMsec(msec, untilAfter);
            if (g_p.sim.savedPol == SavedPolicy::PostOnTick &&
                static_cast<int64_t>(svs) + msec >= static_cast<int64_t>(sv))
                g_p.pendingSaved = true;
        } else if (g_p.sim.savedPol == SavedPolicy::PostOnTick) {
            g_p.pendingSaved = true;
        }
        return;
    }
    if (g_p.settleMs)
        ApplyMsec(msec, 0);
}

bool ShouldSkipSleep() {
    if (g_p.skipSleep) { g_p.skipSleep = false; return true; }
    return false;
}

void SvFramePost(std::uint32_t sv, bool tickFired, Audit& a) {
    if (tickFired) {
        if (g_p.sim.savedPol == SavedPolicy::PostOnTick && g_p.pendingSaved) {
            const bool count = g_p.settleThisFrame ? g_p.straddleThisFrame
                                                   : g_p.skipRescueActive;
            if (count && g_p.rescueLateMs > 0.0) {
                ++g_p.saved;
                if (!g_p.straddleThisFrame)
                    ++a.savedNoStraddle;
            }
            g_p.pendingSaved = false;
            g_p.rescueLateMs = 0.0;
        }
    } else if (g_p.straddleThisFrame) {
        ++a.straddleNoTick;
        if (g_p.settleThisFrame)
            ++a.settleNoTick;
        if (g_p.settleThisFrame)
            g_p.pendingSaved = false;
    }
    g_p.skipRescueActive = false;
    (void)sv;
}

void SvFrame(int msec, std::uint32_t& svs, std::uint32_t& sv, Audit& a) {
    const std::uint32_t svPre = sv;
    svs += static_cast<std::uint32_t>(msec);
    if (svs < sv) {
        SvFramePost(sv, false, a);
        return;
    }
    const int over = static_cast<int>(svs - sv);
    if (over > a.overMax) a.overMax = over;
    ++a.ticks;

    sv = static_cast<std::uint32_t>(a.ticks) * 100u;
    if (sv < svs) { svs = sv; }

    static double clTime = 0, lastSnap = -1;
    static bool clInit = false;
    if (!clInit) {
        clTime = sv;
        clInit = true;
    } else {
        clTime += g_wall - lastSnap;
        const int hi = static_cast<int>(clTime - sv);
        if (clTime > static_cast<double>(sv)) {
            if (hi > a.clHiMax) a.clHiMax = hi;
            clTime = sv;
        } else if (clTime < static_cast<double>(sv) - 100)
            clTime = static_cast<double>(sv) - 100.0;
    }
    lastSnap = g_wall;

    SvFramePost(sv, sv != svPre, a);
}

void QcommonFrame(int msec, std::uint32_t& svs, std::uint32_t& sv, Audit& a) {
    g_p.frameEntry = g_wall;
    CbufExecute();
    SvFramePre(msec, svs, sv, a);
    SvFrame(msec, svs, sv, a);
    ++g_p.frameIdx;
}

void LoopIter(std::uint32_t& oldtime, std::uint32_t& svs, std::uint32_t& sv,
              Audit& a) {
    if (ShouldSkipSleep())
        g_p.skipRescueActive = true;
    else
        Advance(g_p.sim.sleepMs);
    std::uint32_t newtime = EngineMs();
    while (newtime - oldtime < 1) { Advance(0.05); newtime = EngineMs(); }
    const int msec = static_cast<int>(newtime - oldtime);
    oldtime = newtime;
    if (g_p.sim.asyncPeriodMs > 0)
        while (g_wall >= g_nextAsync) {
            QueueCmd(g_p.sim);
            g_nextAsync += g_p.sim.asyncPeriodMs;
        }
    QcommonFrame(msec, svs, sv, a);
    Advance(g_p.sim.frameMs);
}

Audit RunSim(const Sim& sim, double wallLimit, bool resetClient = true) {
    g_wall = 0;
    g_cmdQ.clear();
    g_jitter = 0x12345678u;
    g_p = Pace{};
    g_p.sim = sim;
    g_nextAsync = sim.asyncOffsetMs;

    if (resetClient) {
        static double clTime = 0, lastSnap = -1;
        static bool clInit = false;
        clTime = 0; lastSnap = -1; clInit = false;
    }

    Audit a;
    std::uint32_t svs = 0, sv = 0, oldtime = EngineMs();
    while (g_wall < wallLimit)
        LoopIter(oldtime, svs, sv, a);

    a.saved = g_p.saved;
    if (g_p.pendingSaved)
        a.orphanPending = 1;
    a.savedPerMin = wallLimit > 0 ? a.saved * 60000.0 / wallLimit : 0;
    return a;
}

void PrintAudit(const char* label, const Audit& a) {
    std::printf("  %-22s ticks=%4lld saved=%4lld str=%4lld"
                " sNT=%4lld settleNT=%3lld orphan=%lld over=%d cl=%d rate=%.1f/m\n",
                label,
                static_cast<long long>(a.ticks),
                static_cast<long long>(a.saved),
                static_cast<long long>(a.straddles),
                static_cast<long long>(a.straddleNoTick),
                static_cast<long long>(a.settleNoTick),
                static_cast<long long>(a.orphanPending),
                a.overMax, a.clHiMax, a.savedPerMin);
}

int g_fail = 0;
#define REQ(cond, ...) do { if (!(cond)) { ++g_fail; std::printf("  FAIL: "); \
    std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

Sim LiveLike() {
    Sim s;
    s.cmdCostMs = 7;
    s.cmdJitterMs = 1;
    s.asyncPeriodMs = 9;
    s.asyncOffsetMs = 3;
    return s;
}

void TestAccountingIdentity() {
    std::printf("=== saved must not exceed straddles (PostOnTick policy) ===\n");
    const double t = 120000;
    Sim s = LiveLike();
    s.savedPol = SavedPolicy::PostOnTick;
    s.credit = CreditPolicy::UntilAfter;
    s.untilPol = UntilPolicy::RawSigned;
    const Audit fixed = RunSim(s, t);

    s.savedPol = SavedPolicy::PreOnStraddle;
    s.credit = CreditPolicy::Elapsed;
    s.untilPol = UntilPolicy::UnsignedSettle;
    const Audit broken = RunSim(s, t);

    PrintAudit("fixed_post_on_tick", fixed);
    PrintAudit("broken_pre_on_straddle", broken);

    REQ(fixed.saved <= fixed.straddles,
        "fixed saved %lld > straddles %lld",
        static_cast<long long>(fixed.saved),
        static_cast<long long>(fixed.straddles));
    REQ(fixed.settleNoTick == 0,
        "fixed settle without same-frame tick: %lld (want 0)",
        static_cast<long long>(fixed.settleNoTick));
    REQ(fixed.saved == fixed.ticks || fixed.saved <= fixed.ticks,
        "fixed saved %lld vs ticks %lld — saved outpacing ticks?",
        static_cast<long long>(fixed.saved),
        static_cast<long long>(fixed.ticks));
}

void TestIdleFlat() {
    std::printf("\n=== idle: saved flat for 10 min ===\n");
    Sim s;
    s.asyncPeriodMs = 0;
    s.savedPol = SavedPolicy::PostOnTick;
    const Audit a = RunSim(s, 600000);
    PrintAudit("idle_fixed", a);
    REQ(a.saved == 0, "idle saved=%lld", static_cast<long long>(a.saved));
}

void TestSkipOnlyVsSettleSaved() {
    std::printf("\n=== skip-only vs settle: saved accounting ===\n");
    const double t = 120000;
    Sim base = LiveLike();

    Sim skip = base;
    skip.credit = CreditPolicy::None;
    skip.savedPol = SavedPolicy::PostOnTick;
    const Audit aSkip = RunSim(skip, t);

    Sim settle = base;
    settle.credit = CreditPolicy::UntilAfter;
    settle.savedPol = SavedPolicy::PostOnTick;
    const Audit aSettle = RunSim(settle, t);

    Sim broken = base;
    broken.credit = CreditPolicy::Elapsed;
    broken.savedPol = SavedPolicy::PreOnStraddle;
    broken.untilPol = UntilPolicy::UnsignedSettle;
    const Audit aBroken = RunSim(broken, t);

    PrintAudit("skip_only", aSkip);
    PrintAudit("settle_until", aSettle);
    PrintAudit("broken_stack", aBroken);

    REQ(aSettle.saved <= aSkip.saved + 5,
        "settle saved %lld vs skip %lld",
        static_cast<long long>(aSettle.saved),
        static_cast<long long>(aSkip.saved));
    REQ(aSettle.straddleNoTick == 0,
        "settle straddle-no-tick=%lld (untilAfter should tick same frame)",
        static_cast<long long>(aSettle.straddleNoTick));
    REQ(aBroken.saved >= aSettle.saved,
        "broken should save >= fixed (%lld vs %lld)",
        static_cast<long long>(aBroken.saved),
        static_cast<long long>(aSettle.saved));
}

void TestCmdPeriodSweep() {
    std::printf("\n=== cmd period sweep (saved rate must not run away) ===\n");
    int worstFixed = 0, worstBroken = 0;
    double worstRatio = 0;
    for (double period = 5; period <= 40; period += 1.0) {
        Sim s = LiveLike();
        s.asyncPeriodMs = period;
        s.savedPol = SavedPolicy::PostOnTick;
        s.credit = CreditPolicy::UntilAfter;
        const Audit fixed = RunSim(s, 60000);

        s.savedPol = SavedPolicy::PreOnStraddle;
        s.credit = CreditPolicy::Elapsed;
        s.untilPol = UntilPolicy::UnsignedSettle;
        const Audit broken = RunSim(s, 60000);

        if (fixed.saved > worstFixed) worstFixed = static_cast<int>(fixed.saved);
        if (broken.saved > worstBroken) worstBroken = static_cast<int>(broken.saved);
        const double ratio = fixed.straddles > 0
            ? static_cast<double>(fixed.saved) / fixed.straddles : 0;
        if (ratio > worstRatio) worstRatio = ratio;

        if (fixed.saved > fixed.straddles || fixed.settleNoTick > 0) {
            std::printf("  ANOMALY period=%.0f fixed saved=%lld str=%lld settleNT=%lld\n",
                        period,
                        static_cast<long long>(fixed.saved),
                        static_cast<long long>(fixed.straddles),
                        static_cast<long long>(fixed.settleNoTick));
        }
    }
    std::printf("  sweep 60s: worst fixed saved=%d broken=%d max saved/str=%.2f\n",
                worstFixed, worstBroken, worstRatio);
    REQ(worstRatio <= 1.0, "saved/straddle ratio %.2f > 1", worstRatio);
}

void TestStalePending() {
    std::printf("\n=== stale pending: straddle skip-only must save on rescue tick ===\n");
    Sim s;
    s.asyncPeriodMs = 9;
    s.asyncOffsetMs = 3;
    s.cmdCostMs = 7;
    s.credit = CreditPolicy::None;
    s.savedPol = SavedPolicy::PostOnTick;
    const Audit a = RunSim(s, 30000);
    PrintAudit("skip_30s", a);
    REQ(a.saved > 0, "skip should rescue");
    REQ(a.saved <= a.straddles,
        "saved %lld > straddles %lld",
        static_cast<long long>(a.saved),
        static_cast<long long>(a.straddles));
    REQ(a.orphanPending == 0,
        "orphan pending at end (pending stuck without tick?)");
}

void TestPhantomRunaway() {
    std::printf("\n=== phantom straddle runaway (500 frames) ===\n");
    int preHits = 0, postHits = 0, postPending = 0;
    for (int i = 0; i < 500; ++i) {
        g_wall = 0;
        g_p = Pace{};
        g_p.sim.savedPol = SavedPolicy::PreOnStraddle;
        g_p.sim.untilPol = UntilPolicy::UnsignedSettle;
        g_p.settleMs = 15;
        g_p.frameEntry = 0;
        Advance(5);
        int msec = 5;
        Audit a{};
        SvFramePre(msec, 105, 100, a);
        if (g_p.saved > 0) ++preHits;

        g_p = Pace{};
        g_p.sim.savedPol = SavedPolicy::PostOnTick;
        g_p.sim.untilPol = UntilPolicy::RawSigned;
        g_p.settleMs = 15;
        g_p.frameEntry = 0;
        Advance(5);
        msec = 5;
        SvFramePre(msec, 105, 100, a);
        if (g_p.pendingSaved) ++postPending;
        if (g_p.saved > 0) ++postHits;
    }
    std::printf("  pre_on_straddle hits=%d | post_on_tick pending=%d saved=%d\n",
                preHits, postPending, postHits);
    REQ(preHits == 500, "broken pre hits %d", preHits);
    REQ(postPending == 0 && postHits == 0, "fixed pending=%d saved=%d", postPending, postHits);
}

void TestSettleStalePending() {
    std::printf("\n=== settle: stale pending must not credit unrelated tick ===\n");
    g_wall = 0;
    g_p = Pace{};
    g_p.sim.savedPol = SavedPolicy::PostOnTick;
    g_p.sim.credit = CreditPolicy::UntilAfter;
    g_p.sim.untilPol = UntilPolicy::RawSigned;
    g_p.frameEntry = 0;
    Advance(7);
    int msec = 5;
    std::uint32_t svs = 93, sv = 100;
    Audit a{};
    a.ticks = 1;  // sv.time=100, crossing to 200
    SvFramePre(msec, svs, sv, a);
    const bool pendingAfterPre = g_p.pendingSaved;
    SvFrame(msec, svs, sv, a);
    const long long savedAfter = g_p.saved;

    std::printf("  legit: pending=%d saved=%lld sv=%u settleNT=%lld\n",
                pendingAfterPre ? 1 : 0,
                static_cast<long long>(savedAfter), sv,
                static_cast<long long>(a.settleNoTick));
    REQ(pendingAfterPre, "legit straddle must arm pending");
    REQ(savedAfter == 1 && sv == 200, "legit settle tick (saved=%lld sv=%u)",
        static_cast<long long>(savedAfter), sv);
    REQ(a.settleNoTick == 0, "legit settle must tick same frame");

    // Under-credit: straddle but msec still short of sv.time — pending must die.
    g_p = Pace{};
    g_p.sim.savedPol = SavedPolicy::PostOnTick;
    g_p.sim.credit = CreditPolicy::UntilAfter;
    g_p.frameEntry = 0;
    Advance(7);
    msec = 5;
    svs = 93; sv = 100;
    a = Audit{};
    a.ticks = 1;
    SvFramePre(msec, svs, sv, a);
    msec = 6;  // botched: need 7 to reach sv.time
    SvFrame(msec, svs, sv, a);
    REQ(a.settleNoTick == 1, "under-credit should not tick");
    REQ(!g_p.pendingSaved, "under-credit must clear pending");
    SvFrame(10, svs, sv, a);
    REQ(g_p.saved == 0, "later tick must not count stale pending");

    g_p = Pace{};
    g_p.sim.savedPol = SavedPolicy::PostOnTick;
    g_p.sim.credit = CreditPolicy::UntilAfter;
    g_p.settleMs = 15;
    g_p.frameEntry = 0;
    Advance(5);
    msec = 5;
    svs = 105; sv = 100;
    a = Audit{};
    SvFramePre(msec, svs, sv, a);
    REQ(!g_p.pendingSaved, "phantom raw must not arm pending");
    SvFrame(msec, svs, sv, a);
    REQ(g_p.saved == 0, "phantom raw saved=%lld", static_cast<long long>(g_p.saved));

}

void TestContinuousStraddleRate() {
    std::printf("\n=== continuous 10min: per-minute saved/straddle delta ===\n");
    Sim s = LiveLike();
    s.savedPol = SavedPolicy::PostOnTick;
    s.credit = CreditPolicy::UntilAfter;

    g_wall = 0;
    g_cmdQ.clear();
    g_jitter = 0x12345678u;
    g_p = Pace{};
    g_p.sim = s;
    g_nextAsync = s.asyncOffsetMs;
    Audit a;
    std::uint32_t svs = 0, sv = 0, oldtime = EngineMs();

    long long lastSaved = 0, lastStr = 0;
    int badWindows = 0;
    for (int w = 0; w < 10; ++w) {
        const double w0 = g_wall;
        while (g_wall < w0 + 60000)
            LoopIter(oldtime, svs, sv, a);
        const long long dSaved = g_p.saved - lastSaved;
        const long long dStr = a.straddles - lastStr;
        if (w > 0 && (dSaved > dStr + 2))
            ++badWindows;
        std::printf("  win %d: +saved=%3lld +str=%3lld total=%4lld settleNT=%lld\n",
                    w, static_cast<long long>(dSaved), static_cast<long long>(dStr),
                    static_cast<long long>(g_p.saved),
                    static_cast<long long>(a.settleNoTick));
        lastSaved = g_p.saved;
        lastStr = a.straddles;
    }
    REQ(badWindows == 0, "saved delta exceeded straddle delta in %d windows", badWindows);
    REQ(g_p.saved <= a.straddles, "saved %lld > straddles %lld",
        static_cast<long long>(g_p.saved), static_cast<long long>(a.straddles));
}

void TestFuzzSweep() {
    std::printf("\n=== fuzz sweep (cost 4-25, period 5-45, jitter 0-2, 60s) ===\n");
    int scanned = 0, flagged = 0;
    const int before = g_fail;
    for (int cost = 4; cost <= 25; ++cost) {
        for (int period = 5; period <= 45; ++period) {
            for (int jitter = 0; jitter <= 2; ++jitter) {
                Sim s;
                s.cmdCostMs = cost;
                s.cmdJitterMs = jitter;
                s.asyncPeriodMs = period;
                s.savedPol = SavedPolicy::PostOnTick;
                s.credit = CreditPolicy::UntilAfter;
                const Audit a = RunSim(s, 60000);
                ++scanned;
                const double st = a.straddles ? static_cast<double>(a.saved) / a.straddles : 0;
                const double tt = a.ticks ? static_cast<double>(a.saved) / a.ticks : 0;
                if (a.saved > a.straddles || a.settleNoTick > 0) {
                    ++flagged;
                    std::printf("  FLAG cost=%d per=%d jit=%d"
                                " ticks=%lld saved=%lld str=%lld"
                                " settleNT=%lld saved/tick=%.2f\n",
                                cost, period, jitter,
                                static_cast<long long>(a.ticks),
                                static_cast<long long>(a.saved),
                                static_cast<long long>(a.straddles),
                                static_cast<long long>(a.settleNoTick), tt);
                }
                REQ(a.saved <= a.straddles,
                    "cost=%d per=%d saved %lld > str %lld",
                    cost, period,
                    static_cast<long long>(a.saved),
                    static_cast<long long>(a.straddles));
                REQ(a.settleNoTick == 0,
                    "cost=%d per=%d settleNT=%lld",
                    cost, period, static_cast<long long>(a.settleNoTick));
                (void)st;
            }
        }
    }
    std::printf("  scanned %d combos, flagged %d, new_fails=%d\n",
                scanned, flagged, g_fail - before);
}

void Test37msRegime() {
    std::printf("\n=== 37ms regime (session had saved~ticks — must not) ===\n");
    Sim s;
    s.cmdCostMs = 25;
    s.asyncPeriodMs = 37;
    s.frameMs = 5;
    s.savedPol = SavedPolicy::PostOnTick;
    s.credit = CreditPolicy::UntilAfter;
    const Audit a = RunSim(s, 60000);
    const double tt = a.ticks ? static_cast<double>(a.saved) / a.ticks : 0;
    std::printf("  ticks=%lld saved=%lld str=%lld saved/tick=%.3f settleNT=%lld\n",
                static_cast<long long>(a.ticks),
                static_cast<long long>(a.saved),
                static_cast<long long>(a.straddles),
                tt, static_cast<long long>(a.settleNoTick));
    REQ(tt < 0.85, "saved/tick=%.2f (session bug was ~1.0)", tt);
    REQ(a.saved <= a.straddles + 2, "saved %lld str %lld",
        static_cast<long long>(a.saved), static_cast<long long>(a.straddles));
}

void TestElapsedVsFixedSlope() {
    std::printf("\n=== 10min continuous: elapsed must not outpace fixed saved ===\n");
    Sim base = LiveLike();
    base.savedPol = SavedPolicy::PostOnTick;

    auto runMin = [&](CreditPolicy c) {
        g_wall = 0; g_cmdQ.clear(); g_jitter = 0x12345678u;
        g_p = Pace{}; g_p.sim = base; g_p.sim.credit = c;
        g_nextAsync = base.asyncOffsetMs;
        Audit a; std::uint32_t svs = 0, sv = 0, oldtime = EngineMs();
        long long last = 0;
        for (int w = 0; w < 10; ++w) {
            const double w0 = g_wall;
            while (g_wall < w0 + 60000) LoopIter(oldtime, svs, sv, a);
            last = g_p.saved - last;
            (void)last;
        }
        return g_p.saved;
    };

    base.untilPol = UntilPolicy::RawSigned;
    const long long fixed = runMin(CreditPolicy::UntilAfter);
    const long long elapsed = runMin(CreditPolicy::Elapsed);
    std::printf("  fixed saved=%lld elapsed saved=%lld\n",
                static_cast<long long>(fixed), static_cast<long long>(elapsed));
    REQ(elapsed <= fixed + 10,
        "elapsed credit inflated saved %lld vs fixed %lld",
        static_cast<long long>(elapsed), static_cast<long long>(fixed));
}

void TestSavedSlope() {
    std::printf("\n=== saved slope: 10 windows x 60s (must plateau) ===\n");
    Sim s = LiveLike();
    s.savedPol = SavedPolicy::PostOnTick;
    s.credit = CreditPolicy::UntilAfter;

    long long prev = 0;
    int spikes = 0;
    for (int w = 0; w < 10; ++w) {
        const Audit a = RunSim(s, 60000);
        const long long delta = a.saved - prev;
        if (w > 0 && delta > prev / 2 + 10)
            ++spikes;
        std::printf("  win %2d: saved=%4lld delta=%4lld str=%4lld rate=%.1f/m\n",
                    w,
                    static_cast<long long>(a.saved),
                    static_cast<long long>(delta),
                    static_cast<long long>(a.straddles),
                    a.savedPerMin);
        prev = a.saved;
        if (a.saved > a.straddles)
            REQ(false, "win %d saved %lld > straddles %lld", w,
                static_cast<long long>(a.saved),
                static_cast<long long>(a.straddles));
    }
    REQ(spikes == 0, "saved slope spiked %d times (runaway?)", spikes);
}

}  // namespace

int main() {
    std::printf("Q2 _saved deep audit\n\n");
    TestAccountingIdentity();
    TestIdleFlat();
    TestSkipOnlyVsSettleSaved();
    TestCmdPeriodSweep();
    TestStalePending();
    TestPhantomRunaway();
    TestSettleStalePending();
    TestContinuousStraddleRate();
    TestFuzzSweep();
    Test37msRegime();
    TestElapsedVsFixedSlope();
    TestSavedSlope();
    if (g_fail == 0)
        std::printf("\nPASS: _saved accounting holds\n");
    else
        std::printf("\nFAIL: %d check(s)\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
