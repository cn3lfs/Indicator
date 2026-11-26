#include "migration/legacy_config.h"
// 结构层不变量（第17/18/20课）与关键原文规则。
#include "check.h"
#include "sse_data.h"
#include "core/dynamics.h"
#include "core/engine.h"
#include "core/morphology.h"
#include "core/recursion.h"
#include "core/signals.h"
#include "core/structure.h"

#include <cmath>
#include <memory>

using namespace chan;

namespace
{
Pivot P(Kind k, int i, float price)
{
  Pivot p;
  p.kind = k;
  p.index = i;
  p.high = p.low = price;
  return p;
}
}  // namespace

TEST(CentersRespectBoundsAndDoNotShareEndpoints)
{
  Series s = Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW);
  std::vector<Fractal> f = DetectFractals(MergeBars(s));
  for (const auto &config : CommonConfigs())
  {
    std::vector<Pivot> p = BuildPivots(f, config);
    std::vector<Center> c = BuildCenters(p);
    for (std::size_t i = 0; i < c.size(); i++)
    {
      CHECK(c[i].dd <= c[i].zd && c[i].zd <= c[i].zg && c[i].zg <= c[i].gg);
      CHECK(c[i].lastPivot - c[i].firstPivot >= 3);
      CHECK(p[static_cast<std::size_t>(c[i].firstPivot)].index == c[i].start);
      CHECK(p[static_cast<std::size_t>(c[i].lastPivot)].index == c[i].end);
      if (i > 0) CHECK(c[i].firstPivot > c[i - 1].lastPivot);
    }
    for (const Movement &m : BuildMovements(c))
      if (m.type != MovementType::Consolidation) CHECK(m.lastCenter > m.firstCenter);  // 趋势 ≥2 中枢
  }
}

// 第18/20课：离开段后回抽不回 [ZD,ZG] → 中枢破坏，离开段不属于前中枢；后DD>前GG → 上涨
TEST(LeavingSegmentBelongsToNextCenter)
{
  const float px[] = {1, 10, 4, 9, 5, 20, 15, 19, 16, 18, 17};
  std::vector<Pivot> p;
  for (int i = 0; i < 11; i++) p.push_back(P(i % 2 ? Kind::Top : Kind::Bottom, i * 4, px[i]));
  std::vector<Center> c = BuildCenters(p);
  REQUIRE(c.size() == 2);
  CHECK(c[0].start == 4 && c[0].end == 16 && c[0].zg == 9 && c[0].zd == 5 && c[0].gg == 10);
  CHECK(c[1].start == 20 && c[1].end == 40 && c[1].zg == 19 && c[1].zd == 16);
  CHECK(Relate(c[0], c[1]) == CenterRelation::Up);
}

// 第24课：向上段只看红柱、向下段只看绿柱
TEST(StrengthUsesSameColorBars)
{
  Pivot lo = P(Kind::Bottom, 0, 10), hi = P(Kind::Top, 10, 20);
  lo.energyRed = 10; lo.energyGreen = 5;
  hi.energy = 3; hi.energyRed = 22; hi.energyGreen = 14;
  CHECK(MeasureStrength(lo, hi).area == 12.0f);
  CHECK(MeasureStrength(hi, lo).area == 9.0f);
}

