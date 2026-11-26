#include "migration/legacy_config.h"
// 增量引擎 = 参照实现（每步整条重算后差分），逐事件一致；这是增量逻辑的长期规格。
#include "check.h"
#include "sse_data.h"
#include "core/engine.h"
#include "core/morphology.h"
#include "core/structure.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
bool Same(const std::vector<chan::SignalEvent> &a, const std::vector<chan::SignalEvent> &b)
{
  if (a.size() != b.size())
  {
    std::printf("    %zu vs %zu events\n", a.size(), b.size());
    return false;
  }
  for (std::size_t i = 0; i < a.size(); i++)
  {
    const chan::Signal &x = a[i].signal, &y = b[i].signal;
    if (a[i].bar != b[i].bar || a[i].revoked != b[i].revoked || x.index != y.index || x.type != y.type ||
        x.stop != y.stop || x.priority != y.priority || x.pivot != y.pivot || x.center != y.center ||
        x.quality != y.quality || x.context != y.context || x.secondBaseIndex != y.secondBaseIndex ||
        x.secondTurnIndex != y.secondTurnIndex || x.smallTurnBaseIndex != y.smallTurnBaseIndex ||
        x.smallTurnRetestIndex != y.smallTurnRetestIndex || x.centerStart != y.centerStart)
    {
      std::printf("    event %zu differs: bar %d/%d idx %d/%d type %d/%d rev %d/%d\n", i, a[i].bar, b[i].bar, x.index,
                  y.index, (int)x.type, (int)y.type, (int)a[i].revoked, (int)b[i].revoked);
      return false;
    }
  }
  return true;
}
}  // namespace

TEST(IncrementalEngineMatchesReference)
{
  std::vector<SseSample> samples = SseSamples();
  samples[1].high.resize(9000);
  samples[1].low.resize(9000);
  int total = 0;
  for (SseSample &s : samples)
  {
    int n = static_cast<int>(s.high.size());
    chan::Series series = chan::Series::FromRaw(n, &s.high[0], &s.low[0]);
    for (auto c : AnalysisConfigs({0,1,2,101,1100,1101,3,4,1103,1104,11100,11101,11102,11103,11104,21100,21101,21102,21103,21104}, {0,1,2,3,4,1100}))
    {
      chan::Analysis inc = chan::Analyze(series, c);
      chan::Analysis ref = chan::AnalyzeReference(series, c);
      bool same = Same(inc.events, ref.events);
      if (!same) std::printf("  %s cfg %s level%d\n", s.name, chan::AnalysisId(c.analysis).c_str(), static_cast<int>(c.level));
      CHECK(same);
      total += static_cast<int>(inc.events.size());
    }
    CHECK(Same(chan::Analyze(series, chan::LevelConfig{}, 700).events, chan::AnalyzeReference(series, chan::LevelConfig{}, 700).events));
  }
  CHECK(total > 100);
}

// 无未来函数的定义：只拿 [0,t] 数据分析得到的事件 = 全量分析中发生在 t 及以前的事件
TEST(EngineIsCausalOnEveryPrefix)
{
  chan::Series full = chan::Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW);
  for (auto c : AnalysisConfigs({0,2,1100,3,4,1103,1104,11100,11101,11102,11103,11104,21100,21101,21102,21103,21104,1000000,1000001,1000002,1000003,1000004,1001100,1001101,1001102,1001103,1001104,1100000,1101000,1101100}, {0,1,2,3,4,1100}))
  {
    std::vector<chan::SignalEvent> all = chan::Analyze(full, c).events;
    for (int t = 120; t < full.Size(); t += 37)
    {
      chan::Series pre;
      pre.high.assign(full.high.begin(), full.high.begin() + t + 1);
      pre.low.assign(full.low.begin(), full.low.begin() + t + 1);
      std::vector<chan::SignalEvent> expected;
      for (const chan::SignalEvent &e : all)
        if (e.bar <= t) expected.push_back(e);
      CHECK(Same(chan::Analyze(pre, c).events, expected));
    }
  }
}

