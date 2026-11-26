#include "migration/legacy_config.h"
// 形态层不变量（第62/65/67/71课）：与实现细节无关的长期规格。
#include "check.h"
#include "sse_data.h"
#include "core/morphology.h"

#include <algorithm>

using namespace chan;

namespace
{
Series Sse()
{
  return Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW);
}

bool Alternates(const std::vector<Pivot> &p)
{
  for (std::size_t i = 1; i < p.size(); i++)
    if (p[i].kind == p[i - 1].kind || p[i].index <= p[i - 1].index) return false;
  return true;
}

bool PriceProgresses(const std::vector<Pivot> &p)
{
  for (std::size_t i = 1; i < p.size(); i++)
  {
    bool up = p[i - 1].kind == Kind::Bottom;
    if (up ? p[i].Price() <= p[i - 1].Price() : p[i].Price() >= p[i - 1].Price()) return false;
  }
  return true;
}
}  // namespace

TEST(MergedBarsHaveNoInclusion)
{
  std::vector<MergedBar> b = MergeBars(Sse());
  for (std::size_t i = 1; i < b.size(); i++)
  {
    bool inc = (b[i].high <= b[i - 1].high && b[i].low >= b[i - 1].low) ||
               (b[i].high >= b[i - 1].high && b[i].low <= b[i - 1].low);
    CHECK(!inc);
    CHECK(b[i].first == b[i - 1].last + 1);
  }
}

TEST(FractalsAlternateAndAreCausal)
{
  Series s = Sse();
  std::vector<Fractal> full = DetectFractals(MergeBars(s));
  for (std::size_t i = 1; i < full.size(); i++) CHECK(full[i].kind != full[i - 1].kind);
  // 任意前缀 [0,t] 的分型 = 全量分型中 confirmedAt<=t 的那一段
  for (int t = 40; t < s.Size(); t += 53)
  {
    Series p;
    p.high.assign(s.high.begin(), s.high.begin() + t + 1);
    p.low.assign(s.low.begin(), s.low.begin() + t + 1);
    std::vector<Fractal> pre = DetectFractals(MergeBars(p));
    std::size_t k = 0;
    while (k < full.size() && full[k].confirmedAt <= t) k++;
    REQUIRE(pre.size() == k);
    for (std::size_t i = 0; i < k; i++) CHECK(pre[i].index == full[i].index && pre[i].confirmedAt == full[i].confirmedAt);
  }
}

TEST(PivotsAlternateAndProgress)
{
  std::vector<Fractal> f = DetectFractals(MergeBars(Sse()));
  for (const auto &c : CommonConfigs())
  {
    std::vector<Pivot> p = BuildPivots(f, c);
    CHECK(p.size() >= 2);
    CHECK(Alternates(p));
    CHECK(PriceProgresses(p));
    if (c.level == CenterUnit::Segment)
    {
      // 线段端点是笔端点的子集（第67课），且级别更高
      LevelConfig sc = c;
      sc.level = CenterUnit::Stroke;
      std::vector<Pivot> strokes = BuildPivots(f, sc);
      CHECK(p.size() < strokes.size());
      for (const Pivot &x : p)
        CHECK(std::any_of(strokes.begin(), strokes.end(), [&](const Pivot &y) { return y.index == x.index && y.kind == x.kind; }));
    }
  }
}

// 第62课：向下笔的底须低于起点顶的低点；czsc 笔另否决分型K线互相包含（ab_include）
TEST(StrokeRules)
{
  auto frac = [](Kind k, int i, float h, float l) { Fractal f; f.kind = k; f.index = i; f.merged = i; f.high = h; f.low = l; return f; };
  std::vector<Fractal> f = {frac(Kind::Top, 0, 100, 96), frac(Kind::Bottom, 4, 99, 97), frac(Kind::Top, 8, 105, 101),
                            frac(Kind::Bottom, 12, 95, 90)};
  std::vector<Fractal> e = BuildStrokeEnds(f, LevelConfig{});
  REQUIRE(e.size() == 2);
  CHECK(e[0].index == 8 && e[1].index == 12);

  std::vector<Fractal> g = {frac(Kind::Bottom, 0, 10, 8), frac(Kind::Top, 4, 20, 7), frac(Kind::Bottom, 8, 12, 6),
                            frac(Kind::Top, 12, 18, 14)};
  LevelConfig czsc;
  czsc.analysis.stroke.rule = StrokeRule::Czsc;
  CHECK(BuildStrokeEnds(g, LevelConfig{}).size() == 4);
  std::vector<Fractal> ce = BuildStrokeEnds(g, czsc);
  REQUIRE(ce.size() == 2);
  CHECK(ce[0].index == 8 && ce[1].index == 12);
}

TEST(CommunityStrokeBoundaries)
{
  auto pair = [](int merged, int raw, float topHigh = 20, float topLow = 15) {
    Fractal a, b;
    a.kind = Kind::Bottom; a.index = 1; a.merged = 1; a.low = 8; a.high = 10;
    b.kind = Kind::Top; b.index = 1 + raw; b.merged = 1 + merged; b.high = topHigh; b.low = topLow;
    return std::vector<Fractal>{a, b};
  };
  LevelConfig four = *migration::MapLegacyConfig(3), fractal = *migration::MapLegacyConfig(4);
  // 原始极值含两端4根，合并分型不共用K线；没有独立合并K线仍允许。
  CHECK(BuildStrokeEnds(pair(3, 3), four).size() == 2);
  CHECK(BuildStrokeEnds(pair(3, 3), LevelConfig{}).size() == 1);
  CHECK(BuildStrokeEnds(pair(3, 3), *migration::MapLegacyConfig(1)).size() == 1);
  CHECK(BuildStrokeEnds(pair(2, 9), four).size() == 1);
  CHECK(BuildStrokeEnds(pair(3, 2), four).size() == 1);
  CHECK(BuildStrokeEnds(pair(4, 4), four).size() == 2);
  // 分型笔允许共用分型K线，无最小跨度；只按顶底极值判断。
  CHECK(BuildStrokeEnds(pair(2, 2, 9, 7), fractal).size() == 2);
  CHECK(BuildStrokeEnds(pair(2, 2, 8, 7), fractal).size() == 1);
  auto f = pair(2, 2);
  Fractal c = f[0]; c.index = 5; c.merged = 5; c.low = 6;
  f.push_back(c);
  auto ends = BuildStrokeEnds(f, fractal);
  REQUIRE(ends.size() == 3);
  CHECK(ends[0].index == 1 && ends[1].index == 3 && ends[2].index == 5);
}