// 第37课 a+A+b+B+c：c 段内含 B 的三类卖点（离开 B 后回抽不回），再创新低且力度背驰 → 一买带 abc 上下文
TEST(FirstBuyWithAbcContext)
{
  //            A 中枢(ZG104/ZD92)        B 中枢(ZG79/ZD72)      c：离开65 回抽68(三卖) 新低60
  const float px[] = {110, 90, 105, 92, 104, 70, 80, 72, 79, 65, 68, 60, 62};
  const float en[] = {0, 0, 0, 0, 0, -100, -100, -100, -100, -120, -120, -150, -150};
  std::vector<Pivot> p;
  for (int i = 0; i < 13; i++)
  {
    Pivot x = P(i % 2 ? Kind::Bottom : Kind::Top, i * 4, px[i]);
    x.energy = en[i];
    p.push_back(x);
  }
  std::vector<Center> c = BuildCenters(p);
  REQUIRE(c.size() == 2);
  CHECK(Relate(c[0], c[1]) == CenterRelation::Down);
  std::vector<Movement> m = BuildMovements(c);
  std::vector<Breakout> b = BuildBreakouts(p, c);
  std::vector<Signal> s = BuildSignals(p, c, m, b);
  const Signal *buy1 = nullptr, *sell3 = nullptr;
  for (const Signal &x : s)
  {
    if (x.type == SignalType::Buy1) buy1 = &x;
    if (x.type == SignalType::Sell3) sell3 = &x;
  }
  REQUIRE(buy1 != nullptr && sell3 != nullptr);
  CHECK(buy1->pivot == 11 && buy1->divergence.holds && (buy1->context & kContextAbc));
  CHECK(buy1->quality == 1);  // 无 MACD 表：回零/标准背驰不置，故非强质
  CHECK(sell3->pivot == 10 && (sell3->context & kContextFirstRetest));
}

TEST(ParentSegmentCenterDirectionAndBounds)
{
  for (int mirror : {1, -1})
  {
    const float prices[] = {0,10,5,20,12,18,13,25,15,24};
    std::vector<Pivot> p;
    for (int i = 0; i < 10; ++i)
      p.push_back(P(((i % 2 == 0) == (mirror == 1)) ? Kind::Bottom : Kind::Top, i, prices[i] * mirror));
    std::vector<Pivot> parents{p[0], p[7]};
    auto old = BuildCenters(p), now = BuildCentersInSegments(p, parents);
    REQUIRE(!old.empty() && !now.empty());
    // 第一组反向三笔不重叠；旧规则成反方向枢，新规则跳到下一反向首笔。
    CHECK(old[0].firstPivot == 2 && old[0].direction == -mirror);
    CHECK(now[0].firstPivot == 3 && now[0].direction == mirror && now[0].lastPivot <= 7);
    CHECK(now[0].zd == (mirror == 1 ? 13 : -18) && now[0].zg == (mirror == 1 ? 18 : -13));
    CHECK(now[0].lastPivot == 7); // 延伸不可越过父线段终点
    auto crossed = BuildCentersInSegments(p, {p[0], p[5]});
    for (const auto &c : crossed) CHECK(c.firstPivot >= 6); // 三笔跨父边界不能成枢
    CHECK(BuildCentersInSegments(p, {}).empty()); // 无父起点，不猜方向
    CenterStream stream;
    auto scopes = CenterScopes(p, parents);
    stream.UpdateScoped(p, scopes);
    CHECK(stream.FinalCount(p.size()) == 0); // 父线段尚未定型
    stream.UpdateScoped(p, scopes, 7);
    CHECK(stream.FinalCount(p.size()) >= 1); // 父段两端稳定后才允许定型
  }
}

TEST(EarlyThirdSignalsDoNotWaitForNextStroke)
{
  for (int mirror : {1, -1})
  {
    const float px[] = {1,10,4,9,5,20,15};
    std::vector<Pivot> p;
    for (int i = 0; i < 7; ++i)
      p.push_back(P(((i % 2 == 0) == (mirror == 1)) ? Kind::Bottom : Kind::Top, i * 4, mirror * px[i]));
    auto c = BuildCenters(p);
    auto m = BuildMovements(c);
    SignalStream early, legacy;
    early.SetEarlySignals(true);
    std::vector<SignalEvent> e, old;
    early.Update(p, c, m, 0, 0, 0, 25, true, e);
    legacy.Update(p, c, m, 0, 0, 0, 25, true, old);
    REQUIRE(e.size() == 1);
    CHECK(old.empty());
    CHECK(e[0].bar == 25 && e[0].signal.index == 24);
    CHECK(e[0].signal.type == (mirror == 1 ? SignalType::Buy3 : SignalType::Sell3));
    CHECK(e[0].signal.stop == mirror * 15);
    // 首次看到的结构若买卖点已在上一笔，不得补发旧点。
    auto historical = p;
    historical.push_back(P(mirror == 1 ? Kind::Top : Kind::Bottom, 28, mirror * 22));
    auto hc = BuildCenters(historical); auto hm = BuildMovements(hc);
    SignalStream late; late.SetEarlySignals(true);
    std::vector<SignalEvent> lateEvents;
    late.Update(historical, hc, hm, 0, 0, 0, 29, true, lateEvents);
    CHECK(lateEvents.empty());
    // 回试端点延伸入中枢，原候选立即失效；随后同一旧点恢复也不重复提示。
    auto original = p;
    p.back().high = p.back().low = mirror * 8;
    c = BuildCenters(p); m = BuildMovements(c);
    early.Update(p, c, m, 6, 0, 0, 26, true, e);
    REQUIRE(e.size() == 2);
    CHECK(e.back().revoked && e.back().bar == 26);
    CHECK(e.back().signal.stop == mirror * 15);
    p = original; c = BuildCenters(p); m = BuildMovements(c);
    early.Update(p, c, m, 6, 0, 0, 27, true, e);
    CHECK(e.size() == 2);
  }
}

