#include "tdx/presets.h"
#include "migration/legacy_config.h"
// 通达信适配层：投影与引擎结果一致、非法输入、旁路 C/V、缓存。
#include "check.h"
#include "sse_data.h"
#include "core/engine.h"
#include "core/morphology.h"
#include "core/structure.h"
#include "tdx/exports.h"
#include "tdx/event_projection.h"

#include <cmath>
#include <vector>

namespace
{
struct Sse
{
  std::vector<float> h{SSE_DAILY_HIGH, SSE_DAILY_HIGH + SSE_DAILY_COUNT};
  std::vector<float> l{SSE_DAILY_LOW, SSE_DAILY_LOW + SSE_DAILY_COUNT};
  int n = SSE_DAILY_COUNT;
};

std::vector<float> Call(void (*f)(int, float *, float *, float *, float *), Sse &s, float code)
{
  auto mapped=migration::MapLegacyConfig(static_cast<int>(code));
  if(mapped && code>=0 && code==static_cast<int>(code))
  {
    mapped->projection.centerBox=chan::CenterBox::Initial;
    bool early=f==tdx::EarlySignals || f==tdx::EarlyRevokes || f==tdx::EarlyStops || f==tdx::RecentLiveBuys || f==tdx::RecentLiveSells;
    mapped->analysis.signals.publication=early?chan::SignalPublication::Early:chan::SignalPublication::Standard;
    tdx::InstallPresetForTesting(3,*mapped);code=3;
  }
  std::vector<float> out(static_cast<std::size_t>(s.n), -9.0f), cfg(static_cast<std::size_t>(s.n), code);
  f(s.n, out.data(), s.h.data(), s.l.data(), cfg.data());
  return out;
}

int NonZero(const std::vector<float> &v)
{
  int n = 0;
  for (float x : v) n += x != 0.0f;
  return n;
}
}  // namespace

TEST(TdxRejectsInvalidConfig)
{
  tdx::ResetForTesting();
  Sse s;
  for (float bad : {5.0f, 20.0f, -1.0f, 0.5f, 99999.0f})
    CHECK(NonZero(Call(tdx::Pivots, s, bad)) == 0);
  std::vector<float> out(4, 7.0f);
  tdx::Pivots(4, out.data(), nullptr, nullptr, nullptr);
  CHECK(out[0] == 0.0f);  // 缺 H/L：清零
}

TEST(TdxProjectionsMatchEngine)
{
  tdx::ResetForTesting();
  Sse s;
  for (float code : {0.0f, 2.0f, 1100.0f})
  {
    chan::Analysis a = chan::Analyze(chan::Series::FromRaw(s.n, s.h.data(), s.l.data()), *migration::MapLegacyConfig(static_cast<int>(code)));
    std::vector<float> pivots = Call(tdx::Pivots, s, code);
    CHECK(NonZero(pivots) == static_cast<int>(a.snapshot.pivots.size()));
    for (const chan::Pivot &p : a.snapshot.pivots) CHECK(pivots[static_cast<std::size_t>(p.index)] == static_cast<float>(static_cast<int>(p.kind)));

    std::vector<float> sig = Call(tdx::Signals, s, code), rev = Call(tdx::Revokes, s, code), stop = Call(tdx::Stops, s, code);
    for (const chan::SignalEvent &e : a.events)
    {
      std::size_t b = static_cast<std::size_t>(e.bar);
      CHECK((e.revoked ? rev[b] : sig[b]) != 0.0f);
      if (!e.revoked) CHECK(stop[b] != 0.0f);
    }
    std::vector<float> zg = Call(tdx::CenterHigh, s, code), zd = Call(tdx::CenterLow, s, code);
    for (const chan::Center &c : a.snapshot.centers)
    {
      int boxEnd = a.snapshot.pivots[static_cast<std::size_t>(c.firstPivot + 3)].index;
      for (int i = c.start; i <= boxEnd; i++)
        CHECK(zg[static_cast<std::size_t>(i)] == c.zg && zd[static_cast<std::size_t>(i)] == c.zd);
      for (int i = boxEnd + 1; i <= c.end; i++)
        CHECK(zg[static_cast<std::size_t>(i)] == 0.0f && zd[static_cast<std::size_t>(i)] == 0.0f);
    }
  }
  // SSE 笔级：2021-01-25 一卖当下出现后失效
  std::vector<float> rev = Call(tdx::Revokes, s, 0.0f);
  CHECK(NonZero(rev) >= 3);
}