// 第71课：假设转折点前后第一、二元素不做包含，包含按原线段方向；第二元素包含第一元素时，
// 第三元素整体回落即成分型（指南特例一）
TEST(SegmentFeatureTurnNotMerged)
{
  auto pivots = [](std::vector<float> prices) {
    std::vector<Pivot> out;
    for (std::size_t i = 0; i < prices.size(); ++i)
    {
      Pivot p; p.index = static_cast<int>(i);
      p.kind = i % 2 == 0 ? Kind::Bottom : Kind::Top;
      p.high = p.low = prices[i];
      out.push_back(p);
    }
    return out;
  };
  auto indexes = [](const std::vector<Pivot> &ends) {
    std::vector<int> out;
    for (const auto &p : ends) out.push_back(p.index);
    return out;
  };
  auto deep = SegmentPivotsFeature(pivots({0,10,5,15,7,18,6,20,4,14,3,13,2}));
  REQUIRE(deep.size() >= 2);
  CHECK(deep[1].index == 7 && deep[1].firstFeatureIndex == 7);
  // 上证3分钟（2025-09-29起）：3828后下跌一笔包含其前特征元素，连续合并会吞掉3755、3828两个分界点
  auto sse = pivots({3835,3858,3780,3796,3762,3782,3755,3823,3806,3828,3800,3812,3790,3802,3740,3770,3750,3822,
                     3786,3812,3790,3802,3720,3740,3700,3730,3675,3700});
  CHECK((indexes(SegmentPivotsFeature(sse)) == std::vector<int>{1, 6, 9, 14, 17}));
  SegmentStream stream({SegmentMethod::Feature});
  for (std::size_t n = 4; n <= sse.size(); ++n)
  {
    std::vector<Pivot> prefix(sse.begin(), sse.begin() + n);
    stream.Update(prefix, n - 1);
    CHECK(indexes(stream.Pivots()) == indexes(SegmentPivotsFeature(prefix)));
  }
}

// 已确认起点被一笔破坏（指南9.1）：下跌段止于5(60)，5→8上涨三笔，8→9一笔跌破60，10再破8
TEST(SegmentStartBreakModes)
{
  std::vector<float> prices{100,80,90,70,85,60,75,65,95,50,99,70,80,60,75};
  std::vector<Pivot> s;
  for (std::size_t i = 0; i < prices.size(); ++i)
  {
    Pivot p; p.index = static_cast<int>(i);
    p.kind = i % 2 == 0 ? Kind::Top : Kind::Bottom;
    p.high = p.low = prices[i];
    s.push_back(p);
  }
  auto run = [&](SegmentConfig config) {
    std::vector<int> out;
    for (const auto &p : SegmentPivots(s, config)) out.push_back(p.index);
    SegmentStream stream(config);
    for (std::size_t n = 4; n <= s.size(); ++n)
    {
      std::vector<Pivot> prefix(s.begin(), s.begin() + n);
      stream.Update(prefix, n - 1);
      auto batch = SegmentPivots(prefix, config);
      CHECK(stream.Pivots().size() == batch.size());
      for (std::size_t i = 0; i < batch.size() && i < stream.Pivots().size(); ++i)
        CHECK(stream.Pivots()[i].index == batch[i].index);
    }
    return out;
  };
  using M = SegmentMethod;
  using B = SegmentStartBreak;
  CHECK((run({M::Feature, B::Keep}) == std::vector<int>{0, 5, 10}));      // 方法B：50留在上涨段内
  CHECK((run({M::Feature, B::Revise}) == std::vector<int>{0, 9}));        // 方法A：前段延伸到50
  CHECK((run({M::Feature, B::Stroke}) == std::vector<int>{0, 5, 8, 9}));  // 方法C：8→9一笔成段
  CHECK((run({M::Heuristic, B::Keep}) == std::vector<int>{0, 5, 10, 13}));
  CHECK((run({M::Heuristic, B::Revise}) == std::vector<int>{0, 9, 12}));
  CHECK((run({M::Heuristic, B::Stroke}) == std::vector<int>{0, 5, 8, 9, 12}));
}

