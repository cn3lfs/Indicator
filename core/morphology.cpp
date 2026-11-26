#include "core/morphology.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace chan
{
namespace
{

//----------------------------------------------------------------------------
// 包含处理（第62/65课）
//----------------------------------------------------------------------------

bool Included(float lh, float ll, float rh, float rl)
{
  return (rh <= lh && rl >= ll) || (rh >= lh && rl <= ll);
}

int Direction(float lh, float ll, float rh, float rl)
{
  if (rh > lh && rl > ll) return 1;
  if (rh < lh && rl < ll) return -1;
  return 0;
}

// 序列开头尚无方向时：按高低点差值较大一侧定向，等值向上（原文未定义，见 docs/chan-ambiguity-decisions.md）
int ChooseDirection(float lh, float ll, float rh, float rl, int direction)
{
  if (direction != 0) return direction;
  return std::fabs(rh - lh) >= std::fabs(rl - ll) ? 1 : -1;
}

//----------------------------------------------------------------------------
// 笔（第62/65课）
//----------------------------------------------------------------------------

bool MoreExtreme(const Fractal &base, const Fractal &f)
{
  return base.kind == Kind::Top ? f.high >= base.high : f.low <= base.low;
}

// 跨度：严格笔合并K线差 ≥4；新笔 ≥3 且原始K线差 ≥4；czsc 笔 ≥3（fx_a 首根到 fx_b 末根 ≥6 根）
bool SpanEnough(const Fractal &a, const Fractal &b, const LevelConfig &c, const StrokeGapCounts *gaps)
{
  int bonus=0;
  if(c.analysis.stroke.gap!=GapRule::None)
  {
    if(!gaps || a.index<0 || b.index>=static_cast<int>(gaps->up.size())-1)
      throw std::invalid_argument("缺口成笔须提供完整原始K线");
    const auto &counts=a.kind==Kind::Bottom?gaps->up:gaps->down;
    const auto &large=a.kind==Kind::Bottom?gaps->largeUp:gaps->largeDown;
    bonus=counts[b.index+1]-counts[a.index+1];
    if(c.analysis.stroke.gap==GapRule::Large && large[b.index+1]>large[a.index+1])return true;
  }
  int merged = b.merged - a.merged + bonus;
  int original = b.index - a.index + bonus;
  switch (c.analysis.stroke.rule)
  {
    // 社区/非原文口径，需求方固定；第62/77课独立K线要求不用于此选项。
    case StrokeRule::FourK: return merged >= 3 && original >= 3;
    case StrokeRule::Fractal: return true;
    case StrokeRule::New: return merged >= 3 && original >= 4;
    case StrokeRule::Czsc: return merged >= 3;
    default: return merged >= 4;
  }
}

// 价位推进（第62课：底分型+上升K线+顶分型）
bool PriceProgress(const Fractal &start, const Fractal &end)
{
  return start.kind == Kind::Bottom ? end.high > start.high : end.low < start.low;
}

// czsc ab_include：两端分型K线区间一方包含另一方则不成笔（仅 czsc 笔）
bool Nested(const Fractal &a, const Fractal &b, const LevelConfig &c)
{
  if (c.analysis.stroke.rule != StrokeRule::Czsc) return false;
  return (a.high > b.high && a.low < b.low) || (a.high < b.high && a.low > b.low);
}

bool ValidStroke(const Fractal &a, const Fractal &b, const LevelConfig &c, const StrokeGapCounts *gaps)
{
  // 分型笔只检查顶高于底，不采用第62课上升/下降K线价位推进要求。
  if (c.analysis.stroke.rule == StrokeRule::Fractal)
    return a.kind == Kind::Bottom ? b.high > a.low : a.high > b.low;
  return SpanEnough(a, b, c, gaps) && PriceProgress(a, b) && !Nested(a, b, c);
}

// 社区合并K线包络：包含处理丢弃的影线不阻止笔形成；只查询已确认端点所在的稳定合并K线。
bool BoundedStroke(const Fractal &a, const Fractal &b, const LevelConfig &c, const std::vector<MergedBar> &bars, const StrokeGapCounts *gaps)
{
  if (a.kind == b.kind || a.index >= b.index || !ValidStroke(a, b, c, gaps)) return false;
  if (bars.empty() || a.index < 0 || b.index > bars.back().last) return false;
  float top = a.kind == Kind::Top ? a.high : b.high;
  float bottom = a.kind == Kind::Bottom ? a.low : b.low;
  for (const auto &bar : bars)
  {
    if (bar.last < a.index) continue;
    if (bar.first > b.index) break;
    if (bar.high > top || bar.low < bottom) return false;
  }
  return true;
}

// 收笔点细化：在 (prev, next) 且距 prev 不超过 2×最小跨度的窗口内，取仍能与两侧成笔的最极端同型分型。
// 只读取下标早于 next 的分型，故对分型前缀是因果的。
Fractal RefineOne(const Fractal &prev, const Fractal &cur, const Fractal &next, const std::vector<Fractal> &fractals,
                  const LevelConfig &c, const StrokeGapCounts *gaps)
{
  int minSpan = c.analysis.stroke.rule == StrokeRule::Strict ? 4 : 3;
  Fractal best = cur;
  int maxMerged = c.analysis.stroke.gap==GapRule::None ? prev.merged + 2 * minSpan : next.merged-1;
  auto it = std::upper_bound(fractals.begin(), fractals.end(), prev.index,
                             [](int idx, const Fractal &f) { return idx < f.index; });
  for (; it != fractals.end() && it->index < next.index; ++it)
  {
    const Fractal &f = *it;
    if (f.merged > maxMerged) break;
    if (f.kind != cur.kind) continue;
    if (!ValidStroke(prev, f, c, gaps) || !ValidStroke(f, next, c, gaps)) continue;
    if (MoreExtreme(best, f)) best = f;
  }
  return best;
}

//----------------------------------------------------------------------------
// 线段（第65/67/71课）
//----------------------------------------------------------------------------

struct Range
{
  float high, low;
};

Range Between(const Pivot &a, const Pivot &b)
{
  float pa = a.Price(), pb = b.Price();
  return pa > pb ? Range{pa, pb} : Range{pb, pa};
}

bool Overlap(float l1, float h1, float l2, float h2) { return l1 <= h2 && l2 <= h1; }

bool MoreExtremePivot(const Pivot &base, const Pivot &p)
{
  return base.kind == Kind::Top ? p.high >= base.high : p.low <= base.low;
}

// 特征序列元素：以向上笔开始的线段，其向下笔为元素（反之亦然）
struct Element
{
  std::size_t inner, outer, highAt, lowAt, firstInner, lastInner;
  float high, low;
};

bool MakeElement(const std::vector<Pivot> &p, std::size_t start, std::size_t k, std::size_t size, Element &e)
{
  if (start + 2 + 2 * k >= size) return false;
  e.inner = start + 1 + 2 * k;
  e.outer = start + 2 + 2 * k;
  e.firstInner = e.lastInner = e.inner;
  Range r = Between(p[e.inner], p[e.outer]);
  e.high = r.high;
  e.low = r.low;
  bool innerHigher = p[e.inner].Price() >= p[e.outer].Price();
  e.highAt = innerHigher ? e.inner : e.outer;
  e.lowAt = innerHigher ? e.outer : e.inner;
  return true;
}

// 特征序列包含处理始终按原线段方向（第67课）：向上线段高高/低高，向下线段低低/高低
void MergeElement(Element &last, const Element &cur, int dir)
{
  if (dir > 0)
  {
    if (cur.high >= last.high) { last.high = cur.high; last.highAt = cur.highAt; }
    if (cur.low >= last.low) { last.low = cur.low; last.lowAt = cur.lowAt; }
  }
  else
  {
    if (cur.high <= last.high) { last.high = cur.high; last.highAt = cur.highAt; }
    if (cur.low <= last.low) { last.low = cur.low; last.lowAt = cur.lowAt; }
  }
  last.outer = cur.outer;
  last.lastInner = cur.inner;  // 社区显示映射，合并价格与极值归属不变。
}

// 标准特征序列分型的逐个假设（第67/71课）：假设转折点前后的第一、二元素不做包含处理；
// 第一元素为其前各元素按原线段方向合并后的末元素，第二元素（自转折点出发的一笔）与其后被包含元素
// 按原线段方向合并，第三元素为其后首个非包含元素。合并改变转折极值的假设留给后续元素作为转折点。
class FeatureScan
{
public:
  FeatureScan(const std::vector<Pivot> &p, std::size_t start, int dir, std::size_t limit, Horizon &h)
    : p_(p), start_(start), size_(std::min(limit, p.size())), dir_(dir), h_(h) {}

  // 找下一个分型：first 为第一元素，second 为合并后的第二元素，raw 为第二元素原始笔，third 为第三元素
  bool Next(Element &first, Element &second, Element &raw, Element &third)
  {
    for (;;)
    {
      Element mid;
      if (!Make(k_, mid)) return false;
      if (k_++ == 0)
      {
        left_ = mid;
        continue;
      }
      Element m = mid, right;
      std::size_t j = k_;
      bool found = false;
      while (Make(j, right))
      {
        if (!Included(m.high, m.low, right.high, right.low))
        {
          found = true;
          break;
        }
        MergeElement(m, right, dir_);
        j++;
      }
      if (!found) return false;
      bool kept = dir_ > 0 ? m.high == mid.high : m.low == mid.low;
      if (dir_ > 0) m.highAt = mid.highAt; else m.lowAt = mid.lowAt;
      Element l = left_;
      if (Included(left_.high, left_.low, mid.high, mid.low)) MergeElement(left_, mid, dir_);
      else left_ = mid;
      // 第二元素包含第一元素时二者不合并（第71课），只需转折极值超过第一元素且第三元素整体回落
      // （指南特例一）；未包含时与标准分型等价
      bool fractal = dir_ > 0 ? m.high > l.high && right.high < m.high && right.low < m.low
                              : m.low < l.low && right.low > m.low && right.high > m.high;
      if (kept && fractal)
      {
        first = l;
        second = m;
        raw = mid;
        third = right;
        return true;
      }
    }
  }

private:
  bool Make(std::size_t k, Element &e)
  {
    if (!MakeElement(p_, start_, k, size_, e))
    {
      if (size_ == p_.size()) h_.Bound();  // 因端点耗尽而止：结果依赖数据尽头
      return false;
    }
    h_.Read(e.outer);
    return true;
  }

  const std::vector<Pivot> &p_;
  std::size_t start_, size_, k_ = 0;
  int dir_;
  Horizon &h_;
  Element left_{};
};

// featureMerged（社区/旧口径）：特征序列按走势方向连续合并，转折点两侧元素也可合并；惰性构建
class FeatureSequence
{
public:
  FeatureSequence(const std::vector<Pivot> &p, std::size_t start, std::size_t limit, Horizon &h)
    : p_(p), start_(start), size_(std::min(limit, p.size())), h_(h) {}

  // 使 seq[k] 定型（其后已有非包含新元素或元素耗尽）；返回 seq[k] 是否存在
  bool Settle(std::size_t k)
  {
    while (seq.size() <= k + 1)
    {
      Element cur;
      if (!MakeElement(p_, start_, next_, size_, cur))
      {
        if (size_ == p_.size()) h_.Bound();  // 因端点耗尽而止：结果依赖数据尽头
        break;
      }
      h_.Read(cur.outer);
      next_++;
      if (seq.empty())
      {
        seq.push_back(cur);
        continue;
      }
      Element &last = seq.back();
      if (Included(last.high, last.low, cur.high, cur.low))
      {
        int d = ChooseDirection(last.high, last.low, cur.high, cur.low, direction_);
        if (d >= 0)
        {
          if (cur.high >= last.high) { last.high = cur.high; last.highAt = cur.highAt; }
          if (cur.low >= last.low) { last.low = cur.low; last.lowAt = cur.lowAt; }
        }
        else
        {
          if (cur.high <= last.high) { last.high = cur.high; last.highAt = cur.highAt; }
          if (cur.low <= last.low) { last.low = cur.low; last.lowAt = cur.lowAt; }
        }
        last.outer = cur.outer;
        last.lastInner = cur.inner;  // 社区显示映射，合并价格与极值归属不变。
        if (direction_ == 0) direction_ = d;
        continue;
      }
      int d = Direction(last.high, last.low, cur.high, cur.low);
      if (d != 0) direction_ = d;
      seq.push_back(cur);
    }
    return seq.size() > k;
  }

  std::vector<Element> seq;

private:
  const std::vector<Pivot> &p_;
  std::size_t start_, size_, next_ = 0;
  Horizon &h_;
  int direction_ = 0;
};

// 以向上笔开始的线段只考察特征序列顶分型，向下只考察底分型（第67课）
bool FeatureFractal(const Element &l, const Element &m, const Element &r, int dir)
{
  if (dir > 0) return m.high > l.high && m.high > r.high && m.low > l.low && m.low > r.low;
  return m.low < l.low && m.low < r.low && m.high < l.high && m.high < r.high;
}

// featureMerged 的分型扫描：缺口按合并后的第一、二元素判断
class MergedScan
{
public:
  MergedScan(const std::vector<Pivot> &p, std::size_t start, int dir, std::size_t limit, Horizon &h)
    : fs_(p, start, limit, h), dir_(dir) {}
  bool Next(Element &first, Element &second, Element &raw, Element &third)
  {
    while (fs_.Settle(i_ + 1))
    {
      const std::vector<Element> &s = fs_.seq;
      std::size_t i = i_++;
      if (!FeatureFractal(s[i - 1], s[i], s[i + 1], dir_)) continue;
      first = s[i - 1];
      second = raw = s[i];
      third = s[i + 1];
      return true;
    }
    return false;
  }

private:
  FeatureSequence fs_;
  int dir_;
  std::size_t i_ = 1;
};

template <class Scan>
bool AnyFeatureFractal(const std::vector<Pivot> &p, std::size_t start, int dir, std::size_t limit, Horizon &h,
                       int *reverseConfirmBar = nullptr)
{
  Scan fs(p, start, dir, limit, h);
  Element first, second, raw, third;
  if (!fs.Next(first, second, raw, third)) return false;
  if (reverseConfirmBar)
  {
    const Pivot &confirm = p[third.outer];
    *reverseConfirmBar = confirm.fractalAt >= 0 ? confirm.fractalAt : confirm.index;
  }
  return true;
}

FeatureSpan MakeFeatureSpan(const std::vector<Pivot> &p, const Element &elem)
{
  FeatureSpan span;
  span.startPivot = static_cast<int>(elem.firstInner);
  span.endPivot = static_cast<int>(elem.outer);
  span.startBar = p[elem.firstInner].index;
  span.endBar = p[elem.outer].index;
  span.high = elem.high;
  span.low = elem.low;
  return span;
}

void PushEvidence(std::vector<SegmentEvidence> &evidences, std::size_t outSize, int pivotBar, int dir,
                  SegmentBreakReason reason)
{
  SegmentEvidence ev;
  ev.segmentPivot = static_cast<int>(outSize) - 1;
  ev.pivotBar = pivotBar;
  ev.direction = dir;
  ev.reason = reason;
  evidences.push_back(ev);
}

void ReviseLastEvidence(std::vector<SegmentEvidence> &evidences, int pivotBar)
{
  if (evidences.empty()) return;
  SegmentEvidence &ev = evidences.back();
  ev.pivotBar = pivotBar;
  ev.reason = SegmentBreakReason::StartBreakRevise;
  ev.hasGap = false;
  ev.reverseConfirmBar = -1;
  ev.e1 = FeatureSpan{};
  ev.e2 = FeatureSpan{};
  ev.e3 = FeatureSpan{};
}

// 线段终点（第67课）：无缺口在分型极值结束；有缺口须反向特征序列分型确认，且须在原线段
// 再创新极值之前出现（第67/71课；与极值持平不算突破）
struct SegmentBoundary
{
  int extreme = -1;
  int firstIndex = -1;
  int lastIndex = -1;
  SegmentEvidence evidence;
};

template <class Scan>
SegmentBoundary FindSegmentEnd(const std::vector<Pivot> &p, std::size_t start, int dir, Horizon &h)
{
  Scan fs(p, start, dir, p.size(), h);
  Element first, second, raw, third;
  while (fs.Next(first, second, raw, third))
  {
    std::size_t end = dir > 0 ? second.highAt : second.lowAt;
    // 线段终点须是段内极值（第67课）：早先缺口分型未获确认也未被新极值破坏时，
    // 其后较不极端的分型不能结束本段，须等待确认或新极值
    bool extreme = true;
    for (std::size_t k = start + 1; k < end && extreme; k += 2)
      if (MoreExtremePivot(p[end], p[k]) && p[k].Price() != p[end].Price()) extreme = false;
    if (!extreme) continue;
    SegmentBoundary boundary;
    boundary.extreme = static_cast<int>(end);
    boundary.firstIndex = p[second.firstInner].index;
    boundary.lastIndex = p[second.lastInner].index;
    boundary.evidence.pivotBar = p[end].index;
    boundary.evidence.direction = dir;
    boundary.evidence.e1 = MakeFeatureSpan(p, first);
    boundary.evidence.e2 = MakeFeatureSpan(p, second);
    boundary.evidence.e3 = MakeFeatureSpan(p, third);
    // 缺口：合并后的第一元素与第二元素原始笔之间无重合（第67课）
    if (Overlap(first.low, first.high, raw.low, raw.high))
    {
      boundary.evidence.reason = SegmentBreakReason::FeatureNoGap;
      boundary.evidence.hasGap = false;
      return boundary;
    }
    std::size_t limit = end + 2;
    while (limit < p.size() && !(MoreExtremePivot(p[end], p[limit]) && p[limit].Price() != p[end].Price()))
    {
      limit += 2;
    }
    // 视界：反向分型若在 r 处找到，结论只依赖到 r 为止的数据（r 之后的新极值不会早于该分型）；
    // 未找到时依赖到 limit（再创新极值处）为止，扫描到数据尽头则无界
    // 再创新极值的那一笔可作反向分型第三元素：它越过第二元素极值时分型已成立，早于新极值出现
    Horizon reverse;
    int revBar = -1;
    if (AnyFeatureFractal<Scan>(p, end, -dir, std::min(limit + 1, p.size()), reverse, &revBar))
    {
      h.Read(reverse.max);
      boundary.evidence.reason = SegmentBreakReason::FeatureGapConfirm;
      boundary.evidence.hasGap = true;
      boundary.evidence.reverseConfirmBar = revBar;
      return boundary;
    }
    if (limit < p.size()) h.Read(limit); else h.Bound();
    h.Read(reverse.max);
    if (reverse.unbounded) h.Bound();
  }
  h.Bound();
  return {};
}

// 线段前提：前三笔有重叠（第65课）
bool FirstThreeOverlap(const std::vector<Pivot> &p, std::size_t start, Horizon &h)
{
  if (start + 3 >= p.size())
  {
    h.Bound();
    return false;
  }
  h.Read(start + 3);
  Range a = Between(p[start], p[start + 1]);
  Range b = Between(p[start + 1], p[start + 2]);
  Range c = Between(p[start + 2], p[start + 3]);
  return std::max({a.low, b.low, c.low}) <= std::min({a.high, b.high, c.high});
}

// 起点在 (start, limit) 内被更极端的同型端点突破 → 前线段延续（第71课）；返回最极端者
std::size_t StartBreak(const std::vector<Pivot> &p, std::size_t start, std::size_t limit, Horizon &h)
{
  std::size_t best = start;
  if (limit > p.size()) h.Bound();
  for (std::size_t i = start + 2; i < limit && i < p.size(); i += 2)
  {
    h.Read(i);
    if (p[i].kind == p[best].kind && MoreExtremePivot(p[best], p[i]) && p[i].Price() != p[best].Price())
    {
      best = i;
    }
  }
  return best;
}

bool BrokenByProtect(int dir, const Pivot &protect, const Pivot &p)
{
  if (dir > 0 && p.kind == Kind::Bottom) return p.low < protect.low;
  if (dir < 0 && p.kind == Kind::Top) return p.high > protect.high;
  return false;
}

Pivot ToPivot(const Fractal &f)
{
  Pivot p;
  p.kind = f.kind;
  p.index = f.index;
  p.high = f.high;
  p.low = f.low;
  p.fractalAt = f.extensionOnly ? -1 : f.confirmedAt;
  p.extensionOnly = f.extensionOnly;
  return p;
}

}  // namespace

//----------------------------------------------------------------------------

bool BarMerger::Push(int index, float high, float low)
{
  MergedBar bar{index, index, index, index, high, low};
  if (bars_.empty())
  {
    bars_.push_back(bar);
    return true;
  }
  MergedBar &last = bars_.back();
  if (Included(last.high, last.low, high, low))
  {
    // 向上取高高/低取高，向下取低低/高取低（第62课）
    int d = ChooseDirection(last.high, last.low, high, low, direction_);
    if (d >= 0)
    {
      if (high >= last.high) { last.high = high; last.highAt = index; }
      if (low >= last.low) { last.low = low; last.lowAt = index; }
    }
    else
    {
      if (high <= last.high) { last.high = high; last.highAt = index; }
      if (low <= last.low) { last.low = low; last.lowAt = index; }
    }
    last.last = index;
    if (direction_ == 0) direction_ = d;
    return false;
  }
  int d = Direction(last.high, last.low, high, low);
  if (d != 0) direction_ = d;
  bars_.push_back(bar);
  return true;
}

std::vector<MergedBar> MergeBars(const Series &s)
{
  BarMerger m;
  for (int i = 0; i < s.Size(); i++)
  {
    m.Push(i, s.high[static_cast<std::size_t>(i)], s.low[static_cast<std::size_t>(i)]);
  }
  return m.Bars();
}

std::vector<Fractal> DetectFractals(const std::vector<MergedBar> &bars)
{
  std::vector<Fractal> out;
  for (std::size_t i = 1; i + 1 < bars.size(); i++)
  {
    const MergedBar &l = bars[i - 1], &m = bars[i], &r = bars[i + 1];
    Kind kind;
    if (m.high > l.high && m.high > r.high && m.low > l.low && m.low > r.low)
      kind = Kind::Top;
    else if (m.low < l.low && m.low < r.low && m.high < l.high && m.high < r.high)
      kind = Kind::Bottom;
    else
      continue;
    Fractal f;
    f.kind = kind;
    f.index = kind == Kind::Top ? m.highAt : m.lowAt;
    f.merged = static_cast<int>(i);
    f.high = m.high;
    f.low = m.low;
    f.confirmedAt = r.first;
    // 无包含K线下顶底必交替；保留同型合并仅作防御
    if (!out.empty() && out.back().kind == kind)
    {
      if (MoreExtreme(out.back(), f)) out.back() = f;
      continue;
    }
    out.push_back(f);
  }
  return out;
}

std::vector<Fractal> StrokeInputs(const std::vector<Fractal> &fractals, const Series &source, const LevelConfig &config)
{
  if (!(config.analysis.stroke.endpoint == chan::StrokeEnd::Bounded)) return fractals;
  std::vector<Fractal> out;
  std::size_t k = 0;
  for (int bar = 0; bar < source.Size(); ++bar)
  {
    // 当根H/L只延伸末端；先处理候选再处理当根确认的真实分型，不读取未来包含方向。
    for (Kind kind : {Kind::Top, Kind::Bottom})
    {
      Fractal f;
      f.kind = kind; f.index = bar; f.high = source.high[bar]; f.low = source.low[bar];
      f.confirmedAt = bar; f.extensionOnly = true;
      out.push_back(f);
    }
    while (k < fractals.size() && fractals[k].confirmedAt == bar) out.push_back(fractals[k++]);
  }
  return out;
}

StrokeStream::StrokeStream(const std::vector<Fractal> &fractals, const LevelConfig &config,
                           const Series *source, const std::vector<MergedBar> *bars)
  : boundSource_(bars), source_(source), fractals_(&fractals), config_(config)
{
  if(config.analysis.stroke.gap==GapRule::None)return;
  if(!source)throw std::invalid_argument("缺口成笔须提供原始K线");
  if(config.analysis.stroke.rule==StrokeRule::Fractal)throw std::invalid_argument("分型笔不支持缺口跨度");
  std::size_t n=source->high.size();
  gaps_.up.resize(n+1);gaps_.down.resize(n+1);gaps_.largeUp.resize(n+1);gaps_.largeDown.resize(n+1);
  for(std::size_t i=0;i<n;++i)
  {
    bool up=i>0 && source->low[i]>source->high[i-1];
    bool down=i>0 && source->high[i]<source->low[i-1];
    // 社区/非原文：严格超过阈值；float输入的等比例边界按同精度比较。
    bool largeUp=up && source->high[i-1]>0 && (source->low[i]-source->high[i-1])/source->high[i-1]>config.analysis.stroke.gapThreshold;
    bool largeDown=down && source->low[i-1]>0 && (source->low[i-1]-source->high[i])/source->low[i-1]>config.analysis.stroke.gapThreshold;
    gaps_.up[i+1]=gaps_.up[i]+up;gaps_.down[i+1]=gaps_.down[i]+down;
    gaps_.largeUp[i+1]=gaps_.largeUp[i]+largeUp;gaps_.largeDown[i+1]=gaps_.largeDown[i]+largeDown;
  }
}

int StrokeStream::Add(std::size_t k)
{
  if (config_.analysis.stroke.endpoint == StrokeEnd::Second) return AddSecond(k);
  if ((config_.analysis.stroke.endpoint == chan::StrokeEnd::Bounded)) return AddBounded(k);
  const Fractal &f = (*fractals_)[k];
  std::size_t changed;
  if (raw_.empty())
  {
    raw_.push_back(f);
    ends_.push_back(f);
    return 0;
  }
  const Fractal &last = raw_.back();
  if (f.kind == last.kind)
  {
    // 同型：严格收笔取更极端者延伸端点（中继）
    if (!(config_.analysis.stroke.endpoint == StrokeEnd::Extreme && MoreExtreme(last, f))) return -1;
    raw_.back() = f;
    ends_.back() = f;
  }
  else if (ValidStroke(last, f, config_, &gaps_))
  {
    raw_.push_back(f);  // 新端点；不达标的反向分型忽略，不弹出已成笔端点（第65课）
    ends_.push_back(f);
  }
  else
  {
    return -1;
  }
  // 末端点永不细化；其前一端点的“下一端点”变了，须按已定型的前前端点重新细化
  changed = raw_.size() - 1;
  if (config_.analysis.stroke.endpoint == StrokeEnd::Extreme && config_.analysis.stroke.rule != StrokeRule::Fractal && raw_.size() >= 3)
  {
    std::size_t i = raw_.size() - 2;
    Fractal refined = RefineOne(ends_[i - 1], raw_[i], raw_[i + 1], *fractals_, config_, &gaps_);
    if (refined.index != ends_[i].index || refined.kind != ends_[i].kind) changed = i;
    ends_[i] = refined;
  }
  return static_cast<int>(changed);
}

// 社区/非原文：只在极值跨度不足时，以其后相邻次高/次低收笔，不向前细化。
int StrokeStream::AddSecond(std::size_t k)
{
  const Fractal &f = (*fractals_)[k];
  if (f.extensionOnly) return -1;
  auto reset = [&]() { secondExtreme_.reset(); secondEligible_ = false; secondTried_ = false; };
  if (raw_.empty())
  {
    raw_.push_back(f); ends_.push_back(f);
    return 0;
  }
  const Fractal &last = raw_.back();
  if (f.kind == last.kind)
  {
    if (!MoreExtreme(last, f)) return -1;
    if (raw_.size() >= 2 && !ValidStroke(raw_[raw_.size()-2], f, config_, &gaps_)) return -1;
    raw_.back() = f; ends_.back() = f;
    reset();
    return static_cast<int>(raw_.size()-1);
  }
  bool extreme = !secondExtreme_ || MoreExtreme(*secondExtreme_, f);
  if (!extreme)
  {
    if (secondTried_) return -1;
    secondTried_ = true;
    if (!secondEligible_ || !ValidStroke(last, f, config_, &gaps_)) return -1;
  }
  else if (!ValidStroke(last, f, config_, &gaps_))
  {
    secondExtreme_ = f;
    secondEligible_ = config_.analysis.stroke.rule != StrokeRule::Fractal &&
      !SpanEnough(last, f, config_, &gaps_) && PriceProgress(last, f) && !Nested(last, f, config_);
    secondTried_ = false;
    return -1;
  }
  raw_.push_back(f); ends_.push_back(f);
  reset();
  return static_cast<int>(raw_.size()-1);
}

int StrokeStream::AddBounded(std::size_t k)
{
  if (!source_) throw std::invalid_argument("bounded strokes require source series");
  if (!boundSource_ && boundedBars_.empty()) boundedBars_ = MergeBars(*source_);
  const auto &bounds = boundSource_ ? *boundSource_ : boundedBars_;
  const Fractal &f = (*fractals_)[k];
  if (f.extensionOnly)
  {
    if (ends_.empty() || f.kind != ends_.back().kind || f.index <= ends_.back().index) return -1;
    bool beyond = f.kind == Kind::Top ? f.high > ends_.back().high : f.low < ends_.back().low;
    if (!beyond) return -1;
    ends_.back() = f;  // 未确认候选不写入raw_，不参与跨度、反向成笔与端点细化。
    return static_cast<int>(ends_.size() - 1);
  }
  boundedFractals_.push_back(f);
  if (raw_.empty()) { raw_.push_back(f); ends_.push_back(f); return 0; }
  std::size_t oldTail = ends_.size() - 1;
  bool hadCandidate = ends_.back().extensionOnly;
  const Fractal last = raw_.back();
  if (f.kind == last.kind)
  {
    // 未收笔端点照常同型延伸；不对其施加左侧包络门槛。
    if (!MoreExtreme(last, f)) return -1;
    raw_.back() = f;
  }
  else
  {
    if (!BoundedStroke(last, f, config_, bounds, &gaps_)) return -1;
    raw_.push_back(f);
  }
  std::size_t changed = raw_.size() - 1;
  if (hadCandidate) changed = std::min(changed, oldTail);
  // 延伸可能越过此前跳过的反向极值：优先用已确认分型修正起点，左右均合法才接受；
  // 不能修正时撤掉被破坏的尾部两笔，再从较早端点接续。
  // 不能把不满足包络的笔留在历史里，也不能冻结末端等待一个永远不存在的合法反向笔。
  while (raw_.size() >= 2 && !BoundedStroke(raw_[raw_.size()-2], raw_.back(), config_, bounds, &gaps_))
  {
    std::size_t n = raw_.size();
    Fractal start = raw_[n-2];
    bool repaired = false;
    for (const auto &candidate : boundedFractals_)
    {
      if (candidate.kind != start.kind || candidate.index < start.index || candidate.index >= f.index ||
          !MoreExtreme(start, candidate)) continue;
      if (n >= 3 && !BoundedStroke(raw_[n-3], candidate, config_, bounds, &gaps_)) continue;
      if (!BoundedStroke(candidate, f, config_, bounds, &gaps_)) continue;
      start = candidate; repaired = true;
    }
    if (repaired)
    {
      raw_[n-2] = start;
      changed = std::min(changed, n-2);
      break;
    }
    // 仅撤销失效尾部两端点，保留较早同型锚点。旧实现保留f而删除锚点，
    // 将中间跳过的极值带入越来越长的伪连接，递归误删整段合法历史。
    std::size_t anchor = n >= 3 ? n-3 : 0;
    Fractal base = raw_[anchor];
    raw_.resize(anchor+1);
    changed = std::min(changed, anchor);
    if (base.kind == f.kind && MoreExtreme(base,f))
    {
      raw_.back() = f;
      continue;  // 只继续复核确实被本次延伸改变的入笔。
    }
    // 从保留锚点重建：此前跨度不足而跳过的反向分型现在可能可成笔。
    // 只在当前已确认分型范围选合法最极值，不用未来分型，也不把f强接到前缀。
    for (int leg=0; leg<2; ++leg)
    {
      const Fractal start = raw_.back();
      bool found=false;
      Fractal best;
      for (const auto &candidate : boundedFractals_)
      {
        if (candidate.index <= start.index || candidate.index > f.index || candidate.kind == start.kind) continue;
        if (!BoundedStroke(start,candidate,config_,bounds,&gaps_)) continue;
        if (!found || MoreExtreme(best,candidate)) { best=candidate;found=true; }
      }
      if (!found) break;
      raw_.push_back(best);
    }
    break;

  }
  // 百万位1可回退尾部链，不沿用默认的“后两端点出现即定型”承诺（决策表）。
  ends_ = raw_;
  return static_cast<int>(changed);
}

std::vector<Fractal> BuildStrokeEnds(const std::vector<Fractal> &fractals, const LevelConfig &c, const Series *source)
{
  StrokeStream s(fractals, c, source);
  for (std::size_t k = 0; k < fractals.size(); k++) s.Add(k);
  return s.Ends();
}

std::vector<Pivot> StrokePivots(const std::vector<Fractal> &ends)
{
  std::vector<Pivot> out;
  for (const Fractal &f : ends)
  {
    if (out.empty() || out.back().index != f.index) out.push_back(ToPivot(f));
  }
  // 单个端点不构成笔
  if (out.size() < 2) out.clear();
  return out;
}

// 线段流：每划出一段前记录检查点（状态 + 至此的读取视界）。输入从 dirty 起变化时，
// 从视界早于 dirty 的最后检查点续算；批量划分即空状态下 Update(strokes, 0)。
int SegmentStream::Update(const std::vector<Pivot> &s, std::size_t dirty)
{
  while (!checkpoints_.empty() && !checkpoints_.back().horizon.Before(dirty)) checkpoints_.pop_back();
  // 续算只改写检查点处的末元素及其后；只保留并比较这段尾部
  std::size_t keep = checkpoints_.empty() ? 0 : (checkpoints_.back().outSize > 0 ? checkpoints_.back().outSize - 1 : 0);
  std::vector<Pivot> oldTail(out_.begin() + static_cast<std::ptrdiff_t>(std::min(keep, out_.size())), out_.end());
  if (checkpoints_.empty())
  {
    out_.clear();
    evidences_.clear();
    horizon_ = Horizon();
    if (method_ != SegmentMethod::Heuristic) RunFeature(s, true); else RunHeuristic(s, true);
  }
  else
  {
    Checkpoint cp = checkpoints_.back();
    checkpoints_.pop_back();  // 续算会重新记录它
    out_.resize(cp.outSize);
    if (!out_.empty()) out_.back() = cp.outBack;
    evidences_.resize(cp.evidenceSize);
    if (cp.hasEvidenceBack && !evidences_.empty()) evidences_.back() = cp.evidenceBack;
    horizon_ = cp.horizon;
    start_ = cp.start;
    i_ = cp.i;
    has_ = cp.has;
    candidate_ = cp.candidate;
    protect_ = cp.protect;
    if (method_ != SegmentMethod::Heuristic) RunFeature(s, false); else RunHeuristic(s, false);
  }
  std::size_t k = 0;
  while (k < oldTail.size() && keep + k < out_.size() && oldTail[k].index == out_[keep + k].index &&
         oldTail[k].kind == out_[keep + k].kind &&
         oldTail[k].firstFeatureIndex == out_[keep + k].firstFeatureIndex &&
         oldTail[k].lastFeatureIndex == out_[keep + k].lastFeatureIndex)
    k++;
  return (k == oldTail.size() && keep + k == out_.size()) ? -1 : static_cast<int>(keep + k);
}

std::size_t SegmentStream::FinalCount(std::size_t inputFinal) const
{
  for (std::size_t k = checkpoints_.size(); k-- > 0;)
    if (checkpoints_[k].horizon.Before(inputFinal))
      return checkpoints_[k].outSize > 0 ? checkpoints_[k].outSize - 1 : 0;  // 末元素仍可能被起点顺延替换
  return 0;
}

Horizon SegmentStream::HorizonAfter(std::size_t k) const
{
  for (const Checkpoint &cp : checkpoints_)
    if (cp.outSize > k + 1) return cp.horizon;
  Horizon h;
  h.Bound();
  return h;
}

void SegmentStream::Save()
{
  Checkpoint cp;
  cp.start = start_;
  cp.i = i_;
  cp.has = has_;
  cp.candidate = candidate_;
  cp.protect = protect_;
  cp.outSize = out_.size();
  if (!out_.empty()) cp.outBack = out_.back();
  cp.evidenceSize = evidences_.size();
  cp.hasEvidenceBack = !evidences_.empty();
  if (cp.hasEvidenceBack) cp.evidenceBack = evidences_.back();
  cp.horizon = horizon_;
  checkpoints_.push_back(cp);
}

// 特征序列法（第65/67/71课）：前三笔有重叠的起点开始，依次定位线段终点；首段起点被破则顺延，已确认分界点不回改
void SegmentStream::RunFeature(const std::vector<Pivot> &s, bool fresh)
{
  if (fresh)
  {
    if (s.size() < 4)
    {
      horizon_.Bound();
      return;
    }
    start_ = 0;
    while (start_ + 3 < s.size() && !FirstThreeOverlap(s, start_, horizon_)) start_++;
    if (start_ + 3 >= s.size())
    {
      horizon_.Bound();
      return;
    }
    out_.push_back(s[start_]);
  }
  while (start_ + 3 < s.size())
  {
    Save();
    int dir = s[start_].kind == Kind::Bottom ? 1 : -1;
    SegmentBoundary boundary = method_ == SegmentMethod::FeatureMerged
      ? FindSegmentEnd<MergedScan>(s, start_, dir, horizon_) : FindSegmentEnd<FeatureScan>(s, start_, dir, horizon_);
    int end = boundary.extreme;
    std::size_t limit = end < 0 ? s.size() : static_cast<std::size_t>(end) + 1;
    std::size_t extreme = StartBreak(s, start_, limit, horizon_);
    if (extreme != start_ && out_.size() > 1 && startBreak_ != SegmentStartBreak::Revise)
    {
      // 起点已是按第67课两种情况确认的分界点（第71课当下程序），一笔不能破坏线段（第64课），
      // 小级别服从大级别：不回改前段；本段在被破之前的最极端反向端点结束，从该点续划。
      // Stroke：若自该端点出发的一笔直接破坏起点，这一笔升级为线段（指南9.2方法C，非原文）。
      std::size_t brk = start_ + 2;
      while (!(MoreExtremePivot(s[start_], s[brk]) && s[brk].Price() != s[start_].Price())) brk += 2;
      std::size_t top = start_ + 1;
      for (std::size_t i = start_ + 3; i < brk; i += 2)
        if (MoreExtremePivot(s[top], s[i])) top = i;
      if (top >= start_ + 3 && FirstThreeOverlap(s, start_, horizon_))
      {
        if (out_.back().index != s[top].index)
        {
          out_.push_back(s[top]);
          PushEvidence(evidences_, out_.size(), out_.back().index, dir, SegmentBreakReason::StartBreakKeep);
        }
        start_ = top;
        if (startBreak_ == SegmentStartBreak::Stroke && brk == top + 1)
        {
          out_.push_back(s[brk]);
          PushEvidence(evidences_, out_.size(), out_.back().index, -dir, SegmentBreakReason::StartBreakStroke);
          start_ = brk;
        }
        continue;
      }
    }
    if (extreme != start_)
    {
      out_.back() = s[extreme];
      ReviseLastEvidence(evidences_, out_.back().index);
      start_ = extreme;
      continue;
    }
    if (end < 0 || static_cast<std::size_t>(end) <= start_ || !FirstThreeOverlap(s, start_, horizon_)) return;
    if (out_.back().index != s[static_cast<std::size_t>(end)].index)
    {
      Pivot pivot = s[static_cast<std::size_t>(end)];
      pivot.firstFeatureIndex = boundary.firstIndex;
      pivot.lastFeatureIndex = boundary.lastIndex;
      out_.push_back(pivot);
      SegmentEvidence ev = boundary.evidence;
      ev.segmentPivot = static_cast<int>(out_.size()) - 1;
      ev.pivotBar = out_.back().index;
      ev.direction = dir;
      evidences_.push_back(ev);
    }
    start_ = static_cast<std::size_t>(end);
  }
}

// 保护点启发式：至少三笔后出现反向候选点，其后被保护点反向突破即确认转折
void SegmentStream::RunHeuristic(const std::vector<Pivot> &s, bool fresh)
{
  if (fresh)
  {
    if (s.size() < 4)
    {
      horizon_.Bound();
      return;
    }
    out_.push_back(s[0]);
    start_ = 0;
    i_ = 1;
    has_ = false;
    candidate_ = protect_ = 0;
    Save();
  }
  while (i_ < s.size())
  {
    horizon_.Read(i_);
    int dir = s[start_].kind == Kind::Bottom ? 1 : -1;
    // 第71课：新段确立前先破了起点（向上段出现更低的底 / 向下段出现更高的顶），起点不是分界点，
    // 前一段延续 → 起点顺延到该端点后重新考察（与极值持平不算突破）
    if (s[i_].kind == s[start_].kind && MoreExtremePivot(s[start_], s[i_]) && s[i_].Price() != s[start_].Price())
    {
      // 已确认分界点不回改（与特征序列法同口径）：本段在被破前最极端反向端点结束
      std::size_t top = start_ + 1;
      for (std::size_t k = start_ + 3; k < i_; k += 2)
        if (MoreExtremePivot(s[top], s[k])) top = k;
      if (out_.size() > 1 && top >= start_ + 3 && startBreak_ != SegmentStartBreak::Revise)
      {
        if (out_.back().index != s[top].index)
        {
          out_.push_back(s[top]);
          PushEvidence(evidences_, out_.size(), out_.back().index, dir, SegmentBreakReason::StartBreakKeep);
        }
        start_ = top;
        if (startBreak_ == SegmentStartBreak::Stroke && i_ == top + 1)
        {
          out_.push_back(s[i_]);
          PushEvidence(evidences_, out_.size(), out_.back().index, -dir, SegmentBreakReason::StartBreakStroke);
          start_ = i_;
        }
        has_ = false;
        i_ = start_ + 1;
        Save();
        continue;
      }
      out_.back() = s[i_];
      ReviseLastEvidence(evidences_, out_.back().index);
      start_ = i_;
      has_ = false;
      i_ = start_ + 1;
      continue;
    }
    if (!has_)
    {
      if (i_ - start_ >= 3 && s[i_].kind != s[start_].kind)
      {
        candidate_ = i_;
        protect_ = i_ - 1;
        has_ = true;
      }
      i_++;
      continue;
    }
    if (s[i_].kind == s[candidate_].kind && MoreExtremePivot(s[candidate_], s[i_]))
    {
      candidate_ = i_;
      protect_ = i_ - 1;
      i_++;
      continue;
    }
    if (BrokenByProtect(dir, s[protect_], s[i_]))
    {
      if (out_.back().index != s[candidate_].index)
      {
        out_.push_back(s[candidate_]);
        PushEvidence(evidences_, out_.size(), out_.back().index, dir, SegmentBreakReason::Heuristic);
      }
      start_ = candidate_;
      has_ = false;
      i_ = start_ + 1;
      Save();
      continue;
    }
    i_++;
  }
  horizon_.Bound();
  if (has_ && out_.back().index != s[candidate_].index)
  {
    int dir = s[start_].kind == Kind::Bottom ? 1 : -1;
    out_.push_back(s[candidate_]);
    PushEvidence(evidences_, out_.size(), out_.back().index, dir, SegmentBreakReason::Heuristic);
  }
}

std::vector<Pivot> SegmentPivotsHeuristic(const std::vector<Pivot> &s)
{
  SegmentStream st({SegmentMethod::Heuristic});
  st.Update(s, 0);
  return st.Pivots();
}

std::vector<Pivot> SegmentPivotsFeature(const std::vector<Pivot> &s, SegmentMethod method)
{
  SegmentStream st({method});
  st.Update(s, 0);
  return st.Pivots();
}

std::vector<Pivot> SegmentPivots(const std::vector<Pivot> &s, const SegmentConfig &config)
{
  SegmentStream st(config);
  st.Update(s, 0);
  return st.Pivots();
}

int DisplayPivotIndex(const Pivot &pivot, const LevelConfig &config)
{
  if (config.level == CenterUnit::Segment && config.analysis.segment.method != SegmentMethod::Heuristic)
  {
    if (config.projection.segmentBoundary == SegmentEnd::First && pivot.firstFeatureIndex >= 0) return pivot.firstFeatureIndex;
    if (config.projection.segmentBoundary == SegmentEnd::Last && pivot.lastFeatureIndex >= 0) return pivot.lastFeatureIndex;
  }
  return pivot.index;
}

VirtualTail ComputeVirtualTail(const Series &s, const std::vector<Pivot> &pivots)
{
  VirtualTail tail;
  if (pivots.empty() || s.Size() <= 0) return tail;
  const Pivot &last = pivots.back();
  int start = last.index + 1;
  if (start < 0) start = 0;
  if (start >= s.Size()) return tail;
  bool up = last.kind == Kind::Bottom;
  float bestPrice = up ? last.low : last.high;
  int bestIndex = -1;
  for (int i = start; i < s.Size(); ++i)
  {
    float price = up ? s.high[static_cast<std::size_t>(i)] : s.low[static_cast<std::size_t>(i)];
    if (up)
    {
      if (price > last.low && (bestIndex < 0 || price >= bestPrice))
      {
        bestPrice = price;
        bestIndex = i;
      }
    }
    else
    {
      if (price < last.high && (bestIndex < 0 || price <= bestPrice))
      {
        bestPrice = price;
        bestIndex = i;
      }
    }
  }
  if (bestIndex < 0) return tail;
  tail.valid = true;
  tail.fromPivot = static_cast<int>(pivots.size()) - 1;
  tail.toIndex = bestIndex;
  tail.kind = up ? Kind::Top : Kind::Bottom;
  tail.price = bestPrice;
  return tail;
}

std::vector<Pivot> BuildPivots(const std::vector<Fractal> &fractals, const LevelConfig &c, const Series *source)
{
  std::vector<Pivot> strokes = StrokePivots(BuildStrokeEnds(fractals, c, source));
  if (c.level == CenterUnit::Stroke) return strokes;
  return SegmentPivots(strokes, c.analysis.segment);
}

}  // namespace chan