TEST(DirectedCenterExcludesEnteringAndLeavingStrokes)
{
  for (int mirror : {1, -1})
  {
    const float prices[] = {1,10,4,9,5,20};
    std::vector<Pivot> p;
    for (int i = 0; i < 6; ++i)
      p.push_back(P(((i % 2 == 0) == (mirror == 1)) ? Kind::Bottom : Kind::Top, i * 4, mirror * prices[i]));
    auto centers = BuildCentersInSegments(p, {p.front(), p.back()});
    REQUIRE(centers.size() == 1);
    const auto &c = centers.front();
    CHECK(c.direction == mirror && c.firstPivot == 1);
    CHECK(c.start == 4 && p[c.firstPivot + 3].index == 16);
    // 进入笔0->1、离开笔4->5均不在最初三笔绘制区间1->4内。
    CHECK(c.zd == (mirror == 1 ? 5 : -9) && c.zg == (mirror == 1 ? 9 : -5));
  }
}

namespace
{
bool SameSignalFields(const Signal &a, const Signal &b)
{
  return a.type == b.type && a.pivot == b.pivot && a.index == b.index && a.center == b.center &&
         a.centerStart == b.centerStart && a.basedOnIndex == b.basedOnIndex && a.quality == b.quality &&
         a.context == b.context && a.secondBaseIndex == b.secondBaseIndex && a.secondTurnIndex == b.secondTurnIndex &&
         a.smallTurnBaseIndex == b.smallTurnBaseIndex && a.smallTurnLeaveIndex == b.smallTurnLeaveIndex &&
         a.smallTurnRetestIndex == b.smallTurnRetestIndex && a.priority == b.priority && a.stop == b.stop &&
         a.divergence.previousStart == b.divergence.previousStart &&
         a.divergence.previousEnd == b.divergence.previousEnd &&
         a.divergence.currentStart == b.divergence.currentStart &&
         a.divergence.currentEnd == b.divergence.currentEnd &&
         a.divergence.newExtreme == b.divergence.newExtreme && a.divergence.weakSpace == b.divergence.weakSpace &&
         a.divergence.weakSpeed == b.divergence.weakSpeed && a.divergence.weakArea == b.divergence.weakArea &&
         a.divergence.holds == b.divergence.holds && a.divergence.previous.space == b.divergence.previous.space &&
         a.divergence.previous.speed == b.divergence.previous.speed &&
         a.divergence.previous.area == b.divergence.previous.area &&
         a.divergence.current.space == b.divergence.current.space &&
         a.divergence.current.speed == b.divergence.current.speed &&
         a.divergence.current.area == b.divergence.current.area;
}
}  // namespace

