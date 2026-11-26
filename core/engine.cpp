#include "core/engine.h"

#include "core/morphology.h"
#include "core/structure.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

namespace chan
{
namespace
{

using SignalKey = std::pair<int, int>;  // (信号K线, 信号码)

// 当下可确认的信号：其端点之后已有下一端点（末端点仍可能延伸，不输出）；同键取优先级最高者
std::map<SignalKey, Signal> Confirmed(const Snapshot &s, bool early)
{
  std::map<SignalKey, Signal> out;
  for (const Signal &sig : s.signals)
  {
    if (sig.pivot < 0 || (early && s.pivots[static_cast<std::size_t>(sig.pivot)].extensionOnly) ||
        (!early && static_cast<std::size_t>(sig.pivot) + 1 >= s.pivots.size())) continue;
    SignalKey key{sig.index, static_cast<int>(sig.type)};
    auto it = out.find(key);
    if (it == out.end() || it->second.priority < sig.priority)
    {
      out[key] = sig;
      if (early) out[key].stop = s.pivots[static_cast<std::size_t>(sig.pivot)].Price();
    }
  }
  return out;
}

int MinDirty(int a, int b)
{
  if (a < 0) return b;
  if (b < 0) return a;
  return a < b ? a : b;
}

// 共享形态流：所有级别读取同一笔链及线段链，MACD端点能量只赋值一次。
class MorphologyStream
{
public:
  MorphologyStream(const std::vector<Fractal> &fractals, const LevelConfig &config, const Series &source,
                   const SharedAnalysisInputs &inputs, bool needSegments)
    : strokes(fractals,config,&source,&inputs.bars), segments(config.analysis.segment),
      tables_(inputs.energy), needSegments_(needSegments) {}
  // 加入第 k 个分型；只登记变化，不重算下游
  void AddFractal(std::size_t k)
  {
    int changed = strokes.Add(k);
    if (changed < 0) return;
    const std::vector<Fractal> &ends = strokes.Ends();
    if (ends.size() < 2)
    {
      if (!strokePivots.empty()) strokeDirty = MinDirty(strokeDirty, 0);
      strokePivots.clear();
      return;
    }
    std::size_t from = strokePivots.empty() ? 0 : static_cast<std::size_t>(changed);
    strokePivots.resize(ends.size());
    for (std::size_t i = from; i < ends.size(); i++)
    {
      Pivot p;
      p.kind = ends[i].kind;
      p.index = ends[i].index;
      p.high = ends[i].high;
      p.low = ends[i].low;
      p.fractalAt = ends[i].extensionOnly ? -1 : ends[i].confirmedAt;
      p.extensionOnly = ends[i].extensionOnly;
      strokePivots[i] = p;
    }
    strokeDirty = MinDirty(strokeDirty, static_cast<int>(from));
  }


  void Step()
  {
    segmentDirty = -1;
    if (strokeDirty < 0) return;
    std::size_t from = static_cast<std::size_t>(strokeDirty);
    if (from < strokePivots.size())
    {
      std::vector<Pivot> tail(strokePivots.begin()+static_cast<std::ptrdiff_t>(from),strokePivots.end());
      AssignEnergy(tail,tables_);
      std::copy(tail.begin(),tail.end(),strokePivots.begin()+static_cast<std::ptrdiff_t>(from));
    }
    if (needSegments_) segmentDirty = segments.Update(strokePivots,from);
  }
  void ClearDirty() { strokeDirty = segmentDirty = -1; }

  StrokeStream strokes;
  SegmentStream segments;
  std::vector<Pivot> strokePivots;
  int strokeDirty = -1, segmentDirty = -1;
private:
  const EnergyTables &tables_;
  bool needSegments_;
};

// 增量状态：笔流 → (线段流) → 端点能量 → 中枢流 → 走势 → 买卖点流，每层只重算受上游变化影响的部分
class Incremental
{
public:
  Incremental(MorphologyStream &morphology, const EnergyTables &tables, const LevelConfig &config)
    : morphology_(morphology), tables_(tables), config_(config)
  {
    signals_.SetTables(&tables_);
    signals_.SetEarlySignals(config_.analysis.signals.publication == SignalPublication::Early);
  }