TEST(TdxCacheKeepsConfigsApart)
{
  tdx::ResetForTesting();
  Sse s;
  std::vector<float> a1 = Call(tdx::Pivots, s, 0.0f), b1 = Call(tdx::Pivots, s, 1100.0f);
  std::vector<float> a2 = Call(tdx::Pivots, s, 0.0f), b2 = Call(tdx::Pivots, s, 1100.0f);
  CHECK(a1 == a2 && b1 == b2 && NonZero(a1) > NonZero(b1));
}

TEST(TdxRegisteredCloseChangesDynamicsOnly)
{
  tdx::ResetForTesting();
  Sse s;
  std::vector<float> close(SSE_DAILY_CLOSE, SSE_DAILY_CLOSE + SSE_DAILY_COUNT), vol(SSE_DAILY_VOLUME, SSE_DAILY_VOLUME + SSE_DAILY_COUNT);
  std::vector<float> proxyPivots = Call(tdx::Pivots, s, 0.0f), proxyDiv = Call(tdx::Divergence, s, 0.0f);
  std::vector<float> echo(static_cast<std::size_t>(s.n));
  tdx::RegisterCloseVolume(s.n, echo.data(), close.data(), vol.data(), nullptr);
  CHECK(echo == close);
  std::vector<float> realPivots = Call(tdx::Pivots, s, 0.0f), realDiv = Call(tdx::Divergence, s, 0.0f);
  CHECK(realPivots == proxyPivots);  // 形态只看 H/L
  CHECK(realDiv != proxyDiv);        // MACD 改用真实收盘价
  tdx::RegisterCloseVolume(0, nullptr, nullptr, nullptr, nullptr);  // 撤销
  CHECK(Call(tdx::Divergence, s, 0.0f) == proxyDiv);
  tdx::ResetForTesting();
}

// 缺口/分型强弱取值，且前缀输出与全量逐位一致（无未来函数）
TEST(TdxGapsAndFractalStrength)
{
  tdx::ResetForTesting();
  float h[6] = {5, 9, 6, 5, 2, 3}, l[6] = {4, 6, 3, 4, 1, 2}, g[6], f[6], zero[6] = {0};
  tdx::Gaps(6, g, h, l, zero);
  tdx::FractalStrength(6, f, h, l, zero);
  CHECK(g[1] == 1 && g[4] == -1 && g[2] == 0 && f[2] == 2);

  Sse s;
  std::vector<float> fullG = Call(tdx::Gaps, s, 0.0f), fullF = Call(tdx::FractalStrength, s, 0.0f);
  CHECK(NonZero(fullG) > 0 && NonZero(fullF) > 0);
  for (int t = 60; t <= s.n; t += 111)
  {
    std::vector<float> pg(static_cast<std::size_t>(t)), pf(static_cast<std::size_t>(t)), cfg(static_cast<std::size_t>(t), 0.0f);
    tdx::Gaps(t, pg.data(), s.h.data(), s.l.data(), cfg.data());
    tdx::FractalStrength(t, pf.data(), s.h.data(), s.l.data(), cfg.data());
    for (int i = 0; i < t; i++) CHECK(pg[static_cast<std::size_t>(i)] == fullG[static_cast<std::size_t>(i)] && pf[static_cast<std::size_t>(i)] == fullF[static_cast<std::size_t>(i)]);
  }
}

TEST(TdxSegmentBoundaryProjection)
{
  tdx::ResetForTesting();
  Sse s;
  auto series = chan::Series::FromRaw(s.n, s.h.data(), s.l.data());
  for (int code : {11100, 21100, 11104, 21104})
  {
    auto config = *migration::MapLegacyConfig(code);
    auto analysis = chan::Analyze(series, config);
    std::vector<float> expected(s.n, 0);
    for (const auto &p : analysis.snapshot.pivots)
      expected[chan::DisplayPivotIndex(p, config)] = static_cast<int>(p.kind);
    CHECK(Call(tdx::Pivots, s, static_cast<float>(code)) == expected);
    // 显示配置只移动端点；中枢、信号、失效价投影不变。
    for (auto f : {tdx::CenterHigh, tdx::CenterLow})
      CHECK(Call(f, s, static_cast<float>(code)) == Call(f, s, static_cast<float>(code % 10000)));
  }
}