// 第20课：中枢延伸满9段升级标注（不合并原中枢区间）与相邻扩展簇只读分组
TEST(CenterExtendedUpgradeAndExpansionClusters)
{
  // 8 段 false，9 段 true
  Center c8;
  c8.firstPivot = 1;
  c8.lastPivot = 9;
  CHECK(CenterMemberCount(c8) == 8);
  CHECK(!CenterExtendedUpgrade(c8));

  Center c9;
  c9.firstPivot = 1;
  c9.lastPivot = 10;
  CHECK(CenterMemberCount(c9) == 9);
  CHECK(CenterExtendedUpgrade(c9));

  // 端到端构造单中枢自 8 段延伸至 9 段，确认 [zd, zg] 保持成枢值不被修改
  std::vector<Pivot> extPivots;
  const float osc8[] = {1, 10, 4, 9, 5, 11, 4.5f, 10.5f, 5.2f, 9.8f};  // 1..9 共 8 段
  for (int i = 0; i < 10; ++i)
    extPivots.push_back(P(i % 2 ? Kind::Top : Kind::Bottom, i * 4, osc8[i]));
  auto centers8 = BuildCenters(extPivots);
  REQUIRE(centers8.size() == 1);
  CHECK(CenterMemberCount(centers8[0]) == 8);
  CHECK(!CenterExtendedUpgrade(centers8[0]));
  float origZd = centers8[0].zd, origZg = centers8[0].zg;

  extPivots.push_back(P(Kind::Bottom, 40, 5.5f));  // 第 9 段（仍与 [zd, zg] 重叠）
  auto centers9 = BuildCenters(extPivots);
  REQUIRE(centers9.size() == 1);
  CHECK(CenterMemberCount(centers9[0]) == 9);
  CHECK(CenterExtendedUpgrade(centers9[0]));
  CHECK(centers9[0].zd == origZd && centers9[0].zg == origZg);

  // 扩展簇：连续扩展同簇，延伸单中枢与同向新生（Up/Down）不入簇
  auto makeCenter = [](float dd, float gg) {
    Center c;
    c.dd = dd;
    c.zd = dd + 1.0f;
    c.zg = gg - 1.0f;
    c.gg = gg;
    return c;
  };
  CHECK(CenterExpansionClusters({}).empty());
  CHECK((CenterExpansionClusters({makeCenter(10, 20)}) == std::vector<int>{-1}));

  std::vector<Center> chain = {
      makeCenter(10, 20),  // 0: 与 1 扩展 → 簇 0
      makeCenter(18, 28),  // 1: 与 0、2 连续扩展 → 簇 0
      makeCenter(25, 35),  // 2: 连续扩展链尾 → 簇 0
      makeCenter(40, 50),  // 3: 相对 2 上涨新生，相对 4 上涨新生 → 孤立 -1
      makeCenter(55, 65),  // 4: 与 5 扩展 → 簇 1
      makeCenter(50, 60),  // 5: 与 4 扩展 → 簇 1
      makeCenter(30, 40),  // 6: 相对 5 下跌新生 → 孤立 -1
  };
  CHECK((CenterExpansionClusters(chain) == std::vector<int>{0, 0, 0, -1, 1, 1, -1}));
}

// 第90课：因果布林带（手工序列精确均值/总体标准差 + SSE 样本逐前缀因果一致性）
TEST(BollingerMatchesExactPopulationStdAndIsCausal)
{
  Series manual;
  const float prices[] = {10.0f, 12.0f, 14.0f, 16.0f, 18.0f};
  for (float v : prices)
  {
    manual.high.push_back(v + 1.0f);
    manual.low.push_back(v - 1.0f);
    manual.close.push_back(v);
  }
  Bollinger b = BuildBollinger(manual, 4, 2.0f);
  REQUIRE(b.mid.size() == 5 && b.upper.size() == 5 && b.lower.size() == 5);
  const double expMid[5] = {10.0, 11.0, 12.0, 13.0, 15.0};
  const double expSd[5] = {0.0, 1.0, std::sqrt(8.0 / 3.0), std::sqrt(5.0), std::sqrt(5.0)};
  for (int i = 0; i < 5; ++i)
  {
    std::size_t idx = static_cast<std::size_t>(i);
    CHECK(std::fabs(b.mid[idx] - static_cast<float>(expMid[i])) < 1e-5f);
    CHECK(std::fabs(b.upper[idx] - static_cast<float>(expMid[i] + 2.0 * expSd[i])) < 1e-5f);
    CHECK(std::fabs(b.lower[idx] - static_cast<float>(expMid[i] - 2.0 * expSd[i])) < 1e-5f);
    CHECK(b.lower[idx] <= b.mid[idx] && b.mid[idx] <= b.upper[idx]);
  }

  // 上证日线真实样本逐前缀严格因果（逐位相等）
  Series full = Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME);
  Bollinger fullBoll = BuildBollinger(full, 20, 2.0f);
  REQUIRE(fullBoll.mid.size() == static_cast<std::size_t>(full.Size()));
  for (int n : {1, 5, 19, 20, 21, 60, 250, 777})
  {
    Series pre = Series::FromRaw(n, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME);
    Bollinger preBoll = BuildBollinger(pre, 20, 2.0f);
    REQUIRE(preBoll.mid.size() == static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i)
    {
      std::size_t idx = static_cast<std::size_t>(i);
      CHECK(preBoll.mid[idx] == fullBoll.mid[idx]);
      CHECK(preBoll.upper[idx] == fullBoll.upper[idx]);
      CHECK(preBoll.lower[idx] == fullBoll.lower[idx]);
    }
  }
}