  // 一个时刻的全部分型加入后，推进下游并产出事件，再推进各层定型边界
  void Step(int bar, bool emit, std::vector<SignalEvent> &events)
  {
    if (morphology_.strokeDirty < 0) return;
    int dirty = config_.level == CenterUnit::Segment ? morphology_.segmentDirty : morphology_.strokeDirty;
    bool changed = dirty >= 0;
    if (changed)
    {
      const auto &source = config_.level == CenterUnit::Segment ? morphology_.segments.Pivots() : morphology_.strokePivots;
      pivots_.resize(source.size());
      for (std::size_t i=static_cast<std::size_t>(dirty); i<source.size(); ++i) pivots_[i] = source[i];
    }
    if (changed)
    {
      int dc;
      if (config_.level == CenterUnit::Stroke && config_.analysis.center.strokeFormation == CenterFormation::Segment)
      {
        std::size_t stable = morphology_.segments.FinalCount(morphology_.strokes.FinalCount());
        int finalBar = stable >= 2 ? morphology_.segments.Pivots()[stable - 1].index : -1;
        auto scopes = CenterScopes(pivots_, morphology_.segments.Pivots());
        for (auto &scope : scopes)
          if (scope.closed) scope.boundary = morphology_.segments.HorizonAfter(scope.segment + 1);
        dc = centers_.UpdateScoped(pivots_, scopes, static_cast<std::size_t>(dirty), finalBar);
      }
      else dc = centers_.Update(pivots_, static_cast<std::size_t>(dirty));
      int dm = UpdateMovements(centers_.Centers(), moves_, dc);
      signals_.Update(pivots_, centers_.Centers(), moves_, dirty, dc, dm, bar, emit, events);
    }
    AdvanceFinality(bar);
  }

  // 定型边界只增不减：笔端点 → (线段端点) → 中枢 → 走势 / 突破。
  // 已定型的输入此后不再改变，视界落在其内的检查点之前的输出也就不再改变。
  void AdvanceFinality(int bar)
  {
    std::size_t strokeFinal = morphology_.strokes.FinalCount();
    std::size_t pivotFinal = config_.level == CenterUnit::Segment ? morphology_.segments.FinalCount(strokeFinal) : strokeFinal;
    pivotFinal = std::min(pivotFinal, pivots_.size());
    std::size_t centerFinal = std::min(centers_.FinalCount(pivotFinal), centers_.Centers().size());
    // 走势 [a,b] 由关系 (b,b+1) 截止：其后一个中枢也已定型才定型
    std::size_t moveFinal = 0;
    while (moveFinal < moves_.size() && static_cast<std::size_t>(moves_[moveFinal].lastCenter) + 1 < centerFinal)
      moveFinal++;
    Mark(pivotFinalAt, pivotFinal, bar);
    Mark(centerFinalAt, centerFinal, bar);
    Mark(movementFinalAt, moveFinal, bar);
    if (breakoutFinalAt.size() < centerFinal) breakoutFinalAt.resize(centerFinal, -1);
    for (std::size_t ci = breakoutScan_; ci < centerFinal; ci++)
      if (breakoutFinalAt[ci] < 0 && signals_.BreakoutFinal(ci, pivotFinal)) breakoutFinalAt[ci] = bar;
    while (breakoutScan_ < breakoutFinalAt.size() && breakoutFinalAt[breakoutScan_] >= 0) breakoutScan_++;
  }

  std::vector<int> pivotFinalAt, centerFinalAt, movementFinalAt, breakoutFinalAt;

  // 即时背驰预警：当前段 = 最后端点 P 到此刻的极值；与前一同向段（倒数第三→倒数第二端点）比较力度
  int8_t InstantWarning(int bar, const Series &s)
  {
    if (pivots_.size() < 3) return 0;
    const Pivot &last = pivots_.back();
    if (last.index != anchor_)
    {
      anchor_ = last.index;
      extremeAt_ = -1;
      scanned_ = last.index;
    }
    int dir = last.kind == Kind::Bottom ? 1 : -1;
    for (int i = scanned_ + 1; i <= bar; i++)
    {
      float v = dir > 0 ? s.high[static_cast<std::size_t>(i)] : s.low[static_cast<std::size_t>(i)];
      if (extremeAt_ < 0 || (dir > 0 ? v > extreme_ : v < extreme_))
      {
        extreme_ = v;
        extremeAt_ = i;
      }
    }
    scanned_ = bar;
    if (extremeAt_ < 0) return 0;
    Pivot now;
    now.kind = dir > 0 ? Kind::Top : Kind::Bottom;
    now.index = extremeAt_;
    now.high = now.low = extreme_;
    std::vector<Pivot> tmp(1, now);
    AssignEnergy(tmp, tables_);  // 取极值K线处的能量
    std::size_t b = static_cast<std::size_t>(bar);
    tmp[0].energy = tables_.cumulative[b];  // 面积累积到此刻
    tmp[0].energyRed = tables_.red[b];
    tmp[0].energyGreen = tables_.green[b];
    const Pivot &ps = pivots_[pivots_.size() - 3], &pe = pivots_[pivots_.size() - 2];
    return MeasureDivergence(ps, pe, last, tmp[0], dir).holds ? static_cast<int8_t>(dir) : 0;
  }