// featureMerged：三根包含特征笔；社区投影不改变第67/71课极值判定（方案a）。
TEST(SegmentMergedBoundaryExamples)
{
  auto pivots = [](std::vector<float> prices, bool mirror) {
    std::vector<Pivot> out;
    for (std::size_t i = 0; i < prices.size(); ++i)
    {
      Pivot p; p.index = static_cast<int>(i);
      p.kind = (i % 2 == 0) != mirror ? Kind::Bottom : Kind::Top;
      p.high = p.low = mirror ? -prices[i] : prices[i];
      out.push_back(p);
    }
    return out;
  };
  for (bool mirror : {false, true})
  {
    for (int test = 0; test < 3; ++test)
    {
      std::vector<float> prices = test == 0
        ? std::vector<float>{0,10,5,15,7,18,6,20,4,14,3,13,2}
        : std::vector<float>{0,10,5,15,7,20,4,18,8,14,3,13,2};
      if (test == 2) prices[7] = 20; // 等值极值沿用后一笔
      auto s = pivots(prices, mirror);
      auto ends = SegmentPivotsFeature(s, SegmentMethod::FeatureMerged);
      REQUIRE(ends.size() >= 2);
      const auto &p = ends[1];
      CHECK(p.index == (test == 1 ? 5 : 7));
      CHECK(p.firstFeatureIndex == 3 && p.lastFeatureIndex == 7);
      for (int digit = 0; digit < 3; ++digit)
      {
        auto config = *migration::MapLegacyConfig(1100 + digit * 10000);
        CHECK(DisplayPivotIndex(p, config) == (digit == 0 ? p.index : digit == 1 ? 3 : 7));
      }
      // 从非极值首笔开始重算会被组内更高/低点破坏；投影仍保留3，不偷偷回退到极值。
      SegmentStream stream({SegmentMethod::FeatureMerged});
      for (std::size_t n = 4; n <= s.size(); ++n)
      {
        std::vector<Pivot> prefix(s.begin(), s.begin() + n);
        stream.Update(prefix, n - 1);
        auto batch = SegmentPivotsFeature(prefix, SegmentMethod::FeatureMerged);
        REQUIRE(stream.Pivots().size() == batch.size());
        for (std::size_t i = 0; i < batch.size(); ++i)
          CHECK(stream.Pivots()[i].index == batch[i].index &&
                stream.Pivots()[i].firstFeatureIndex == batch[i].firstFeatureIndex &&
                stream.Pivots()[i].lastFeatureIndex == batch[i].lastFeatureIndex);
      }
    }
    // 无包含时三种输出位置相同。
    auto plain = SegmentPivotsFeature(pivots({0,10,5,15,7,12,4,11,3}, mirror), SegmentMethod::FeatureMerged);
    REQUIRE(plain.size() >= 2);
    CHECK(plain[1].index == plain[1].firstFeatureIndex && plain[1].index == plain[1].lastFeatureIndex);
    // 缺口确认从真实极值7开始，不从显示首笔3开始；新极值则撤销该候选。
    auto gap = pivots({0,10,5,15,12,18,11,20,10,14,3,13,6,14,5,13}, mirror);
    auto confirmed = SegmentPivotsFeature(gap, SegmentMethod::FeatureMerged);
    REQUIRE(confirmed.size() >= 2);
    CHECK(confirmed[1].index == 7 && confirmed[1].firstFeatureIndex == 3 && confirmed[1].lastFeatureIndex == 7);
    gap[9].high = gap[9].low = mirror ? -21 : 21;
    auto invalidated = SegmentPivotsFeature(gap, SegmentMethod::FeatureMerged);
    CHECK(invalidated.size() < 2 || invalidated[1].index != 7);
  }
}

TEST(BoundedStrokesUseMergedEnvelopeAndAlwaysExtendTail)
{
  for (int mirror : {1, -1})
  {
    auto frac = [&](Kind kind, int i, float h, float l) {
      Fractal f; f.kind = mirror == 1 ? kind : Opposite(kind); f.index = f.merged = i;
      f.high = mirror == 1 ? h : -l; f.low = mirror == 1 ? l : -h; f.confirmedAt = i + 1; return f;
    };
    auto raw = [&](int n) { Series s; for (int i=0; i<n; ++i) { s.high.push_back(mirror == 1 ? 3+2*i : -(1+2*i)); s.low.push_back(mirror == 1 ? 1+2*i : -(3+2*i)); } return s; };
    auto set = [&](Series &s, int i, float h, float l) { s.high[i] = mirror == 1 ? h : -l; s.low[i] = mirror == 1 ? l : -h; };
    for (int stroke = 0; stroke <= 4; ++stroke)
    {
      auto bounded = *migration::MapLegacyConfig(1000000 + stroke);
      auto allowed = *migration::MapLegacyConfig(stroke);
      auto s = raw(10); set(s,0,3,1); set(s,8,20,18);
      std::vector<Fractal> f{frac(Kind::Bottom,0,3,1),frac(Kind::Top,8,20,18)};
      set(s,4,10,0); // 向上包含丢弃低影线，不能强造已确认分型。
      CHECK(BuildStrokeEnds(f,allowed,&s).size() == 2);
      CHECK(BuildStrokeEnds(f,bounded,&s).size() == 2);
      set(s,4,8,0); // 非包含合并K线低于起点，阻止反向成笔。
      CHECK(BuildStrokeEnds(f,bounded,&s).size() == 1);
      set(s,4,21,9); // 未形成可用顶分型的高影线。
      CHECK(BuildStrokeEnds(f,bounded,&s).size() == 1);
      set(s,4,20,1); // 等于两端极值允许。
      CHECK(BuildStrokeEnds(f,bounded,&s).size() == 2);
      set(s,8,20,0); // 端点原始影线被向上包含处理舍弃。
      CHECK(BuildStrokeEnds(f,bounded,&s).size() == 2);
    }
    auto s = raw(16);
    s.high.assign(16,mirror == 1 ? 10 : -4); s.low.assign(16,mirror == 1 ? 4 : -10);
    set(s,0,3,1); set(s,4,15,12); set(s,6,2,0); set(s,10,20,18); set(s,14,0,-1);
    std::vector<Fractal> f{frac(Kind::Bottom,0,3,1),frac(Kind::Top,4,15,12),frac(Kind::Bottom,6,2,0),
      frac(Kind::Top,10,20,18),frac(Kind::Bottom,14,0,-1)};
    // 第6根分型跨度不足被跳过；第10根同型延伸不能冻结，旧尾部包络被破则退回。
    auto e = BuildStrokeEnds(f,*migration::MapLegacyConfig(1000000),&s);
    REQUIRE(e.size() == 3);
    CHECK(e[0].index == 6 && e[1].index == 10 && e[2].index == 14);
  }
  CHECK(!migration::MapLegacyConfig(1000010).has_value());
  CHECK(!migration::MapLegacyConfig(1001114).has_value());
  CHECK(migration::LegacyCode(*migration::MapLegacyConfig(1001104)) == 1001104);
}