// 第17/24课 R4：高层递归（level >= 1）背驰与买卖点（手工多中枢上升/下跌趋势 + SSE 样本）
TEST(RecursiveHigherLevelSignalsWorkOnSyntheticAndSse)
{
  // 构造合成第 0 层走势序列，使其第 1 层连接点恰好形成两中枢下跌趋势（或对称上涨趋势）并触发背驰一类与三类买卖点
  auto runSyntheticTrend = [](int dir) {
    // 第 1 层目标 13 个交替端点：A 中枢(104/92) + B 中枢(79/72) + c 段离开回试创新极值（对称翻转即上涨趋势）
    const float targetPx[13] = {110, 90, 105, 92, 104, 70, 80, 72, 79, 65, 68, 60, 62};
    // b 段（4→5）绿柱面积 100，c 段（8→11）绿柱面积 50，明显背驰
    const float targetArea[13] = {0, 0, 0, 0, 0, 100, 100, 100, 100, 120, 120, 150, 150};

    Analysis a;
    auto inputs = std::make_shared<SharedAnalysisInputs>();
    const int totalBars = 600;
    inputs->energy.cumulative.assign(totalBars, 0.0f);
    inputs->energy.red.assign(totalBars, 0.0f);
    inputs->energy.green.assign(totalBars, 0.0f);
    inputs->energy.dif.assign(totalBars, 0.0f);
    inputs->energy.dea.assign(totalBars, 0.0f);

    // 用 12 个第 0 层盘整走势衔接出 13 个分界点：每两走势之间的极值点精准落于 targetPx[k]
    // 第 m 个走势（m=0..11）含 1 个第 0 层中枢，其首端点连接前分界，末端点连接后分界
    auto mapPrice = [&](float v) { return dir < 0 ? v : (200.0f - v); };
    auto mapKind = [&](int k) {
      bool isTop = (k % 2 == 0);
      if (dir > 0) isTop = !isTop;
      return isTop ? Kind::Top : Kind::Bottom;
    };

    // 直接构造第 0 层：每段走势 m 为 1 个单中枢盘整，第 m 与 m+1 走势之间仅共享连接极值点 targetPx[m+1]
    // 为保证 Relate == Expansion（各自为盘整）或精准分界，按顺序放入交替端点与中枢
    std::vector<Pivot> p0;
    std::vector<int> p0Final;
    std::vector<Center> c0;
    std::vector<int> c0Final;
    std::vector<Movement> m0;
    std::vector<int> m0Final;

    auto pushPivot = [&](Kind k, int bar, float price, float areaVal) {
      Pivot pv = P(k, bar, price);
      pv.fractalAt = bar + 1;
      p0.push_back(pv);
      p0Final.push_back(bar + 2);
      if (dir < 0) inputs->energy.green[static_cast<std::size_t>(bar)] = areaVal;
      else inputs->energy.red[static_cast<std::size_t>(bar)] = areaVal;
    };

    // 首个进入点 targetPx[0]
    int bar = 5;
    pushPivot(mapKind(0), bar, mapPrice(targetPx[0]), targetArea[0]);
    for (int seg = 0; seg < 12; ++seg)
    {
      float vStart = mapPrice(targetPx[seg]);
      float vEnd = mapPrice(targetPx[seg + 1]);
      bool segUp = vEnd > vStart;
      // 将每段第 0 层中枢置于朝向终点 85%..95% 区间，确保相邻中枢中轴严格同向，从而精准提取全部 13 个分界极值
      float pA = vStart + 0.85f * (vEnd - vStart);
      float pB = vStart + 0.95f * (vEnd - vStart);
      float midLo = std::min(pA, pB);
      float midHi = std::max(pA, pB);

      int firstPv = static_cast<int>(p0.size());
      // 中枢 3 段（均严格落在 (lo, hi) 内且顶底严格交替）
      Kind k1 = segUp ? Kind::Top : Kind::Bottom;
      Kind k2 = Opposite(k1);
      bar += 6; pushPivot(k1, bar, segUp ? midHi : midLo, targetArea[seg]);
      bar += 6; pushPivot(k2, bar, segUp ? midLo : midHi, targetArea[seg]);
      bar += 6; pushPivot(k1, bar, segUp ? midHi : midLo, targetArea[seg]);
      bar += 6; pushPivot(k2, bar, segUp ? midLo : midHi, targetArea[seg]);
      int lastPv = static_cast<int>(p0.size()) - 1;

      Center c;
      c.firstPivot = firstPv;
      c.lastPivot = lastPv;
      c.start = p0[static_cast<std::size_t>(firstPv)].index;
      c.end = p0[static_cast<std::size_t>(lastPv)].index;
      c.zd = midLo;
      c.zg = midHi;
      c.dd = midLo;
      c.gg = midHi;
      c.direction = segUp ? 1 : -1;
      c0.push_back(c);
      c0Final.push_back(bar + 3);

      Movement mv;
      mv.type = MovementType::Consolidation;
      mv.firstCenter = seg;
      mv.lastCenter = seg;
      mv.start = c.start;
      mv.end = c.end;
      m0.push_back(mv);
      m0Final.push_back(bar + 4);

      // 与下一走势的连接极值点 targetPx[seg + 1]
      bar += 6;
      pushPivot(mapKind(seg + 1), bar, vEnd, targetArea[seg + 1]);
    }
    a.inputs = inputs;
    a.snapshot.pivots = p0;
    a.pivotFinalAt = p0Final;
    a.snapshot.centers = c0;
    a.centerFinalAt = c0Final;
    a.snapshot.movements = m0;
    a.movementFinalAt = m0Final;
    a.breakoutFinalAt.assign(c0.size(), -1);
    return BuildRecursion(a, 8);
  };

  for (int dir : {-1, 1})
  {
    std::vector<RecursiveLevel> levels = runSyntheticTrend(dir);
    REQUIRE(levels.size() >= 2);
    const RecursiveLevel &lv1 = levels[1];
    CHECK(lv1.centers.size() == 2);
    CHECK(!lv1.breakouts.empty());
    CHECK(!lv1.signals.empty());
    CHECK(lv1.signalFinalAt.size() == lv1.signals.size());
    bool hasFirst = false, hasThird = false;
    SignalType wantFirst = dir < 0 ? SignalType::Buy1 : SignalType::Sell1;
    SignalType wantThird = dir < 0 ? SignalType::Sell3 : SignalType::Buy3;
    for (const Signal &s : lv1.signals)
    {
      if (s.type == wantFirst) hasFirst = true;
      if (s.type == wantThird) hasThird = true;
    }
    CHECK(hasFirst);
    CHECK(hasThird);
  }

  // 上证日线放大样本（默认严格笔 sse-x12）与单倍上证样本（分型笔）上验证 level >= 1 产生递归突破、信号与定型时刻
  {
    auto samples = SseSamples();
    Series big = Series::FromRaw(static_cast<int>(samples[1].high.size()), samples[1].high.data(), samples[1].low.data());
    std::vector<RecursiveLevel> rec = BuildRecursion(Analyze(big, LevelConfig{}), 16);
    REQUIRE(rec.size() >= 2);
    int higherBreakouts = 0, higherSignals = 0, higherFinalized = 0;
    for (std::size_t L = 1; L < rec.size(); ++L)
    {
      CHECK(rec[L].signalFinalAt.size() == rec[L].signals.size());
      higherBreakouts += static_cast<int>(rec[L].breakouts.size());
      higherSignals += static_cast<int>(rec[L].signals.size());
      for (int f : rec[L].signalFinalAt)
        if (f >= 0) ++higherFinalized;
    }
    CHECK(higherBreakouts > 0);
    CHECK(higherSignals > 0);
    CHECK(higherFinalized > 0);
  }
  {
    Series sse = Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME);
    LevelConfig fractalCfg;
    fractalCfg.analysis.stroke.rule = StrokeRule::Fractal;
    std::vector<RecursiveLevel> rec = BuildRecursion(Analyze(sse, fractalCfg), 16);
    REQUIRE(rec.size() >= 2);
    CHECK(!rec[1].breakouts.empty());
    CHECK(!rec[1].signals.empty());
  }
}