  // 只读预览下一根未闭合K线的即时背驰预警，不修改任何闭合态成员
  int8_t PreviewInstantWarning(int bar, float high, float low, const Series &closed,
                               const EnergyTables &previewTables) const
  {
    if (pivots_.size() < 3) return 0;
    const Pivot &last = pivots_.back();
    int anchor = anchor_;
    int extremeAt = extremeAt_;
    int scanned = scanned_;
    float extreme = extreme_;
    if (last.index != anchor)
    {
      anchor = last.index;
      extremeAt = -1;
      scanned = last.index;
    }
    int dir = last.kind == Kind::Bottom ? 1 : -1;
    for (int i = scanned + 1; i <= bar; ++i)
    {
      float v = i == bar ? (dir > 0 ? high : low)
                         : (dir > 0 ? closed.high[static_cast<std::size_t>(i)] : closed.low[static_cast<std::size_t>(i)]);
      if (extremeAt < 0 || (dir > 0 ? v > extreme : v < extreme))
      {
        extreme = v;
        extremeAt = i;
      }
    }
    if (extremeAt < 0) return 0;
    Pivot now;
    now.kind = dir > 0 ? Kind::Top : Kind::Bottom;
    now.index = extremeAt;
    now.high = now.low = extreme;
    std::vector<Pivot> tmp(1, now);
    AssignEnergy(tmp, previewTables);
    std::size_t b = static_cast<std::size_t>(bar);
    tmp[0].energy = previewTables.cumulative[b];
    tmp[0].energyRed = previewTables.red[b];
    tmp[0].energyGreen = previewTables.green[b];
    const Pivot &ps = pivots_[pivots_.size() - 3], &pe = pivots_[pivots_.size() - 2];
    return MeasureDivergence(ps, pe, last, tmp[0], dir).holds ? static_cast<int8_t>(dir) : 0;
  }

private:
  MorphologyStream &morphology_;
  CenterStream centers_;
  SignalStream signals_;
  static void Mark(std::vector<int> &at, std::size_t count, int bar)
  {
    if (at.size() < count) at.resize(count, bar);
  }