// 定型口径：任意前缀中 finalAt<=k 的对象与全量中同下标对象逐字段相同，且定型时刻相同
TEST(FinalizedObjectsNeverChange)
{
  chan::Series full = chan::Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW);
  int checked = 0;
  for (auto c : AnalysisConfigs({0,1,2,101,1100,1101,3,4,1103,1104,11100,11101,11102,11103,11104,21100,21101,21102,21103,21104,1000000,1000001,1000002,1000003,1000004,1001100,1001101,1001102,1001103,1001104,1100000,1101000,1101100}, {0,1,2,3,4,1100}))
  {
    chan::Analysis all = chan::Analyze(full, c);
    for (int k = 60; k < full.Size(); k += 29)
    {
      chan::Series pre;
      pre.high.assign(full.high.begin(), full.high.begin() + k + 1);
      pre.low.assign(full.low.begin(), full.low.begin() + k + 1);
      chan::Analysis a = chan::Analyze(pre, c);
      for (std::size_t i = 0; i < a.pivotFinalAt.size(); i++)
      {
        if (a.pivotFinalAt[i] < 0) continue;
        REQUIRE(a.pivotFinalAt[i] <= k && i < all.snapshot.pivots.size());
        const chan::Pivot &x = a.snapshot.pivots[i], &y = all.snapshot.pivots[i];
        CHECK(x.index == y.index && x.kind == y.kind && x.high == y.high && x.low == y.low && x.fractalAt == y.fractalAt &&
              a.pivotFinalAt[i] == all.pivotFinalAt[i]);
        checked++;
      }
      for (std::size_t i = 0; i < a.centerFinalAt.size(); i++)
      {
        if (a.centerFinalAt[i] < 0) continue;
        REQUIRE(i < all.snapshot.centers.size());
        const chan::Center &x = a.snapshot.centers[i], &y = all.snapshot.centers[i];
        CHECK(x.start == y.start && x.end == y.end && x.zg == y.zg && x.zd == y.zd && x.gg == y.gg && x.dd == y.dd &&
              x.firstPivot == y.firstPivot && x.lastPivot == y.lastPivot && a.centerFinalAt[i] == all.centerFinalAt[i]);
      }
      for (std::size_t i = 0; i < a.movementFinalAt.size(); i++)
      {
        if (a.movementFinalAt[i] < 0) continue;
        REQUIRE(i < all.snapshot.movements.size());
        const chan::Movement &x = a.snapshot.movements[i], &y = all.snapshot.movements[i];
        CHECK(x.type == y.type && x.firstCenter == y.firstCenter && x.lastCenter == y.lastCenter && x.end == y.end &&
              a.movementFinalAt[i] == all.movementFinalAt[i]);
      }
      for (const chan::Breakout &b : a.snapshot.breakouts)
      {
        if (a.breakoutFinalAt[static_cast<std::size_t>(b.center)] < 0) continue;
        bool found = false;
        for (const chan::Breakout &o : all.snapshot.breakouts)
          if (o.center == b.center)
            found = o.leavePivot == b.leavePivot && o.retestPivot == b.retestPivot && o.third == b.third &&
                    o.divergence.holds == b.divergence.holds &&
                    all.breakoutFinalAt[static_cast<std::size_t>(o.center)] == a.breakoutFinalAt[static_cast<std::size_t>(b.center)];
        CHECK(found);
      }
    }
    // 全量中除末尾外应基本都已定型
    CHECK(all.pivotFinalAt.size() < 3 || all.pivotFinalAt[all.pivotFinalAt.size() - 3] >= 0 || c.analysis.segment.method == chan::SegmentMethod::Feature || c.analysis.stroke.endpoint == chan::StrokeEnd::Bounded);
  }
  CHECK(checked > 1000);
}