TEST(TdxEarlySignalsUseSeparateCacheAndStops)
{
  tdx::ResetForTesting();
  Sse s;
  auto legacy = Call(tdx::Signals, s, 0);
  auto fast = Call(tdx::EarlySignals, s, 0);
  auto stops = Call(tdx::EarlyStops, s, 0);
  auto revokes = Call(tdx::EarlyRevokes, s, 0);
  CHECK(fast != legacy);
  CHECK(Call(tdx::Signals, s, 0) == legacy);
  chan::LevelConfig c; c.analysis.signals.publication = chan::SignalPublication::Early;
  auto a = chan::Analyze(chan::Series::FromRaw(s.n, s.h.data(), s.l.data()), c);
  std::vector<float> expected(s.n), expectedStops(s.n), expectedRevokes(s.n);
  std::vector<int> ap(s.n, -1), rp(s.n, -1);
  for (const auto &e : a.events)
  {
    auto &priority = e.revoked ? rp : ap;
    if (e.signal.priority < priority[e.bar]) continue;
    priority[e.bar] = e.signal.priority;
    if (e.revoked) expectedRevokes[e.bar] = static_cast<int>(e.signal.type);
    else { expected[e.bar] = static_cast<int>(e.signal.type); expectedStops[e.bar] = e.signal.stop; }
  }
  CHECK(fast == expected && stops == expectedStops && revokes == expectedRevokes);
  CHECK(NonZero(Call(tdx::EarlySignals, s, -1)) == 0);
}

TEST(TdxDirectedCentersExcludeEnteringAndLeavingStrokes)
{
  tdx::ResetForTesting();
  Sse s;
  auto c = *migration::MapLegacyConfig(101000);
  auto a = chan::Analyze(chan::Series::FromRaw(s.n, s.h.data(), s.l.data()), c);
  std::vector<float> zg(s.n), zd(s.n);
  for (const auto &center : a.snapshot.centers)
  {
    const auto &first = a.snapshot.pivots[center.firstPivot];
    CHECK((first.kind == chan::Kind::Top ? 1 : -1) == center.direction);
    int end = a.snapshot.pivots[center.firstPivot + 3].index;
    for (int i = center.start; i <= end; ++i) { zg[i] = center.zg; zd[i] = center.zd; }
  }
  CHECK(Call(tdx::CenterHigh, s, 101000) == zg && Call(tdx::CenterLow, s, 101000) == zd);
}

TEST(RecentLiveSignalsRevokeTheExactOriginalPoint)
{
  chan::Signal old, fresh, sell, hidden;
  old.index = 1; old.type = chan::SignalType::Buy1; old.priority = 30;
  fresh.index = 2; fresh.type = chan::SignalType::Buy1; fresh.priority = 30;
  sell.index = 3; sell.type = chan::SignalType::Sell3; sell.priority = 20;
  hidden.index = 4; hidden.type = chan::SignalType::Buy2; hidden.priority = 10;
  std::vector<chan::SignalEvent> events{{5,old,false},{6,fresh,false},{7,old,true},{7,sell,false},
    {8,fresh,true},{9,hidden,false},{9,fresh,false},{10,fresh,true}};
  auto buys = tdx::RecentLiveSignals(events, 13, true);
  auto sells = tdx::RecentLiveSignals(events, 13, false);
  CHECK(buys[5] == 1 && buys[6] == 1 && buys[7] == 1); // 旧点撤销不影响新点，即使同属一买。
  CHECK(buys[8] == 0 && buys[10] == 0); // 不复活未显示的同根二买。
  CHECK(sells[7] == 13 && sells[8] == 13 && sells[9] == 13 && sells[10] == 0);
  for (int bar = 0; bar < 13; ++bar)
  {
    std::vector<chan::SignalEvent> prefix;
    for (const auto &e : events) if (e.bar <= bar) prefix.push_back(e);
    CHECK(tdx::RecentLiveSignals(prefix, bar + 1, true).back() == buys[bar]);
  }
}

TEST(TdxRecentLiveOutputsMatchSignalIdentityProjection)
{
  tdx::ResetForTesting(); Sse s;
  auto c = *migration::MapLegacyConfig(101000); c.analysis.signals.publication = chan::SignalPublication::Early;
  auto a = chan::Analyze(chan::Series::FromRaw(s.n, s.h.data(), s.l.data()), c);
  CHECK(Call(tdx::RecentLiveBuys, s, 101000) == tdx::RecentLiveSignals(a.events, s.n, true));
  CHECK(Call(tdx::RecentLiveSells, s, 101000) == tdx::RecentLiveSignals(a.events, s.n, false));
}