  std::size_t breakoutScan_ = 0;
  int anchor_ = -1, extremeAt_ = -1, scanned_ = -1;
  float extreme_ = 0;
  const EnergyTables &tables_;
  LevelConfig config_;
  std::vector<Pivot> pivots_;
  std::vector<Movement> moves_;
};

}  // namespace

Snapshot BuildSnapshot(const std::vector<Fractal> &fractals, std::size_t count, const EnergyTables &tables,
                       const LevelConfig &config, const Series *source)
{
  Snapshot s;
  std::vector<Fractal> prefix(fractals.begin(), fractals.begin() + static_cast<std::ptrdiff_t>(count));
  s.pivots = BuildPivots(prefix, config, source);
  AssignEnergy(s.pivots, tables);
  if (config.level == CenterUnit::Stroke && config.analysis.center.strokeFormation == CenterFormation::Segment)
  {
    auto segments = SegmentPivots(s.pivots, config.analysis.segment);
    s.centers = BuildCentersInSegments(s.pivots, segments);
  }
  else s.centers = BuildCenters(s.pivots);
  s.movements = BuildMovements(s.centers);
  s.breakouts = BuildBreakouts(s.pivots, s.centers);
  s.signals = BuildSignals(s.pivots, s.centers, s.movements, s.breakouts, &tables);
  return s;
}

namespace
{
std::shared_ptr<SharedAnalysisInputs> SharedInputs(const Series &series)
{
  auto inputs = std::make_shared<SharedAnalysisInputs>();
  inputs->bars = MergeBars(series);
  inputs->fractals = DetectFractals(inputs->bars);
  inputs->ma = BuildMovingAverages(series);
  inputs->boll = BuildBollinger(series);
  inputs->energy = BuildEnergyTables(series);
  return inputs;
}

Snapshot SnapshotFromPivots(const std::vector<Pivot> &pivots, const std::vector<Pivot> &segments,
                            const EnergyTables &tables, const LevelConfig &config)
{
  Snapshot s;
  s.pivots = pivots;
  s.centers = config.level == CenterUnit::Stroke && config.analysis.center.strokeFormation == CenterFormation::Segment
    ? BuildCentersInSegments(pivots,segments) : BuildCenters(pivots);
  s.movements = BuildMovements(s.centers);
  s.breakouts = BuildBreakouts(s.pivots,s.centers);
  s.signals = BuildSignals(s.pivots,s.centers,s.movements,s.breakouts,&tables);
  return s;
}

FamilyAnalysis AnalyzeLevelsWithInputs(const Series &series, std::shared_ptr<SharedAnalysisInputs> inputs,
                                       const LevelConfig &config, unsigned mask, int window)
{
  const auto f = StrokeInputs(inputs->fractals,series,config);
  bool needSegments = (mask&2) != 0 || config.analysis.center.strokeFormation == CenterFormation::Segment;
  MorphologyStream morphology(f,config,series,*inputs,needSegments);
  FamilyAnalysis family;
  std::array<std::unique_ptr<Incremental>,2> streams;
  for (int level=0; level<2; ++level)
  {
    auto &view = family.levels[level];
    view.config = config; view.config.level = static_cast<CenterUnit>(level); view.inputs = inputs;
    if (!(mask&(1u<<level))) continue;
    streams[level] = std::make_unique<Incremental>(morphology,inputs->energy,view.config);
    view.instantWarning.assign(static_cast<std::size_t>(series.Size()),0);
  }
  int from = window>0 ? series.Size()-window : 0;
  std::size_t k = 0;
  for (int bar=0; bar<series.Size(); ++bar)
  {
    for (; k<f.size() && f[k].confirmedAt==bar; ++k) morphology.AddFractal(k);
    morphology.Step();
    for (int level=0; level<2; ++level)
      if (streams[level])
      {
        auto &view = family.levels[level];
        streams[level]->Step(bar,bar>=from,view.events);
        view.instantWarning[static_cast<std::size_t>(bar)] = streams[level]->InstantWarning(bar,series);
      }
    morphology.ClearDirty();
  }
  auto fit = [](std::vector<int> v, std::size_t n) { v.resize(n,-1); return v; };
  for (int level=0; level<2; ++level)
    if (streams[level])
    {
      auto &view = family.levels[level]; auto &stream = *streams[level];
      const auto &pivots = level==0 ? morphology.strokePivots : morphology.segments.Pivots();
      view.snapshot = SnapshotFromPivots(pivots,morphology.segments.Pivots(),inputs->energy,view.config);
      view.pivotFinalAt = fit(stream.pivotFinalAt,view.snapshot.pivots.size());
      view.centerFinalAt = fit(stream.centerFinalAt,view.snapshot.centers.size());
      view.movementFinalAt = fit(stream.movementFinalAt,view.snapshot.movements.size());
      view.breakoutFinalAt = fit(stream.breakoutFinalAt,view.snapshot.centers.size());
      if (needSegments) view.segmentEvidences = morphology.segments.Evidences();
    }
  return family;
}

FamilyAnalysis AnalyzeLevels(const Series &series, const LevelConfig &config, unsigned mask, int window)
{
  return AnalyzeLevelsWithInputs(series, SharedInputs(series), config, mask, window);
}

// 动力学单根增量尾态：与 BuildEnergyTables / BuildMovingAverages / BuildBollinger 逐位等价（第11-15/24/90课）
struct DynamicsTail
{
  float ema12 = 0;
  float ema26 = 0;
  float dea = 0;
  float acc = 0;
  float red = 0;
  float green = 0;
  float shortMaSum = 0;
  float longMaSum = 0;
  float volMaSum = 0;
  float prevVolMa = 0;
};

// 单根增量更新合并K线、分型、MACD、均线与布林带；返回是否新确认了一个分型（第62/15/90课）
bool AppendBarInputs(int bar, float high, float low, float close, float volume, const Series &prevClosed,
                     BarMerger &merger, SharedAnalysisInputs &inputs, DynamicsTail &tail)
{
  bool pushedMerged = merger.Push(bar, high, low);
  if (pushedMerged) inputs.bars.push_back(merger.Bars().back());
  else inputs.bars.back() = merger.Bars().back();

  bool newFractal = false;
  if (pushedMerged && inputs.bars.size() >= 3)
  {
    std::size_t mid = inputs.bars.size() - 2;
    const MergedBar &l = inputs.bars[mid - 1];
    const MergedBar &m = inputs.bars[mid];
    const MergedBar &r = inputs.bars[mid + 1];
    bool isTop = m.high > l.high && m.high > r.high && m.low > l.low && m.low > r.low;
    bool isBot = !isTop && m.low < l.low && m.low < r.low && m.high < l.high && m.high < r.high;
    if (isTop || isBot)
    {
      Kind kind = isTop ? Kind::Top : Kind::Bottom;
      Fractal f;
      f.kind = kind;
      f.index = isTop ? m.highAt : m.lowAt;
      f.merged = static_cast<int>(mid);
      f.high = m.high;
      f.low = m.low;
      f.confirmedAt = r.first;
      // 与 DetectFractals 保持一致的同型防御逻辑
      if (!inputs.fractals.empty() && inputs.fractals.back().kind == kind)
      {
        bool more = isTop ? f.high >= inputs.fractals.back().high : f.low <= inputs.fractals.back().low;
        if (more) inputs.fractals.back() = f;
      }
      else
      {
        inputs.fractals.push_back(f);
        newFractal = true;
      }
    }
  }

  // MACD 累积表（第15/24课，EMA 12/26/9）
  const float k12 = 2.0f / static_cast<float>(12 + 1);
  const float k26 = 2.0f / static_cast<float>(26 + 1);
  const float k9 = 2.0f / static_cast<float>(9 + 1);
  if (bar == 0)
  {
    tail.ema12 = close;
    tail.ema26 = close;
    float dif = tail.ema12 - tail.ema26;
    tail.dea = dif;
    inputs.energy.dif.push_back(dif);
    inputs.energy.dea.push_back(tail.dea);
  }
  else
  {
    tail.ema12 = close * k12 + tail.ema12 * (1.0f - k12);
    tail.ema26 = close * k26 + tail.ema26 * (1.0f - k26);
    float dif = tail.ema12 - tail.ema26;
    tail.dea = dif * k9 + tail.dea * (1.0f - k9);
    inputs.energy.dif.push_back(dif);
    inputs.energy.dea.push_back(tail.dea);
  }
  float macdBar = (inputs.energy.dif.back() - inputs.energy.dea.back()) * 2.0f;
  tail.acc += macdBar;
  if (macdBar > 0) tail.red += macdBar;
  else tail.green -= macdBar;
  inputs.energy.cumulative.push_back(tail.acc);
  inputs.energy.red.push_back(tail.red);
  inputs.energy.green.push_back(tail.green);

  // 均线与吻（第11-15课，短5/长20/量10）
  const int kShortMa = 5;
  const int kLongMa = 20;
  const float kLipThreshold = 0.01f;
  const int kVolumeMa = 10;
  const int kTrapLookback = 3;
  const float kTrapRatio = 1.5f;

  std::size_t idx = static_cast<std::size_t>(bar);
  tail.shortMaSum += close;
  if (idx >= static_cast<std::size_t>(kShortMa))
    tail.shortMaSum -= prevClosed.close[idx - static_cast<std::size_t>(kShortMa)];
  int shortWin = bar + 1 < kShortMa ? bar + 1 : kShortMa;
  inputs.ma.shortMa.push_back(tail.shortMaSum / static_cast<float>(shortWin));

  tail.longMaSum += close;
  if (idx >= static_cast<std::size_t>(kLongMa))
    tail.longMaSum -= prevClosed.close[idx - static_cast<std::size_t>(kLongMa)];
  int longWin = bar + 1 < kLongMa ? bar + 1 : kLongMa;
  inputs.ma.longMa.push_back(tail.longMaSum / static_cast<float>(longWin));

  tail.volMaSum += volume;
  if (idx >= static_cast<std::size_t>(kVolumeMa))
    tail.volMaSum -= prevClosed.volume[idx - static_cast<std::size_t>(kVolumeMa)];
  int volWin = bar + 1 < kVolumeMa ? bar + 1 : kVolumeMa;
  float curVolMa = tail.volMaSum / static_cast<float>(volWin);

  inputs.ma.kisses.push_back(Kiss::None);
  if (bar >= 2)
  {
    std::size_t i = idx - 1;
    const auto &s = inputs.ma.shortMa;
    const auto &l = inputs.ma.longMa;
    float prev = s[i - 1] - l[i - 1];
    float cur = s[i] - l[i];
    float next = s[i + 1] - l[i + 1];
    if (std::fabs(cur) < std::fabs(prev) && std::fabs(cur) <= std::fabs(next))
    {
      bool cross = ((prev > 0) != (cur > 0)) || ((cur > 0) != (next > 0));
      float base = std::fabs(l[i]);
      float rel = base > 0 ? std::fabs(cur) / base : std::fabs(cur);
      Kiss ki = cross ? Kiss::Wet : (rel < kLipThreshold ? Kiss::Lip : Kiss::Fly);
      if (ki == Kiss::Wet)
      {
        float recent = 0;
        int look = 0;
        for (int j = static_cast<int>(i); j >= 0 && j > static_cast<int>(i) - kTrapLookback; --j)
        {
          recent += prevClosed.volume[static_cast<std::size_t>(j)];
          ++look;
        }
        recent /= look > 0 ? static_cast<float>(look) : 1.0f;
        if (tail.prevVolMa > 0 && recent > tail.prevVolMa * kTrapRatio) ki = Kiss::WetTrap;
      }
      inputs.ma.kisses[i] = ki;
    }
  }
  tail.prevVolMa = curVolMa;

  // 因果布林带（第90课，N=20, K=2，双精度算均值与总体标准差）
  const int kBollPeriod = 20;
  const double kBollK = 2.0;
  int lo = std::max(0, bar - kBollPeriod + 1);
  int win = bar - lo + 1;
  auto priceAt = [&](int j) { return j == bar ? close : prevClosed.close[static_cast<std::size_t>(j)]; };
  double sum = 0.0;
  for (int j = lo; j <= bar; ++j) sum += static_cast<double>(priceAt(j));
  double mean = sum / static_cast<double>(win);
  double varSum = 0.0;
  for (int j = lo; j <= bar; ++j)
  {
    double d = static_cast<double>(priceAt(j)) - mean;
    varSum += d * d;
  }
  double var = std::max(0.0, varSum / static_cast<double>(win));
  double sd = std::sqrt(var);
  inputs.boll.mid.push_back(static_cast<float>(mean));
  inputs.boll.upper.push_back(static_cast<float>(mean + kBollK * sd));
  inputs.boll.lower.push_back(static_cast<float>(mean - kBollK * sd));

  return newFractal;
}
}  // namespace

FamilyAnalysis AnalyzeFamily(const Series &series, const AnalysisConfig &config, int window)
{
  auto error = Validate(config);
  if (!error.empty()) throw std::invalid_argument(error);
  LevelConfig view; view.analysis = Normalize(config);
  return AnalyzeLevels(series,view,3,window);
}

Analysis Analyze(const Series &series, const LevelConfig &config, int window)
{
  auto family = AnalyzeLevels(series,config,1u<<static_cast<unsigned>(config.level),window);
  return std::move(family.levels[static_cast<std::size_t>(config.level)]);
}

Analysis AnalyzeReference(const Series &series, const LevelConfig &config, int window)
{
  Analysis a;
  a.config = config;
  auto inputs = SharedInputs(series);
  a.inputs = inputs;
  const EnergyTables &tables = inputs->energy;

  int from = window > 0 ? series.Size() - window : 0;
  std::map<SignalKey, Signal> active;
  std::set<SignalKey> seen;
  const std::vector<Fractal> f = StrokeInputs(inputs->fractals, series, config);
  for (std::size_t k = 0; k < f.size(); k++)
  {
    int bar = f[k].confirmedAt;
    if (k + 1 < f.size() && f[k + 1].confirmedAt == bar) continue;
    bool baseline = bar < from;
    if (!(config.analysis.signals.publication == chan::SignalPublication::Early) && baseline && k + 1 < f.size() && f[k + 1].confirmedAt < from) continue;
    Snapshot snapshot = BuildSnapshot(f, k + 1, tables, config, &series);
    std::map<SignalKey, Signal> now = Confirmed(snapshot, (config.analysis.signals.publication == chan::SignalPublication::Early));
    if ((config.analysis.signals.publication == chan::SignalPublication::Early))
      for (auto it = now.begin(); it != now.end();)
      {
        if (!active.count(it->first) && (seen.count(it->first) ||
            it->second.pivot + 1 != static_cast<int>(snapshot.pivots.size()))) it = now.erase(it);
        else { seen.insert(it->first); ++it; }
      }
    if (!baseline)
    {
      for (const auto &kv : now)
        if (!active.count(kv.first)) a.events.push_back({bar, kv.second, false});
      for (const auto &kv : active)
        if (!now.count(kv.first)) a.events.push_back({bar, kv.second, true});
    }
    active.swap(now);
  }
  a.snapshot = BuildSnapshot(f, f.size(), tables, config, &series);
  return a;
}

struct LiveSession::Impl
{
  explicit Impl(const AnalysisConfig &rawConfig)
  {
    auto error = Validate(rawConfig);
    if (!error.empty()) throw std::invalid_argument(error);
    config_ = Normalize(rawConfig);
    levelConfig_.analysis = config_;
    useGapRebuild_ = config_.stroke.gap != GapRule::None;
    bounded_ = config_.stroke.endpoint == StrokeEnd::Bounded;
    if (useGapRebuild_) gapNeedsRebuild_ = true;
    else InitStreams();
  }