TEST(BoundedStrokesSseAlwaysStayInsideBothEndpoints)
{
  auto s = Series::FromRaw(SSE_DAILY_COUNT,SSE_DAILY_HIGH,SSE_DAILY_LOW);
  auto bars = MergeBars(s);
  auto f = DetectFractals(bars);
  for (int stroke = 0; stroke <= 4; ++stroke)
  {
    auto c = *migration::MapLegacyConfig(1000000 + stroke);
    auto ends = BuildStrokeEnds(StrokeInputs(f,s,c),c,&s);
    CHECK(ends.size() > 2);
    for (std::size_t k = 1; k < ends.size(); ++k)
    {
      CHECK(ends[k].kind != ends[k-1].kind && ends[k].index > ends[k-1].index);
      float top = ends[k].kind == Kind::Top ? ends[k].high : ends[k-1].high;
      float bottom = ends[k].kind == Kind::Bottom ? ends[k].low : ends[k-1].low;
      if (ends[k].extensionOnly) { CHECK(k+1 == ends.size()); continue; }
      for (const auto &bar : bars)
        if (bar.last >= ends[k-1].index && bar.first <= ends[k].index)
          CHECK(bar.high <= top && bar.low >= bottom);
    }
  }
}


// 独立按文档检查成笔规则，不调用实现中的ValidStroke；候选与已确认端点分开验收。
TEST(AllLegalConfigurationsCannotFreezeEligibleOppositeStroke)
{
  auto s = Sse();
  auto bars = MergeBars(s);
  auto f = DetectFractals(bars);
  int configurations = 0, eligible = 0, extended = 0;
  for (int million=0; million<=1; ++million)
    for (int scope=0; scope<=1; ++scope)
      for (int boundary=0; boundary<=2; ++boundary)
        for (int method=0; method<=1; ++method)
          for (int unit=0; unit<=1; ++unit)
            for (int end=0; end<=1; ++end)
              for (int stroke=0; stroke<=4; ++stroke)
              {
                auto c = migration::MapLegacyConfig(million*1000000+scope*100000+boundary*10000+method*1000+unit*100+end*10+stroke);
                if (!c) continue;
                ++configurations;
                auto input = StrokeInputs(f,s,*c);
                StrokeStream stream(input,*c,&s);
                std::vector<Fractal> confirmed;
                for (std::size_t k=0; k<input.size(); ++k)
                {
                  auto before = confirmed;
                  bool mustForm = false, mustExtend = false;
                  if (!before.empty() && !input[k].extensionOnly)
                  {
                    const auto &a = before.back(), &b = input[k];
                    int merged = b.merged-a.merged, raw = b.index-a.index;
                    bool span = stroke==4 || (stroke==0 ? merged>=4 : merged>=3 && (stroke==1 ? raw>=4 : stroke==3 ? raw>=3 : true));
                    bool progress = stroke==4 ? (a.kind==Kind::Bottom ? b.high>a.low : a.high>b.low) :
                      (a.kind==Kind::Bottom ? b.high>a.high : b.low<a.low);
                    bool nested = stroke==2 && ((a.high>b.high && a.low<b.low) || (a.high<b.high && a.low>b.low));
                    bool envelope = true;
                    float top = a.kind==Kind::Top ? a.high : b.high;
                    float bottom = a.kind==Kind::Bottom ? a.low : b.low;
                    if (million)
                      for (const auto &bar : bars)
                        if (bar.last>=a.index && bar.first<=b.index && (bar.high>top || bar.low<bottom)) envelope=false;
                    mustForm = a.kind!=b.kind && span && progress && !nested && envelope;
                    mustExtend = end==0 && a.kind==b.kind && (a.kind==Kind::Top ? b.high>=a.high : b.low<=a.low);
                  }
                  int dirty = stream.Add(k);
                  if (!input[k].extensionOnly && dirty>=0) confirmed = stream.Ends();
                  if (mustForm) { ++eligible; CHECK(stream.Ends().size()==before.size()+1); CHECK(stream.Ends().back().index==input[k].index); }
                  if (mustExtend)
                  {
                    ++extended;
                    // 同型延伸先执行；入笔包络被破时仅重建受影响尾部。
                    bool invalidIncoming=false;
                    if (million && before.size()>=2)
                    {
                      const auto &start=before[before.size()-2], &end=input[k];
                      float top=start.kind==Kind::Top ? start.high : end.high;
                      float bottom=start.kind==Kind::Bottom ? start.low : end.low;
                      for (const auto &bar:bars)
                        if (bar.last>=start.index && bar.first<=end.index && (bar.high>top || bar.low<bottom)) invalidIncoming=true;
                    }
                    if (!invalidIncoming) CHECK(stream.Ends().back().index==input[k].index);
                    else CHECK(stream.Ends().front().index<=before.front().index);
                  }
                }
              }
  CHECK(configurations==160);
  CHECK(eligible>10000 && extended>1000);
}