// 即时背驰预警逐根因果：前缀分析的预警 = 全量预警的对应前缀
TEST(InstantWarningIsCausal)
{
  chan::Series full = chan::Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW);
  for (auto c : AnalysisConfigs({0,1100}))
  {
    std::vector<int8_t> all = chan::Analyze(full, c).instantWarning;
    int up = 0, down = 0;
    for (int8_t w : all) { up += w > 0; down += w < 0; }
    CHECK(c.level != chan::CenterUnit::Stroke || (up > 0 && down > 0));
    for (int k = 100; k < full.Size(); k += 73)
    {
      chan::Series pre;
      pre.high.assign(full.high.begin(), full.high.begin() + k + 1);
      pre.low.assign(full.low.begin(), full.low.begin() + k + 1);
      std::vector<int8_t> p = chan::Analyze(pre, c).instantWarning;
      CHECK(std::equal(p.begin(), p.end(), all.begin()));
    }
  }
}

TEST(ParentCentersIncrementalReferenceAndCausality)
{
  auto full = chan::Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME);
  for (int method : {0, 1000})
  {
    for (int stroke = 0; stroke <= 4; ++stroke)
    {
      int code = 100000 + method + stroke;
      auto config = *migration::MapLegacyConfig(code);
      auto all = chan::Analyze(full, config);
      CHECK(Same(all.events, chan::AnalyzeReference(full, config).events));
      for (int n = 100; n < full.Size(); n += 89)
      {
        auto pre = chan::Series::FromRaw(n, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME);
        std::vector<chan::SignalEvent> expected;
        for (const auto &e : all.events) if (e.bar < n) expected.push_back(e);
        CHECK(Same(chan::Analyze(pre, config).events, expected));
      }
    }
  }
}

TEST(EarlyEngineMatchesReferenceAndEveryPrefix)
{
  auto full = chan::Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME);
  for (auto c : AnalysisConfigs({0,2,1100,100000,101000,1000000,1000004,1001100}))
  {
    c.analysis.signals.publication = chan::SignalPublication::Early;
    auto all = chan::Analyze(full, c);
    CHECK(Same(all.events, chan::AnalyzeReference(full, c).events));
    CHECK(Same(chan::Analyze(full, c, 700).events, chan::AnalyzeReference(full, c, 700).events));
    std::set<std::pair<int, int>> appeared;
    for (const auto &e : all.events)
      if (!e.revoked)
      {
        CHECK(appeared.insert({e.signal.index, static_cast<int>(e.signal.type)}).second);
        bool buy = static_cast<int>(e.signal.type) <= 3;
        CHECK(e.signal.stop == (buy ? full.low[e.signal.index] : full.high[e.signal.index]));
      }
    for (int t = 120; t < full.Size(); t += 37)
    {
      auto pre = chan::Series::FromRaw(t + 1, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME);
      std::vector<chan::SignalEvent> expected;
      for (const auto &e : all.events) if (e.bar <= t) expected.push_back(e);
      CHECK(Same(chan::Analyze(pre, c).events, expected));
    }
  }
}

TEST(BoundedEngineMatchesReferenceOnSse)
{
  auto full = chan::Series::FromRaw(SSE_DAILY_COUNT,SSE_DAILY_HIGH,SSE_DAILY_LOW,SSE_DAILY_CLOSE,SSE_DAILY_VOLUME);
  for (int unit : {0, 100, 1100})
    for (int stroke = 0; stroke <= 4; ++stroke)
    {
      auto c = *migration::MapLegacyConfig(1000000 + unit + stroke);
      CHECK(Same(chan::Analyze(full,c).events,chan::AnalyzeReference(full,c).events));
    }
}