TEST(TdxCacheSeparatesEarlyModeFromEncodedConfig)
{
  tdx::ResetForTesting(); Sse s;
  auto old = Call(tdx::Signals, s, 0);
  auto early = Call(tdx::EarlySignals, s, 0);
  CHECK(old != early);
  for (int i = 0; i < 3; ++i)
  {
    CHECK(Call(tdx::Signals, s, 0) == old);
    CHECK(Call(tdx::EarlySignals, s, 0) == early);
  }
}

TEST(TdxMillionDigitDoesNotCollideWithEarlyModeCache)
{
  tdx::ResetForTesting(); Sse s;
  auto early = Call(tdx::EarlySignals,s,0);
  auto bounded = Call(tdx::Signals,s,1000000);
  auto c = *migration::MapLegacyConfig(1000000);
  auto a = chan::Analyze(chan::Series::FromRaw(s.n,s.h.data(),s.l.data()),c);
  std::vector<float> expected(s.n); std::vector<int> priority(s.n,-1);
  for (const auto &e : a.events)
    if (!e.revoked && e.signal.priority >= priority[e.bar])
    { expected[e.bar] = static_cast<int>(e.signal.type); priority[e.bar] = e.signal.priority; }
  CHECK(bounded == expected);
  CHECK(Call(tdx::EarlySignals,s,0) == early);
  CHECK(Call(tdx::Signals,s,1000000) == bounded);
}

namespace
{
std::vector<float> CallPreset(void (*f)(int, float *, float *, float *, float *),
                              std::vector<float> &h, std::vector<float> &l, float preset)
{
  int n = static_cast<int>(h.size());
  std::vector<float> out(static_cast<std::size_t>(n), -9.0f), cfg(static_cast<std::size_t>(n), preset);
  f(n, out.data(), h.data(), l.data(), cfg.data());
  return out;
}

// 构造含 9 段以上中枢延伸的振荡K线序列（每段6根严格笔，保证产生 >= 9 成员段的中枢）
void BuildNineSegmentCenterSeries(std::vector<float> &h, std::vector<float> &l)
{
  auto addLeg = [&](float from, float to, int steps) {
    for (int i = 1; i <= steps; i++)
    {
      float mid = from + (to - from) * static_cast<float>(i) / static_cast<float>(steps);
      h.push_back(mid + 1.0f);
      l.push_back(mid - 1.0f);
    }
  };
  h.push_back(11.0f);
  l.push_back(9.0f);
  // 进入段向上到 30，随后在 [20, 30] 区间内来回震荡 11 笔（确保成员段 >= 9）
  addLeg(10.0f, 30.0f, 6);
  for (int k = 0; k < 6; k++)
  {
    addLeg(30.0f, 20.0f, 6);
    addLeg(20.0f, 30.0f, 6);
  }
  addLeg(30.0f, 42.0f, 6);
}
}  // namespace