TEST(BoundedSsePrefixesShowPendingExtensionThenConfirmedFractal)
{
  for (int n : {160,166,170,175,200,240,SSE_DAILY_COUNT})
  {
    auto s = Series::FromRaw(n,SSE_DAILY_HIGH,SSE_DAILY_LOW);
    auto c = *migration::MapLegacyConfig(1000000);
    auto f = DetectFractals(MergeBars(s));
    auto e = BuildStrokeEnds(StrokeInputs(f,s,c),c,&s);
    REQUIRE(!e.empty());
    if (n>=170) CHECK(e.back().index>157);
    if (n==170) { CHECK(e.back().index==169); CHECK(e.back().extensionOnly); }
    if (n==175) { CHECK(e.back().index==174); CHECK(e.back().extensionOnly); }
    if (n==SSE_DAILY_COUNT)
    {
      auto base = BuildStrokeEnds(f,LevelConfig{},&s);
      CHECK(e.size()*2>=base.size());
      CHECK(e.back().index==base.back().index);
    }
  }
}


TEST(BoundedPendingExtensionIsSymmetricAndCannotFormStroke)
{
  for (int mirror : {1,-1})
  {
    auto s = Series::FromRaw(SSE_DAILY_COUNT,SSE_DAILY_HIGH,SSE_DAILY_LOW);
    if (mirror<0)
      for (int i=0; i<s.Size(); ++i) { float h=s.high[i]; s.high[i]=-s.low[i]; s.low[i]=-h; }
    auto c = *migration::MapLegacyConfig(1000000);
    auto input = StrokeInputs(DetectFractals(MergeBars(s)),s,c);
    StrokeStream stream(input,c,&s);
    int candidates = 0;
    for (std::size_t k=0; k<input.size(); ++k)
    {
      auto before=stream.Ends();
      int dirty=stream.Add(k);
      if (!input[k].extensionOnly) continue;
      CHECK(stream.Ends().size()==before.size());
      if (dirty>=0)
      {
        ++candidates;
        REQUIRE(!before.empty());
        CHECK(stream.Ends().back().kind==before.back().kind);
        CHECK(stream.Ends().back().extensionOnly);
        auto pivots = StrokePivots(stream.Ends());
        if (stream.Ends().size()<2) CHECK(pivots.empty());
        else CHECK(pivots.back().fractalAt==-1 && pivots.back().extensionOnly);
      }
    }
    CHECK(candidates>100);
  }
}

// 负对照：9846686严格笔在第127/175根清空链头，首点变174B。
TEST(BoundedHistorySurvivesEveryPrefixAndEvery300BarWindow)
{
  auto s=Sse();
  auto f=DetectFractals(MergeBars(s));
  int combinations=0;
  for (int gap=0;gap<3;++gap) for (int rule=0;rule<5;++rule)
  {
    if (gap && rule==4) continue;
    ++combinations;
    LevelConfig config;
    config.analysis.stroke.rule=static_cast<StrokeRule>(rule);
    config.analysis.stroke.gap=static_cast<GapRule>(gap);
    auto baseline=BuildStrokeEnds(f,config,&s);
    config.analysis.stroke.endpoint=StrokeEnd::Bounded;
    auto input=StrokeInputs(f,s,config);
    StrokeStream stream(input,config,&s);
    int first=-1;
    std::vector<Fractal> head;
    for (std::size_t k=0;k<input.size();++k)
    {
      stream.Add(k);
      if (input[k].confirmedAt<100) continue;
      const auto &ends=stream.Ends();
      REQUIRE(ends.size()>=4);
      CHECK(ends.front().index<=30);
      if (first<0) { first=ends.front().index; head.assign(ends.begin(),ends.begin()+4); }
      CHECK(ends.front().index==first);
      for (int i=0;i<4;++i) CHECK(ends[i].index==head[i].index);
      if (!gap && rule==0 && input[k].confirmedAt==127 && !input[k].extensionOnly)
      {
        REQUIRE(ends.size()==10);
        CHECK(ends[8].index==105 && ends[9].index==119);
      }
    }
    const auto &ends=stream.Ends();
    for (int start=0;start+300<=s.Size();++start)
    {
      bool ordinary=false,bounded=false;
      for (std::size_t k=1;k<baseline.size();++k)
        if (baseline[k-1].index>=start && baseline[k].index<start+300) ordinary=true;
      for (std::size_t k=1;k<ends.size();++k)
        if (ends[k-1].index>=start && ends[k].index<start+300) bounded=true;
      if (ordinary) CHECK(bounded);
    }
  }
  CHECK(combinations==13);
  for (int n:{128,160,176,240})
  {
    auto prefix=Series::FromRaw(n,SSE_DAILY_HIGH,SSE_DAILY_LOW);
    LevelConfig config;config.analysis.stroke.endpoint=StrokeEnd::Bounded;
    auto input=StrokeInputs(DetectFractals(MergeBars(prefix)),prefix,config);
    auto ends=BuildStrokeEnds(input,config,&prefix);
    REQUIRE(ends.size()>=10);
    CHECK(ends.front().index==10);
    if (n==128) { CHECK(ends.size()==10); CHECK(ends.back().index==119); }
    if (n==160) CHECK(ends.size()==13);
    if (n==176) { CHECK(ends[9].index==119); CHECK(ends[10].index==174); }
  }
}