TEST(SecondEngineRulesGapsPublicationAndBothLevels)
{
  auto source=chan::Series::FromRaw(600,SSE_DAILY_HIGH,SSE_DAILY_LOW,SSE_DAILY_CLOSE,SSE_DAILY_VOLUME);
  for (int rule=0;rule<=4;++rule)
    for (int gap=0;gap<=2;++gap)
    {
      if (rule==4 && gap!=0) continue;
      for (auto publication:{chan::SignalPublication::Standard,chan::SignalPublication::Early})
      {
        chan::LevelConfig c;
        c.analysis.stroke.endpoint=chan::StrokeEnd::Second;
        c.analysis.stroke.rule=static_cast<chan::StrokeRule>(rule);
        c.analysis.stroke.gap=static_cast<chan::GapRule>(gap);
        c.analysis.signals.publication=publication;
        auto family=chan::AnalyzeFamily(source,c.analysis);
        for (int level=0;level<2;++level)
        {
          c.level=static_cast<chan::CenterUnit>(level);
          const auto &actual=family.levels[level];
          auto reference=chan::AnalyzeReference(source,c);
          CHECK(Same(actual.events,reference.events));
          REQUIRE(actual.snapshot.pivots.size()==reference.snapshot.pivots.size());
          REQUIRE(actual.snapshot.centers.size()==reference.snapshot.centers.size());
          CHECK(actual.snapshot.movements.size()==reference.snapshot.movements.size());
          CHECK(actual.snapshot.signals.size()==reference.snapshot.signals.size());
          for (std::size_t i=0;i<actual.snapshot.pivots.size();++i)
          {
            const auto &a=actual.snapshot.pivots[i],&b=reference.snapshot.pivots[i];
            CHECK(a.index==b.index && a.kind==b.kind && a.high==b.high && a.low==b.low && a.fractalAt==b.fractalAt);
          }
          for (std::size_t i=0;i<actual.snapshot.centers.size();++i)
          {
            const auto &a=actual.snapshot.centers[i],&b=reference.snapshot.centers[i];
            CHECK(a.start==b.start && a.end==b.end && a.firstPivot==b.firstPivot && a.lastPivot==b.lastPivot);
            CHECK(a.zd==b.zd && a.zg==b.zg && a.dd==b.dd && a.gg==b.gg && a.direction==b.direction);
          }
        }
      }
    }
  // 不抽样：逐根检查真实样本上的两级事件与已定型端点，覆盖补选后的因果链。
  chan::AnalysisConfig config; config.stroke.endpoint=chan::StrokeEnd::Second;
  config.signals.publication=chan::SignalPublication::Early;
  auto full=chan::AnalyzeFamily(source,config);
  for (int n=1;n<=source.Size();++n)
  {
    auto prefix=chan::Series::FromRaw(n,SSE_DAILY_HIGH,SSE_DAILY_LOW,SSE_DAILY_CLOSE,SSE_DAILY_VOLUME);
    auto partial=chan::AnalyzeFamily(prefix,config);
    for (int level=0;level<2;++level)
    {
      const auto &a=partial.levels[level],&b=full.levels[level];
      std::vector<chan::SignalEvent> expected;
      for (const auto &event:b.events) if (event.bar<n) expected.push_back(event);
      CHECK(Same(a.events,expected));
      for (std::size_t i=0;i<a.pivotFinalAt.size();++i)
        if (a.pivotFinalAt[i]>=0)
        {
          REQUIRE(i<b.snapshot.pivots.size());
          CHECK(a.snapshot.pivots[i].index==b.snapshot.pivots[i].index);
          CHECK(a.pivotFinalAt[i]==b.pivotFinalAt[i]);
        }
    }
  }
  auto real=chan::Series::FromRaw(SSE_DAILY_COUNT,SSE_DAILY_HIGH,SSE_DAILY_LOW,SSE_DAILY_CLOSE,SSE_DAILY_VOLUME);
  int total=0;
  for (auto publication:{chan::SignalPublication::Standard,chan::SignalPublication::Early})
  {
    config.signals.publication=publication;
    auto family=chan::AnalyzeFamily(real,config);
    for (int level=0;level<2;++level)
    {
      const auto &a=family.levels[level];
      int revoked=0; for (const auto &e:a.events) revoked+=e.revoked;
      std::printf("  second SSE publication=%d level=%d pivots=%zu centers=%zu movements=%zu signals=%zu events=%zu revoked=%d\n",
        static_cast<int>(publication),level,a.snapshot.pivots.size(),a.snapshot.centers.size(),a.snapshot.movements.size(),a.snapshot.signals.size(),a.events.size(),revoked);
      total+=static_cast<int>(a.events.size());
    }
  }
  CHECK(total>0);
}