TEST(TdxDebugFunctionsAndCacheReuse)
{
  // 1. outputs.debug 预设字段解析
  auto parsed = tdx::ParsePresets("[10]\noutputs.debug=on\n[11]\noutputs.debug=off\n[12]\noutputs.debug=bad\n");
  CHECK(parsed.at(10).error == 0 && parsed.at(10).view.outputs.debug);
  CHECK(parsed.at(11).error == 0 && !parsed.at(11).view.outputs.debug);
  CHECK(parsed.at(12).error == 4);

  // 2. 手工用例：50/51 合并K线框 + 52 分型极值优先于同根成立点
  tdx::ResetForTesting();
  {
    // K0:[4,6] K1:[5,8] K2:[6,7](被K1包含→向上合并高8低6,区间[1,2]) K3:[3,5](底/右侧确认顶分型) K4:[5,9](确认底分型)
    // 其中顶分型(K1/K2合并)极值在K1, confirmedAt=3；底分型(K3)极值在K3, confirmedAt=4 → K3同为顶成立与底极值，应优先输出 -1
    std::vector<float> h{6, 8, 7, 5, 9};
    std::vector<float> l{4, 5, 6, 3, 5};
    auto mh = CallPreset(tdx::DebugMergedHigh, h, l, 0);
    auto ml = CallPreset(tdx::DebugMergedLow, h, l, 0);
    auto fx = CallPreset(tdx::DebugFractals, h, l, 0);
    CHECK(mh[0] == 0.0f && mh[1] == 8.0f && mh[2] == 8.0f && mh[3] == 0.0f && mh[4] == 0.0f);
    CHECK(ml[0] == 0.0f && ml[1] == 6.0f && ml[2] == 6.0f && ml[3] == 0.0f && ml[4] == 0.0f);
    CHECK(fx[1] == 1.0f && fx[3] == -1.0f && fx[4] == -2.0f);
  }

  // 3. 手工用例：57 末端虚笔预览（不改核心端点）与 58 中枢满9段升级
  tdx::ResetForTesting();
  {
    std::vector<float> h, l;
    BuildNineSegmentCenterSeries(h, l);
    // 末端追加一根向下影线，确保末端存在只读虚笔预览
    h.push_back(40.0f);
    l.push_back(37.0f);
    auto series = chan::Series::FromRaw(static_cast<int>(h.size()), h.data(), l.data());
    chan::AnalysisConfig cfg;
    auto family = chan::AnalyzeFamily(series, cfg);
    const chan::Analysis &strokeA = family.levels[0];

    auto pivotsBefore = CallPreset(tdx::Pivots, h, l, 0);
    auto vtOut = CallPreset(tdx::DebugVirtualTail, h, l, 0);
    auto cuOut = CallPreset(tdx::DebugCenterUpgrade, h, l, 0);
    auto pivotsAfter = CallPreset(tdx::Pivots, h, l, 0);
    CHECK(pivotsBefore == pivotsAfter);

    chan::VirtualTail vt = chan::ComputeVirtualTail(series, strokeA.snapshot.pivots);
    REQUIRE(vt.valid);
    float expectedDir = vt.kind == chan::Kind::Top ? 1.0f : -1.0f;
    CHECK(vtOut[static_cast<std::size_t>(strokeA.snapshot.pivots[static_cast<std::size_t>(vt.fromPivot)].index)] == expectedDir);
    CHECK(vtOut[static_cast<std::size_t>(vt.toIndex)] == expectedDir * 2.0f);

    bool foundUpgrade = false;
    for (const chan::Center &c : strokeA.snapshot.centers)
    {
      if (!chan::CenterExtendedUpgrade(c)) continue;
      foundUpgrade = true;
      int idx = strokeA.snapshot.pivots[static_cast<std::size_t>(c.firstPivot + 9)].index;
      CHECK(cuOut[static_cast<std::size_t>(idx)] == (c.direction >= 0 ? 9.0f : -9.0f));
    }
    CHECK(foundUpgrade);
    CHECK(NonZero(cuOut) > 0);
  }

  // 4. SSE 真实样本：50..58 结果精确对齐内核，且复用 Pivots(0)+Pivots(1) 的缓存（零额外分析构建）
  tdx::ResetForTesting();
  Sse s;
  auto series = chan::Series::FromRaw(s.n, s.h.data(), s.l.data());
  auto family = chan::AnalyzeFamily(series, chan::AnalysisConfig{});
  const chan::Analysis &strokeA = family.levels[0];
  const chan::Analysis &segA = family.levels[1];

  auto p0 = CallPreset(tdx::Pivots, s.h, s.l, 0);
  auto p1 = CallPreset(tdx::Pivots, s.h, s.l, 1);
  CHECK(NonZero(p0) > NonZero(p1));
  CHECK(tdx::AnalysisBuildsForTesting() == 1);

  auto mh = CallPreset(tdx::DebugMergedHigh, s.h, s.l, 0);
  auto ml = CallPreset(tdx::DebugMergedLow, s.h, s.l, 0);
  auto fx = CallPreset(tdx::DebugFractals, s.h, s.l, 0);
  auto ec = CallPreset(tdx::DebugEigenCode, s.h, s.l, 1);
  auto eh = CallPreset(tdx::DebugEigenHigh, s.h, s.l, 1);
  auto el = CallPreset(tdx::DebugEigenLow, s.h, s.l, 1);
  auto pf = CallPreset(tdx::DebugPivotFinal, s.h, s.l, 0);
  auto vt = CallPreset(tdx::DebugVirtualTail, s.h, s.l, 0);
  auto cu0 = CallPreset(tdx::DebugCenterUpgrade, s.h, s.l, 0);
  // 50..58（预设 0/1）全部命中同一 FamilyAnalysis 缓存槽，不触发任何重建
  CHECK(tdx::AnalysisBuildsForTesting() == 1);

  // 校验 50/51
  CHECK(NonZero(mh) > 0 && NonZero(ml) > 0);
  for (const chan::MergedBar &b : strokeA.inputs->bars)
  {
    if (b.last > b.first)
    {
      for (int i = b.first; i <= b.last; i++)
      {
        CHECK(mh[static_cast<std::size_t>(i)] == b.high);
        CHECK(ml[static_cast<std::size_t>(i)] == b.low);
      }
    }
    else
    {
      CHECK(mh[static_cast<std::size_t>(b.first)] == 0.0f);
      CHECK(ml[static_cast<std::size_t>(b.first)] == 0.0f);
    }
  }

  // 校验 52：极值点全为 ±1，成立点非零（且不被同根覆盖破坏极值）
  for (const chan::Fractal &f : strokeA.inputs->fractals)
  {
    CHECK(fx[static_cast<std::size_t>(f.index)] == (f.kind == chan::Kind::Top ? 1.0f : -1.0f));
    CHECK(fx[static_cast<std::size_t>(f.confirmedAt)] != 0.0f);
  }

  // 校验 53/54/55：线段特征序列证据与特征元素框
  REQUIRE(!segA.segmentEvidences.empty());
  CHECK(NonZero(ec) > 0 && NonZero(eh) > 0 && NonZero(el) > 0);
  for (const chan::SegmentEvidence &ev : segA.segmentEvidences)
  {
    if (ev.reason != chan::SegmentBreakReason::None)
      CHECK(ec[static_cast<std::size_t>(ev.pivotBar)] != 0.0f);
    if (ev.hasGap && ev.reverseConfirmBar >= 0)
      CHECK(ec[static_cast<std::size_t>(ev.reverseConfirmBar)] != 0.0f);
    if (ev.e2.startBar >= 0)
    {
      for (int i = ev.e2.startBar; i <= ev.e2.endBar; i++)
      {
        CHECK(eh[static_cast<std::size_t>(i)] > 0.0f);
        CHECK(el[static_cast<std::size_t>(i)] > 0.0f);
      }
    }
  }

  // 校验 56：端点定型状态
  CHECK(NonZero(pf) == static_cast<int>(strokeA.snapshot.pivots.size()));
  for (std::size_t i = 0; i < strokeA.snapshot.pivots.size(); i++)
  {
    int idx = strokeA.snapshot.pivots[i].index;
    float expected = (i < strokeA.pivotFinalAt.size() && strokeA.pivotFinalAt[i] >= 0) ? 1.0f : -1.0f;
    CHECK(pf[static_cast<std::size_t>(idx)] == expected);
  }

  // 校验 57：末端虚笔
  chan::VirtualTail sseVt = chan::ComputeVirtualTail(series, strokeA.snapshot.pivots);
  if (sseVt.valid)
  {
    float dir = sseVt.kind == chan::Kind::Top ? 1.0f : -1.0f;
    CHECK(vt[static_cast<std::size_t>(strokeA.snapshot.pivots[static_cast<std::size_t>(sseVt.fromPivot)].index)] == dir);
    CHECK(vt[static_cast<std::size_t>(sseVt.toIndex)] == dir * 2.0f);
  }
  else
  {
    CHECK(NonZero(vt) == 0);
  }

  // 校验 58（预设 0 与预设 2 缓存复用）
  for (const chan::Center &c : strokeA.snapshot.centers)
  {
    if (chan::CenterExtendedUpgrade(c))
    {
      int idx = strokeA.snapshot.pivots[static_cast<std::size_t>(c.firstPivot + 9)].index;
      CHECK(cu0[static_cast<std::size_t>(idx)] == (c.direction >= 0 ? 9.0f : -9.0f));
    }
  }
  (void)CallPreset(tdx::CenterHigh, s.h, s.l, 2);
  CHECK(tdx::AnalysisBuildsForTesting() == 2);
  (void)CallPreset(tdx::DebugCenterUpgrade, s.h, s.l, 2);
  CHECK(tdx::AnalysisBuildsForTesting() == 2);
}