// 已确认的线段分界点不被其后一笔回改（第64/67/71课，小级别服从大级别）；缺口第二种情况中
// 再创新极值的那一笔可作反向特征分型第三元素。两例分别取自创业板指30分钟与科创50日线。
TEST(SegmentConfirmedBoundaryIsNotRevertedByStroke)
{
  auto run = [](std::vector<float> prices, bool topFirst) {
    std::vector<Pivot> s;
    for (std::size_t i = 0; i < prices.size(); ++i)
    {
      Pivot p; p.index = static_cast<int>(i);
      p.kind = (i % 2 == 0) == topFirst ? Kind::Top : Kind::Bottom;
      p.high = p.low = prices[i];
      s.push_back(p);
    }
    std::vector<int> out;
    for (const auto &p : SegmentPivotsFeature(s)) out.push_back(p.index);
    // 增量续算与批量一致
    SegmentStream stream({SegmentMethod::Feature});
    for (std::size_t n = 4; n <= s.size(); ++n)
    {
      std::vector<Pivot> prefix(s.begin(), s.begin() + n);
      stream.Update(prefix, n - 1);
      auto batch = SegmentPivotsFeature(prefix);
      CHECK(stream.Pivots().size() == batch.size());
      for (std::size_t i = 0; i < batch.size() && i < stream.Pivots().size(); ++i)
        CHECK(stream.Pivots()[i].index == batch[i].index);
    }
    return out;
  };
  // 无缺口：下跌段止于60；向上三笔到95后一笔跌破60，不回改，上涨段止于95
  auto a = run({100,80,90,70,85,60,75,65,95,50,58,40,48,35}, true);
  CHECK((a == std::vector<int>{0, 5, 8}));
  // 有缺口：1270由1580→1400→1495→1250的反向顶分型确认；1250跌破1270后上涨段止于1580
  auto b = run({1590,1405,1500,1270,1355,1285,1580,1400,1495,1250,2255,2000,2200,1900}, true);
  REQUIRE(b.size() >= 4);
  CHECK(b[1] == 3 && b[2] == 6 && b[3] == 9);
  // 深证成指3分钟：17处缺口分型未确认也未被破，21处较高的底分型不能结束下跌段（终点须为段内极值）
  auto c = run({12486,12265,12385,12275,12330,12235,12255,12110,12160,11713,11905,11715,11970,11814,
                11995,11720,11806,11687,11865,11736,11890,11732,11800,11750,11935,11700,11910,11740}, true);
  // 第71课不合并转折两侧：14起下跌三笔至17，第二元素包含第一元素，第三元素抬高即止于17
  CHECK((c == std::vector<int>{0, 9, 14, 17}));
  // 同例若15处先跌破9处低点：下跌段延续；第71课第二元素不与第一元素合并，17（段内最低）后
  // 第三元素整体抬高即成底分型，下跌段止于17（旧连续合并口径把17前后合并而无法结束）
  auto d = run({12486,12265,12385,12275,12330,12235,12255,12110,12160,11713,11905,11715,11970,11814,
                11995,11700,11806,11687,11865,11736,11890,11732,11800,11750,11935,11700,11910,11740}, true);
  CHECK((d == std::vector<int>{0, 17}));
  // 启发式同口径
  auto heuristic = [](std::vector<float> prices) {
    std::vector<Pivot> s;
    for (std::size_t i = 0; i < prices.size(); ++i)
    {
      Pivot p; p.index = static_cast<int>(i);
      p.kind = i % 2 == 0 ? Kind::Top : Kind::Bottom;
      p.high = p.low = prices[i];
      s.push_back(p);
    }
    std::vector<int> out;
    for (const auto &p : SegmentPivotsHeuristic(s)) out.push_back(p.index);
    return out;
  };
  CHECK((heuristic({100,80,90,70,85,60,75,65,95,50,58,40,48,35}) == std::vector<int>{0, 5, 8, 13}));
  CHECK((heuristic({1590,1405,1500,1270,1355,1285,1580,1400,1495,1250,2255,2000,2200,1900}) == std::vector<int>{0, 3, 6, 9, 12}));
}

namespace
{
bool SameFeatureSpan(const FeatureSpan &a, const FeatureSpan &b)
{
  return a.startPivot == b.startPivot && a.endPivot == b.endPivot && a.startBar == b.startBar &&
         a.endBar == b.endBar && a.high == b.high && a.low == b.low;
}

bool SameEvidence(const SegmentEvidence &a, const SegmentEvidence &b)
{
  return a.segmentPivot == b.segmentPivot && a.pivotBar == b.pivotBar && a.direction == b.direction &&
         a.reason == b.reason && a.hasGap == b.hasGap && a.reverseConfirmBar == b.reverseConfirmBar &&
         SameFeatureSpan(a.e1, b.e1) && SameFeatureSpan(a.e2, b.e2) && SameFeatureSpan(a.e3, b.e3);
}

bool ValidFeatureSpan(const FeatureSpan &s)
{
  return s.startPivot >= 0 && s.endPivot >= s.startPivot && s.startBar >= 0 && s.endBar >= s.startBar &&
         s.high >= s.low;
}
}  // namespace