TEST(FamilySharesInputsAndMatchesIndependentReferenceAtBothLevels)
{
  auto source = chan::Series::FromRaw(SSE_DAILY_COUNT,SSE_DAILY_HIGH,SSE_DAILY_LOW,SSE_DAILY_CLOSE,SSE_DAILY_VOLUME);
  for (auto config : AnalysisConfigs({0,1,2,3,4,1000,101000,1000000,1000001,1000002,1000004,1101000}, {0,1,2,3,4}))
  {
    auto family = chan::AnalyzeFamily(source,config.analysis);
    CHECK(family.levels[0].inputs.get()==family.levels[1].inputs.get());
    for (int level=0; level<2; ++level)
    {
      config.level=static_cast<chan::CenterUnit>(level);
      auto reference=chan::AnalyzeReference(source,config);
      const auto &actual=family.levels[level];
      CHECK(Same(actual.events,reference.events));
      const auto &a=actual.snapshot,&b=reference.snapshot;
      REQUIRE(a.pivots.size()==b.pivots.size() && a.centers.size()==b.centers.size());
      CHECK(a.movements.size()==b.movements.size() && a.breakouts.size()==b.breakouts.size());
      for (std::size_t i=0; i<a.pivots.size(); ++i)
      {
        const auto &x=a.pivots[i],&y=b.pivots[i];
        CHECK(x.index==y.index && x.kind==y.kind && x.high==y.high && x.low==y.low && x.fractalAt==y.fractalAt);
        CHECK(x.firstFeatureIndex==y.firstFeatureIndex && x.lastFeatureIndex==y.lastFeatureIndex);
        CHECK(x.energy==y.energy && x.energyRed==y.energyRed && x.energyGreen==y.energyGreen && x.dif==y.dif && x.dea==y.dea);
      }
      for (std::size_t i=0; i<a.centers.size(); ++i)
      {
        const auto &x=a.centers[i],&y=b.centers[i];
        CHECK(x.firstPivot==y.firstPivot && x.lastPivot==y.lastPivot && x.start==y.start && x.end==y.end);
        CHECK(x.zg==y.zg && x.zd==y.zd && x.gg==y.gg && x.dd==y.dd && x.direction==y.direction);
      }
      std::vector<chan::SignalEvent> as,bs;
      for (const auto &s:a.signals) as.push_back({0,s,false});
      for (const auto &s:b.signals) bs.push_back({0,s,false});
      CHECK(Same(as,bs));
    }
  }
}

TEST(FamilyEventsAreCausalOnBothLevels)
{
  auto source = chan::Series::FromRaw(SSE_DAILY_COUNT,SSE_DAILY_HIGH,SSE_DAILY_LOW,SSE_DAILY_CLOSE,SSE_DAILY_VOLUME);
  for (auto config : AnalysisConfigs({0,101000,1000000,1101000}))
  {
    for (auto publication : {chan::SignalPublication::Standard,chan::SignalPublication::Early})
    {
      config.analysis.signals.publication=publication;
      auto full=chan::AnalyzeFamily(source,config.analysis);
      for (int n : {170,176,240,500,1000})
      {
        auto prefix=chan::Series::FromRaw(n,SSE_DAILY_HIGH,SSE_DAILY_LOW,SSE_DAILY_CLOSE,SSE_DAILY_VOLUME);
        auto partial=chan::AnalyzeFamily(prefix,config.analysis);
        for (int level=0; level<2; ++level)
        {
          std::vector<chan::SignalEvent> expected;
          for (const auto &event : full.levels[level].events) if (event.bar<n) expected.push_back(event);
          CHECK(Same(partial.levels[level].events,expected));
        }
      }
    }
  }
}