  void InitStreams() const
  {
    const std::vector<Fractal> &feed = bounded_ ? strokeInputs_ : liveInputs_.fractals;
    morphology_ = std::make_unique<MorphologyStream>(feed, levelConfig_, closed_, liveInputs_, true);
    for (int level = 0; level < 2; ++level)
    {
      std::size_t idx = static_cast<std::size_t>(level);
      LevelConfig lc = levelConfig_;
      lc.level = static_cast<CenterUnit>(level);
      streams_[idx] = std::make_unique<Incremental>(*morphology_, liveInputs_.energy, lc);
      events_[idx].clear();
      instantWarning_[idx].clear();
    }
  }

  void PushClosedBar(float high, float low, float close, float volume)
  {
    int bar = closed_.Size();
    bool newFractal = AppendBarInputs(bar, high, low, close, volume, closed_, merger_, liveInputs_, tail_);
    closed_.high.push_back(high);
    closed_.low.push_back(low);
    closed_.close.push_back(close);
    closed_.volume.push_back(volume);
    cachedClosed_.reset();

    if (bounded_)
    {
      for (Kind kind : {Kind::Top, Kind::Bottom})
      {
        Fractal ef;
        ef.kind = kind;
        ef.index = bar;
        ef.high = high;
        ef.low = low;
        ef.confirmedAt = bar;
        ef.extensionOnly = true;
        strokeInputs_.push_back(ef);
      }
      if (newFractal) strokeInputs_.push_back(liveInputs_.fractals.back());
    }

    if (useGapRebuild_)
    {
      if (newFractal || bounded_) gapNeedsRebuild_ = true;
      return;
    }

    if (bounded_)
    {
      std::size_t added = newFractal ? 3 : 2;
      std::size_t start = strokeInputs_.size() - added;
      for (std::size_t k = start; k < strokeInputs_.size(); ++k) morphology_->AddFractal(k);
    }
    else if (newFractal)
    {
      morphology_->AddFractal(liveInputs_.fractals.size() - 1);
    }
    morphology_->Step();
    for (int level = 0; level < 2; ++level)
    {
      std::size_t idx = static_cast<std::size_t>(level);
      streams_[idx]->Step(bar, true, events_[idx]);
      instantWarning_[idx].push_back(streams_[idx]->InstantWarning(bar, closed_));
    }
    morphology_->ClearDirty();
  }