// 第67/71课：特征序列转折证据（无缺口、有缺口反向分型确认、起点被破保留、启发式）及增量/批量一致性
TEST(SegmentEvidencesCoverAllReasonsAndMatchIncremental)
{
  auto makePivots = [](std::vector<float> prices, bool topFirst) {
    std::vector<Pivot> out;
    for (std::size_t i = 0; i < prices.size(); ++i)
    {
      Pivot p;
      p.index = static_cast<int>(i) * 5;
      p.fractalAt = p.index + 1;
      p.kind = (i % 2 == 0) == topFirst ? Kind::Top : Kind::Bottom;
      p.high = p.low = prices[i];
      out.push_back(p);
    }
    return out;
  };

  // 1. 第67课第一种情况：特征序列无缺口转折（e1/e2/e3 非空，hasGap=false）
  {
    std::vector<Pivot> strokes = makePivots({0, 10, 5, 15, 7, 12, 4, 11, 3}, false);
    SegmentStream st({SegmentMethod::Feature, SegmentStartBreak::Keep});
    st.Update(strokes, 0);
    REQUIRE(st.Pivots().size() >= 2);
    REQUIRE(!st.Evidences().empty());
    const SegmentEvidence &ev = st.Evidences()[0];
    CHECK(ev.segmentPivot == 1);
    CHECK(ev.pivotBar == st.Pivots()[1].index);
    CHECK(ev.direction == 1);
    CHECK(ev.reason == SegmentBreakReason::FeatureNoGap);
    CHECK(!ev.hasGap);
    CHECK(ev.reverseConfirmBar == -1);
    CHECK(ValidFeatureSpan(ev.e1));
    CHECK(ValidFeatureSpan(ev.e2));
    CHECK(ValidFeatureSpan(ev.e3));
  }

  // 2. 第67课第二种情况：有缺口且由反向特征序列分型确认（hasGap=true，reverseConfirmBar>=0）
  {
    std::vector<Pivot> strokes =
        makePivots({1590, 1405, 1500, 1270, 1355, 1285, 1580, 1400, 1495, 1250, 2255, 2000, 2200, 1900}, true);
    SegmentStream st({SegmentMethod::Feature, SegmentStartBreak::Keep});
    st.Update(strokes, 0);
    REQUIRE(st.Pivots().size() >= 4);
    REQUIRE(st.Evidences().size() >= 2);
    const SegmentEvidence &gapEv = st.Evidences()[0];
    CHECK(gapEv.segmentPivot == 1);
    CHECK(gapEv.pivotBar == strokes[3].index);
    CHECK(gapEv.direction == -1);
    CHECK(gapEv.reason == SegmentBreakReason::FeatureGapConfirm);
    CHECK(gapEv.hasGap);
    CHECK(gapEv.reverseConfirmBar >= strokes[3].index);
    CHECK(gapEv.reverseConfirmBar == strokes[9].fractalAt);
    CHECK(ValidFeatureSpan(gapEv.e1));
    CHECK(ValidFeatureSpan(gapEv.e2));
    CHECK(ValidFeatureSpan(gapEv.e3));
    // 紧接着 1250 跌破已确认分界点 1270：第64/71课起点被破不回改，在 1580 收段
    const SegmentEvidence &keepEv = st.Evidences()[1];
    CHECK(keepEv.segmentPivot == 2);
    CHECK(keepEv.pivotBar == strokes[6].index);
    CHECK(keepEv.direction == 1);
    CHECK(keepEv.reason == SegmentBreakReason::StartBreakKeep);
  }

  // 3. 起点被破三种模式（Keep / Revise / Stroke）证据核验
  {
    // 5(60) 为已确认分界点，向上三笔至 8(95) 后 9(50) 直接跌破 60 且尚无第三特征元素：Keep 在 8(95) 收段
    std::vector<Pivot> keepStrokes = makePivots({100, 80, 90, 70, 85, 60, 75, 65, 95, 50}, true);
    SegmentStream keepSt({SegmentMethod::Feature, SegmentStartBreak::Keep});
    keepSt.Update(keepStrokes, 0);
    bool hasKeep = false;
    for (const SegmentEvidence &ev : keepSt.Evidences())
      if (ev.reason == SegmentBreakReason::StartBreakKeep) hasKeep = true;
    CHECK(hasKeep);

    std::vector<Pivot> strokes = makePivots({100, 80, 90, 70, 85, 60, 75, 65, 95, 50, 99, 70, 80, 60, 75}, true);
    SegmentStream reviseSt({SegmentMethod::Feature, SegmentStartBreak::Revise});
    reviseSt.Update(strokes, 0);
    bool hasRevise = false;
    for (const SegmentEvidence &ev : reviseSt.Evidences())
      if (ev.reason == SegmentBreakReason::StartBreakRevise) hasRevise = true;
    CHECK(hasRevise);

    SegmentStream strokeSt({SegmentMethod::Feature, SegmentStartBreak::Stroke});
    strokeSt.Update(strokes, 0);
    bool hasStrokeBreak = false;
    for (const SegmentEvidence &ev : strokeSt.Evidences())
      if (ev.reason == SegmentBreakReason::StartBreakStroke) hasStrokeBreak = true;
    CHECK(hasStrokeBreak);
  }

  // 4. 保护点启发式确认证据（Heuristic）
  {
    std::vector<Pivot> strokes = makePivots({0, 10, 5, 15, 7, 12, 4, 11, 3}, false);
    SegmentStream st({SegmentMethod::Heuristic, SegmentStartBreak::Keep});
    st.Update(strokes, 0);
    REQUIRE(!st.Evidences().empty());
    bool hasHeuristic = false;
    for (const SegmentEvidence &ev : st.Evidences())
    {
      CHECK(ev.segmentPivot >= 1 && ev.segmentPivot < static_cast<int>(st.Pivots().size()));
      CHECK(ev.pivotBar == st.Pivots()[static_cast<std::size_t>(ev.segmentPivot)].index);
      if (ev.reason == SegmentBreakReason::Heuristic) hasHeuristic = true;
    }
    CHECK(hasHeuristic);
  }

  // 5. 上证日线真实样本：逐分型增量推进后的 Evidences() 与批量 Update(strokes, 0) 完全一致
  {
    Series s = Sse();
    std::vector<Fractal> fractals = DetectFractals(MergeBars(s));
    for (SegmentMethod method : {SegmentMethod::Feature, SegmentMethod::Heuristic, SegmentMethod::FeatureMerged})
    {
      LevelConfig lc;
      lc.analysis.segment.method = method;
      StrokeStream strokeStream(fractals, lc, &s);
      SegmentStream incSeg(lc.analysis.segment);
      std::vector<Pivot> strokePivots;
      for (std::size_t k = 0; k < fractals.size(); ++k)
      {
        int dirty = strokeStream.Add(k);
        if (dirty < 0) continue;
        std::vector<Pivot> cur = StrokePivots(strokeStream.Ends());
        std::size_t updateFrom = strokePivots.empty() ? 0 : static_cast<std::size_t>(dirty);
        strokePivots = std::move(cur);
        incSeg.Update(strokePivots, updateFrom);
      }

      SegmentStream batchSeg(lc.analysis.segment);
      batchSeg.Update(strokePivots, 0);
      REQUIRE(incSeg.Pivots().size() == batchSeg.Pivots().size());
      REQUIRE(incSeg.Evidences().size() == batchSeg.Evidences().size());
      CHECK(!batchSeg.Evidences().empty());
      for (std::size_t i = 0; i < batchSeg.Evidences().size(); ++i)
      {
        const SegmentEvidence &a = incSeg.Evidences()[i];
        const SegmentEvidence &b = batchSeg.Evidences()[i];
        if (method != SegmentMethod::FeatureMerged)
        {
          CHECK(SameEvidence(a, b));
        }
        else
        {
          // FeatureMerged 社区连续合并口径中反向分型第三元素可能随后续包含笔延伸 outer，其余全部证据字段严格一致
          CHECK(a.segmentPivot == b.segmentPivot && a.pivotBar == b.pivotBar && a.direction == b.direction &&
                a.reason == b.reason && a.hasGap == b.hasGap &&
                SameFeatureSpan(a.e1, b.e1) && SameFeatureSpan(a.e2, b.e2) && SameFeatureSpan(a.e3, b.e3));
          if (b.hasGap) CHECK(a.reverseConfirmBar >= 0 && b.reverseConfirmBar >= 0);
        }
        int sp = b.segmentPivot;
        REQUIRE(sp >= 0 && static_cast<std::size_t>(sp) < batchSeg.Pivots().size());
        CHECK(b.pivotBar == batchSeg.Pivots()[static_cast<std::size_t>(sp)].index);
      }
    }
  }
}