namespace
{
bool SameFeatureSpanEng(const chan::FeatureSpan &a, const chan::FeatureSpan &b)
{
  return a.startPivot == b.startPivot && a.endPivot == b.endPivot && a.startBar == b.startBar &&
         a.endBar == b.endBar && a.high == b.high && a.low == b.low;
}

bool SameEvidenceEng(const chan::SegmentEvidence &a, const chan::SegmentEvidence &b)
{
  return a.segmentPivot == b.segmentPivot && a.pivotBar == b.pivotBar && a.direction == b.direction &&
         a.reason == b.reason && a.hasGap == b.hasGap && a.reverseConfirmBar == b.reverseConfirmBar &&
         SameFeatureSpanEng(a.e1, b.e1) && SameFeatureSpanEng(a.e2, b.e2) && SameFeatureSpanEng(a.e3, b.e3);
}

bool SameCenterEng(const chan::Center &a, const chan::Center &b)
{
  return a.firstPivot == b.firstPivot && a.lastPivot == b.lastPivot && a.start == b.start && a.end == b.end &&
         a.zg == b.zg && a.zd == b.zd && a.gg == b.gg && a.dd == b.dd && a.direction == b.direction;
}

bool SameAnalysisFull(const chan::Analysis &a, const chan::Analysis &b)
{
  if (a.snapshot.pivots.size() != b.snapshot.pivots.size()) return false;
  for (std::size_t i = 0; i < a.snapshot.pivots.size(); ++i)
  {
    const auto &x = a.snapshot.pivots[i], &y = b.snapshot.pivots[i];
    if (x.index != y.index || x.kind != y.kind || x.high != y.high || x.low != y.low || x.fractalAt != y.fractalAt ||
        x.extensionOnly != y.extensionOnly || x.firstFeatureIndex != y.firstFeatureIndex ||
        x.lastFeatureIndex != y.lastFeatureIndex || x.energy != y.energy || x.energyRed != y.energyRed ||
        x.energyGreen != y.energyGreen || x.dif != y.dif || x.dea != y.dea)
      return false;
  }
  if (a.snapshot.centers.size() != b.snapshot.centers.size()) return false;
  for (std::size_t i = 0; i < a.snapshot.centers.size(); ++i)
    if (!SameCenterEng(a.snapshot.centers[i], b.snapshot.centers[i])) return false;

  if (a.snapshot.movements.size() != b.snapshot.movements.size()) return false;
  for (std::size_t i = 0; i < a.snapshot.movements.size(); ++i)
  {
    const auto &x = a.snapshot.movements[i], &y = b.snapshot.movements[i];
    if (x.type != y.type || x.firstCenter != y.firstCenter || x.lastCenter != y.lastCenter || x.start != y.start ||
        x.end != y.end)
      return false;
  }
  if (a.snapshot.breakouts.size() != b.snapshot.breakouts.size()) return false;
  for (std::size_t i = 0; i < a.snapshot.breakouts.size(); ++i)
  {
    const auto &x = a.snapshot.breakouts[i], &y = b.snapshot.breakouts[i];
    if (x.center != y.center || x.direction != y.direction || x.leavePivot != y.leavePivot ||
        x.retestPivot != y.retestPivot || x.third != y.third || x.divergence.holds != y.divergence.holds)
      return false;
  }
  std::vector<chan::SignalEvent> as, bs;
  for (const auto &s : a.snapshot.signals) as.push_back({0, s, false});
  for (const auto &s : b.snapshot.signals) bs.push_back({0, s, false});
  if (!Same(as, bs)) return false;
  if (!Same(a.events, b.events)) return false;
  if (a.pivotFinalAt != b.pivotFinalAt || a.centerFinalAt != b.centerFinalAt ||
      a.movementFinalAt != b.movementFinalAt || a.breakoutFinalAt != b.breakoutFinalAt)
    return false;
  if (a.instantWarning != b.instantWarning) return false;
  if (a.segmentEvidences.size() != b.segmentEvidences.size()) return false;
  for (std::size_t i = 0; i < a.segmentEvidences.size(); ++i)
    if (!SameEvidenceEng(a.segmentEvidences[i], b.segmentEvidences[i])) return false;
  if (!a.inputs || !b.inputs) return false;
  if (a.inputs->boll.mid != b.inputs->boll.mid || a.inputs->boll.upper != b.inputs->boll.upper ||
      a.inputs->boll.lower != b.inputs->boll.lower)
    return false;
  return true;
}

bool SameFamilyFull(const chan::FamilyAnalysis &a, const chan::FamilyAnalysis &b)
{
  return SameAnalysisFull(a.levels[0], b.levels[0]) && SameAnalysisFull(a.levels[1], b.levels[1]);
}
}  // namespace