  void EnsureGapSynced() const
  {
    if (!useGapRebuild_) return;
    if (!gapNeedsRebuild_ && morphology_ && gapSyncedSize_ == closed_.Size()) return;
    if (!gapNeedsRebuild_ && morphology_)
    {
      for (int bar = gapSyncedSize_; bar < closed_.Size(); ++bar)
        for (int level = 0; level < 2; ++level)
        {
          std::size_t idx = static_cast<std::size_t>(level);
          instantWarning_[idx].push_back(streams_[idx]->InstantWarning(bar, closed_));
        }
      gapSyncedSize_ = closed_.Size();
      return;
    }
    // 缺口成笔须在当前完整前缀上重建 StrokeStream 缺口前缀计数；共享输入已由增量维护直接复用。
    InitStreams();
    const std::vector<Fractal> &feed = bounded_ ? strokeInputs_ : liveInputs_.fractals;
    for (int level = 0; level < 2; ++level)
      instantWarning_[static_cast<std::size_t>(level)].reserve(static_cast<std::size_t>(closed_.Size()));
    std::size_t k = 0;
    for (int bar = 0; bar < closed_.Size(); ++bar)
    {
      for (; k < feed.size() && feed[k].confirmedAt == bar; ++k) morphology_->AddFractal(k);
      morphology_->Step();
      for (int level = 0; level < 2; ++level)
      {
        std::size_t idx = static_cast<std::size_t>(level);
        streams_[idx]->Step(bar, true, events_[idx]);
        instantWarning_[idx].push_back(streams_[idx]->InstantWarning(bar, closed_));
      }
      morphology_->ClearDirty();
    }
    gapSyncedSize_ = closed_.Size();
    gapNeedsRebuild_ = false;
  }