// 第17/24课严格前缀不变量：任意前缀 k 中 signalFinalAt[i] >= 0 的递归信号在全量分析中同层存在、字段逐一相等且定型时刻不变
TEST(RecursiveFinalizedSignalsNeverChange)
{
  int checkedTotal = 0;
  int checkedHigher = 0;

  auto verifySeries = [&](const Series &full, const LevelConfig &cfg, int startK, int stepK) {
    std::vector<RecursiveLevel> fullRec = BuildRecursion(Analyze(full, cfg), 16);
    for (int k = startK; k < full.Size(); k += stepK)
    {
      Series pre;
      pre.high.assign(full.high.begin(), full.high.begin() + k + 1);
      pre.low.assign(full.low.begin(), full.low.begin() + k + 1);
      if (full.HasClose()) pre.close.assign(full.close.begin(), full.close.begin() + k + 1);
      if (!full.volume.empty()) pre.volume.assign(full.volume.begin(), full.volume.begin() + k + 1);
      std::vector<RecursiveLevel> preRec = BuildRecursion(Analyze(pre, cfg), 16);
      for (std::size_t L = 0; L < preRec.size(); ++L)
      {
        REQUIRE(preRec[L].signalFinalAt.size() == preRec[L].signals.size());
        for (std::size_t i = 0; i < preRec[L].signals.size(); ++i)
        {
          int fAt = preRec[L].signalFinalAt[i];
          if (fAt < 0) continue;
          CHECK(fAt <= k);
          REQUIRE(L < fullRec.size());
          // 同层中按 (type, pivot, index) 精确定位对应信号（BuildSignals 按二/三/一类分组排放，后继新信号可能插入前组）
          const Signal &ps = preRec[L].signals[i];
          int matchIdx = -1;
          int matchCount = 0;
          for (std::size_t j = 0; j < fullRec[L].signals.size(); ++j)
          {
            const Signal &fs = fullRec[L].signals[j];
            if (fs.type == ps.type && fs.pivot == ps.pivot && fs.index == ps.index)
            {
              matchIdx = static_cast<int>(j);
              ++matchCount;
            }
          }
          REQUIRE(matchCount == 1 && matchIdx >= 0);
          CHECK(SameSignalFields(ps, fullRec[L].signals[static_cast<std::size_t>(matchIdx)]));
          CHECK(fullRec[L].signalFinalAt[static_cast<std::size_t>(matchIdx)] == fAt);
          ++checkedTotal;
          if (L >= 1) ++checkedHigher;
        }
      }
    }
  };

  Series sse = Series::FromRaw(SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME);
  LevelConfig strokeCfg;
  verifySeries(sse, strokeCfg, 160, 79);

  LevelConfig segCfg;
  segCfg.level = CenterUnit::Segment;
  verifySeries(sse, segCfg, 200, 97);

  LevelConfig fractalCfg;
  fractalCfg.analysis.stroke.rule = StrokeRule::Fractal;
  verifySeries(sse, fractalCfg, 200, 127);

  // 放大样本（默认严格笔）：覆盖多层 level >= 1 的已定型递归信号因果性
  auto samples = SseSamples();
  Series big = Series::FromRaw(static_cast<int>(samples[1].high.size()), samples[1].high.data(), samples[1].low.data());
  verifySeries(big, strokeCfg, 6000, 3500);

  CHECK(checkedTotal > 100);
  CHECK(checkedHigher > 5);
}