// 有状态流式增量会话（第62/90课严格因果）：逐根 PushClosedBar 与全量 AnalyzeFamily 完全一致，
// 且期间任意极端/正常 PreviewOpenBar 与 AnalyzeFamily(closed+open) 完全一致并绝不污染闭合态。
TEST(LiveSessionMatchesBatchAndPreviewIsIsolated)
{
  struct CaseCfg
  {
    const char *name;
    chan::AnalysisConfig config;
    int bars;
  };
  std::vector<CaseCfg> cases;

  // 1. 默认严格笔 + 特征序列线段（全量 SSE 2038 根）
  cases.push_back({"default-strict", chan::AnalysisConfig{}, SSE_DAILY_COUNT});

  // 2. 笔中枢服从父线段（scoped）+ 快速发布（early）
  {
    chan::AnalysisConfig c;
    c.center.strokeFormation = chan::CenterFormation::Segment;
    c.signals.publication = chan::SignalPublication::Early;
    cases.push_back({"scoped-early", c, 700});
  }

  // 3. 合并K线包络（bounded）
  {
    chan::AnalysisConfig c;
    c.stroke.endpoint = chan::StrokeEnd::Bounded;
    cases.push_back({"bounded", c, 600});
  }

  // 4. 次高低补选（second）+ 缺口计作一根（AsBar）+ 连续合并线段
  {
    chan::AnalysisConfig c;
    c.stroke.rule = chan::StrokeRule::New;
    c.stroke.endpoint = chan::StrokeEnd::Second;
    c.stroke.gap = chan::GapRule::AsBar;
    c.segment.method = chan::SegmentMethod::FeatureMerged;
    cases.push_back({"second-gap-merged", c, 500});
  }

  // 5. 启发式线段 + 起点被破一笔成段
  {
    chan::AnalysisConfig c;
    c.segment.method = chan::SegmentMethod::Heuristic;
    c.segment.startBreak = chan::SegmentStartBreak::Stroke;
    cases.push_back({"heuristic-stroke-break", c, 600});
  }

  int totalPreviews = 0;
  for (const CaseCfg &tc : cases)
  {
    chan::Series full = chan::Series::FromRaw(tc.bars, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME);
    chan::LiveSession session(tc.config);

    for (int i = 0; i < tc.bars; ++i)
    {
      std::size_t idx = static_cast<std::size_t>(i);
      session.PushClosedBar(full.high[idx], full.low[idx], full.close[idx], full.volume[idx]);
      CHECK(session.Size() == i + 1);

      // 每隔若干根执行正常波动、极端拉升与极端砸盘三次只读预览
      if (i >= 45 && (i % 137 == 0 || i == tc.bars - 2))
      {
        chan::FamilyAnalysis beforeClosed = session.BuildClosed();
        float bh = full.high[idx], bl = full.low[idx], bc = full.close[idx], bv = full.volume[idx];
        struct OpenBar { float h, l, c, v; };
        OpenBar probes[3] = {
            {bh * 1.005f, bl * 0.995f, bc, bv},
            {bh * 1.25f, bl * 1.02f, bh * 1.22f, bv * 3.0f},
            {bh * 0.98f, bl * 0.75f, bl * 0.78f, bv * 3.0f},
        };
        for (const OpenBar &ob : probes)
        {
          float clampedC = std::min(std::max(ob.c, ob.l), ob.h);
          chan::FamilyAnalysis preview = session.PreviewOpenBar(ob.h, ob.l, clampedC, ob.v);
          chan::Series extended = session.ClosedSeries();
          extended.high.push_back(ob.h);
          extended.low.push_back(ob.l);
          extended.close.push_back(clampedC);
          extended.volume.push_back(ob.v);
          chan::FamilyAnalysis expected = chan::AnalyzeFamily(extended, tc.config);
          bool previewOk = SameFamilyFull(preview, expected);
          if (!previewOk) std::printf("  LiveSession preview mismatch: %s bar=%d\n", tc.name, i);
          CHECK(previewOk);
          ++totalPreviews;
        }
        chan::FamilyAnalysis afterClosed = session.BuildClosed();
        CHECK(SameFamilyFull(beforeClosed, afterClosed));
      }
    }

    chan::FamilyAnalysis closedFinal = session.BuildClosed();
    chan::FamilyAnalysis batchFinal = chan::AnalyzeFamily(full, tc.config);
    bool finalOk = SameFamilyFull(closedFinal, batchFinal);
    if (!finalOk) std::printf("  LiveSession final mismatch: %s\n", tc.name);
    CHECK(finalOk);
  }
  CHECK(totalPreviews >= 45);
}