  FamilyAnalysis BuildClosed() const
  {
    if (cachedClosed_) return *cachedClosed_;
    EnsureGapSynced();
    auto snapshotInputs = std::make_shared<SharedAnalysisInputs>(liveInputs_);
    FamilyAnalysis family;
    auto fit = [](std::vector<int> v, std::size_t n) {
      v.resize(n, -1);
      return v;
    };
    for (int level = 0; level < 2; ++level)
    {
      std::size_t idx = static_cast<std::size_t>(level);
      auto &view = family.levels[idx];
      view.config = levelConfig_;
      view.config.level = static_cast<CenterUnit>(level);
      view.inputs = snapshotInputs;
      const auto &pivots = level == 0 ? morphology_->strokePivots : morphology_->segments.Pivots();
      view.snapshot = SnapshotFromPivots(pivots, morphology_->segments.Pivots(), liveInputs_.energy, view.config);
      view.events = events_[idx];
      view.pivotFinalAt = fit(streams_[idx]->pivotFinalAt, view.snapshot.pivots.size());
      view.centerFinalAt = fit(streams_[idx]->centerFinalAt, view.snapshot.centers.size());
      view.movementFinalAt = fit(streams_[idx]->movementFinalAt, view.snapshot.movements.size());
      view.breakoutFinalAt = fit(streams_[idx]->breakoutFinalAt, view.snapshot.centers.size());
      view.instantWarning = instantWarning_[idx];
      view.segmentEvidences = morphology_->segments.Evidences();
    }
    cachedClosed_ = family;
    return family;
  }