// 只读末端预览虚笔（纯显示投影，绝不修改核心 pivots）
TEST(ComputeVirtualTailHandlesUpDownAndNoExceedWithoutMutatingPivots)
{
  auto makeSeries = [](std::vector<float> highs, std::vector<float> lows) {
    Series s;
    s.high = std::move(highs);
    s.low = std::move(lows);
    return s;
  };

  // 空端点表或最后端点位于末根 K 线时无效
  {
    Series s = makeSeries({10, 12, 11}, {8, 9, 7});
    std::vector<Pivot> empty;
    CHECK(!ComputeVirtualTail(s, empty).valid);

    Pivot last;
    last.kind = Kind::Bottom;
    last.index = 2;
    last.high = 11;
    last.low = 7;
    std::vector<Pivot> atEnd{last};
    CHECK(!ComputeVirtualTail(s, atEnd).valid);
  }

  // 向上末端预览虚笔（末端点为底，后续出现更高高点，等值向后延伸；不修改 pivots）
  {
    Series s = makeSeries({20, 15, 12, 14, 18, 16, 18, 15}, {18, 13, 10, 11, 14, 13, 15, 12});
    Pivot p0, p1;
    p0.kind = Kind::Top; p0.index = 0; p0.high = 20; p0.low = 18;
    p1.kind = Kind::Bottom; p1.index = 2; p1.high = 12; p1.low = 10;
    std::vector<Pivot> pivots{p0, p1};
    std::vector<Pivot> snapshot = pivots;

    VirtualTail tail = ComputeVirtualTail(s, pivots);
    CHECK(tail.valid);
    CHECK(tail.fromPivot == 1);
    CHECK(tail.toIndex == 6);
    CHECK(tail.kind == Kind::Top);
    CHECK(tail.price == 18.0f);
    // 严格只读：不得改动原端点序列
    REQUIRE(pivots.size() == snapshot.size());
    for (std::size_t i = 0; i < pivots.size(); ++i)
      CHECK(pivots[i].index == snapshot[i].index && pivots[i].kind == snapshot[i].kind &&
            pivots[i].high == snapshot[i].high && pivots[i].low == snapshot[i].low);
  }

  // 向下末端预览虚笔（末端点为顶，后续出现更低低点，等值向后延伸）
  {
    Series s = makeSeries({12, 16, 22, 20, 18, 17, 19}, {10, 14, 19, 15, 12, 12, 14});
    Pivot p0, p1;
    p0.kind = Kind::Bottom; p0.index = 0; p0.high = 12; p0.low = 10;
    p1.kind = Kind::Top; p1.index = 2; p1.high = 22; p1.low = 19;
    std::vector<Pivot> pivots{p0, p1};

    VirtualTail tail = ComputeVirtualTail(s, pivots);
    CHECK(tail.valid);
    CHECK(tail.fromPivot == 1);
    CHECK(tail.toIndex == 5);
    CHECK(tail.kind == Kind::Bottom);
    CHECK(tail.price == 12.0f);
    CHECK(pivots.size() == 2);
  }

  // 无越界场景：底之后所有高点均未严格高于底低点，顶之后所有低点均未严格低于顶高点
  {
    Series sUp = makeSeries({15, 12, 10, 9, 10}, {13, 11, 10, 7, 8});
    Pivot bot;
    bot.kind = Kind::Bottom; bot.index = 2; bot.high = 10; bot.low = 10;
    CHECK(!ComputeVirtualTail(sUp, {bot}).valid);

    Series sDown = makeSeries({10, 15, 20, 23, 22}, {8, 12, 18, 20, 21});
    Pivot top;
    top.kind = Kind::Top; top.index = 2; top.high = 20; top.low = 18;
    CHECK(!ComputeVirtualTail(sDown, {top}).valid);
  }
}