// 第17/18课：CenterStream::UpdateScoped 增量检查点续算与全量重建等价且满足严格前缀因果性
TEST(CenterStreamUpdateScopedCheckpointMatchesBatchAndIsCausal)
{
  chan::Series s = chan::Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME);
  std::vector<chan::Fractal> fractals = chan::DetectFractals(chan::MergeBars(s));
  int stepsChecked = 0;
  int causalCentersChecked = 0;

  for (chan::SegmentMethod method : {chan::SegmentMethod::Feature, chan::SegmentMethod::Heuristic})
  {
    chan::LevelConfig lc;
    lc.analysis.segment.method = method;
    lc.analysis.center.strokeFormation = chan::CenterFormation::Segment;

    // 先跑出全量基准中枢，供前缀因果校验
    std::vector<chan::Pivot> allStrokes = chan::StrokePivots(chan::BuildStrokeEnds(fractals, lc, &s));
    std::vector<chan::Pivot> allSegments = chan::SegmentPivots(allStrokes, lc.analysis.segment);
    std::vector<chan::Center> allCenters = chan::BuildCentersInSegments(allStrokes, allSegments);
    REQUIRE(!allCenters.empty());

    chan::StrokeStream strokeStream(fractals, lc, &s);
    chan::SegmentStream segStream(lc.analysis.segment);
    chan::CenterStream incCenters;
    std::vector<chan::Pivot> strokePivots;

    for (std::size_t k = 0; k < fractals.size(); ++k)
    {
      int dirty = strokeStream.Add(k);
      if (dirty < 0) continue;
      std::vector<chan::Pivot> cur = chan::StrokePivots(strokeStream.Ends());
      std::size_t from = strokePivots.empty() ? 0 : static_cast<std::size_t>(dirty);
      strokePivots = std::move(cur);
      segStream.Update(strokePivots, from);

      std::size_t strokeFinal = strokeStream.FinalCount();
      std::size_t segFinal = segStream.FinalCount(strokeFinal);
      int finalBar = segFinal >= 2 ? segStream.Pivots()[segFinal - 1].index : -1;
      auto scopes = chan::CenterScopes(strokePivots, segStream.Pivots());
      for (auto &scope : scopes)
        if (scope.closed) scope.boundary = segStream.HorizonAfter(scope.segment + 1);

      incCenters.UpdateScoped(strokePivots, scopes, from, finalBar);

      // 与同一步空状态全量重建比对
      chan::CenterStream batchCenters;
      batchCenters.UpdateScoped(strokePivots, scopes, finalBar);
      REQUIRE(incCenters.Centers().size() == batchCenters.Centers().size());
      for (std::size_t i = 0; i < batchCenters.Centers().size(); ++i)
        CHECK(SameCenterEng(incCenters.Centers()[i], batchCenters.Centers()[i]));
      std::size_t incFinal = incCenters.FinalCount(strokeFinal);
      std::size_t batchFinal = batchCenters.FinalCount(strokeFinal);
      CHECK(incFinal == batchFinal);

      // 严格前缀因果：已定型中枢与全量结果逐字段一致
      for (std::size_t i = 0; i < incFinal; ++i)
      {
        REQUIRE(i < allCenters.size());
        CHECK(SameCenterEng(incCenters.Centers()[i], allCenters[i]));
        ++causalCentersChecked;
      }
      ++stepsChecked;
    }
  }
  CHECK(stepsChecked > 200);
  CHECK(causalCentersChecked > 200);
}