  FamilyAnalysis PreviewOpenBar(float high, float low, float close, float volume) const
  {
    EnsureGapSynced();
    int bar = closed_.Size();
    auto previewInputs = std::make_shared<SharedAnalysisInputs>(liveInputs_);
    BarMerger previewMerger = merger_;
    DynamicsTail previewTail = tail_;
    bool newFractal =
        AppendBarInputs(bar, high, low, close, volume, closed_, previewMerger, *previewInputs, previewTail);

    bool boundedExtends = false;
    if (bounded_ && !newFractal && morphology_)
    {
      const auto &ends = morphology_->strokes.Ends();
      if (!ends.empty())
      {
        const Fractal &last = ends.back();
        boundedExtends = last.kind == Kind::Top ? high > last.high : low < last.low;
      }
    }

    // 快路径：未产生新分型且未触发 Bounded 末端延伸时，结构/信号/事件/定型与闭合态严格一致，
    // 仅追加当根共享输入与即时背驰预警，零污染闭合态。
    if (!newFractal && !boundedExtends)
    {
      FamilyAnalysis preview = BuildClosed();
      for (int level = 0; level < 2; ++level)
      {
        std::size_t idx = static_cast<std::size_t>(level);
        auto &view = preview.levels[idx];
        view.inputs = previewInputs;
        int8_t warning = streams_[idx]->PreviewInstantWarning(bar, high, low, closed_, previewInputs->energy);
        view.instantWarning.push_back(warning);
      }
      return preview;
    }

    // 慢路径：新未闭合K线触发了新分型或 Bounded 末端延伸，复用增量 previewInputs 在副本上完整推进，绝不修改闭合态。
    Series previewSeries = closed_;
    previewSeries.high.push_back(high);
    previewSeries.low.push_back(low);
    previewSeries.close.push_back(close);
    previewSeries.volume.push_back(volume);
    return AnalyzeLevelsWithInputs(previewSeries, std::move(previewInputs), levelConfig_, 3, 0);
  }

  AnalysisConfig config_;
  LevelConfig levelConfig_;
  bool useGapRebuild_ = false;
  bool bounded_ = false;
  Series closed_;
  BarMerger merger_;
  SharedAnalysisInputs liveInputs_;
  DynamicsTail tail_;
  std::vector<Fractal> strokeInputs_;

  mutable std::unique_ptr<MorphologyStream> morphology_;
  mutable std::array<std::unique_ptr<Incremental>, 2> streams_;
  mutable std::array<std::vector<SignalEvent>, 2> events_;
  mutable std::array<std::vector<int8_t>, 2> instantWarning_;
  mutable int gapSyncedSize_ = 0;
  mutable bool gapNeedsRebuild_ = false;
  mutable std::optional<FamilyAnalysis> cachedClosed_;
};

LiveSession::LiveSession(const AnalysisConfig &config) : impl_(std::make_unique<Impl>(config)) {}
LiveSession::~LiveSession() = default;
LiveSession::LiveSession(LiveSession &&) noexcept = default;
LiveSession &LiveSession::operator=(LiveSession &&) noexcept = default;

void LiveSession::PushClosedBar(float high, float low, float close, float volume)
{
  impl_->PushClosedBar(high, low, close, volume);
}

int LiveSession::Size() const
{
  return impl_->closed_.Size();
}

const AnalysisConfig &LiveSession::Config() const
{
  return impl_->config_;
}

const Series &LiveSession::ClosedSeries() const
{
  return impl_->closed_;
}

FamilyAnalysis LiveSession::BuildClosed() const
{
  return impl_->BuildClosed();
}

FamilyAnalysis LiveSession::PreviewOpenBar(float high, float low, float close, float volume) const
{
  return impl_->PreviewOpenBar(high, low, close, volume);
}

}  // namespace chan
