#include "core/recursion.h"

#include "core/dynamics.h"
#include "core/signals.h"
#include "core/structure.h"

#include <algorithm>

namespace chan
{
namespace
{

// -1 表示未定型；若任一为 -1 则整体未定型，否则取最晚者
int Later(int a, int b) { return (a < 0 || b < 0) ? -1 : std::max(a, b); }

float Mid(const Center &c) { return (c.zg + c.zd) * 0.5f; }

// 相邻走势的分界：前走势最后中枢末端点 → 后走势首中枢首端点之间的极值点；
// 后继中枢更高取最低点（上一层向上段由此开始），更低取最高点（等值取先出现者）
std::vector<int> Boundaries(const std::vector<Pivot> &pivots, const std::vector<Center> &centers,
                            const std::vector<Movement> &m)
{
  std::vector<int> b;
  if (m.empty()) return b;
  const Center &first = centers[static_cast<std::size_t>(m[0].firstCenter)];
  b.push_back(first.firstPivot > 0 ? first.firstPivot - 1 : first.firstPivot);  // 首个走势自首中枢的进入点起
  for (std::size_t i = 0; i + 1 < m.size(); i++)
  {
    const Center &a = centers[static_cast<std::size_t>(m[i].lastCenter)];
    const Center &c = centers[static_cast<std::size_t>(m[i + 1].firstCenter)];
    bool up = Mid(c) > Mid(a);
    int best = a.lastPivot;
    for (int k = a.lastPivot; k <= c.firstPivot; k++)
    {
      float v = pivots[static_cast<std::size_t>(k)].Price(), w = pivots[static_cast<std::size_t>(best)].Price();
      if (up ? v < w : v > w) best = k;
    }
    b.push_back(best);
  }
  b.push_back(static_cast<int>(pivots.size()) - 1);  // 最后一个走势暂以最后端点结束
  return b;
}

std::vector<int> Boundaries(const RecursiveLevel &l) { return Boundaries(l.pivots, l.centers, l.movements); }

// 由下层分界点得到上层端点：相邻同型保留更极端者（等值保留先者），异型不推进者并入前组，并给出定型时刻
void NextPivots(const RecursiveLevel &l, std::vector<Pivot> &pivots, std::vector<int> &finalAt)
{
  const std::vector<int> &b = l.boundaries;
  std::size_t nm = l.movements.size();
  auto boundaryFinal = [&](std::size_t j) {
    if (j == 0) return l.pivotFinalAt[static_cast<std::size_t>(b[0])];
    if (j >= nm) return -1;  // 最后一个走势的终点尚未确定
    return Later(l.movementFinalAt[j - 1], l.movementFinalAt[j]);
  };
  std::vector<std::size_t> groupStart;
  for (std::size_t j = 0; j < b.size(); j++)
  {
    Pivot p = l.pivots[static_cast<std::size_t>(b[j])];
    p.fractalAt = -1;
    int f = boundaryFinal(j);
    if (!pivots.empty() && pivots.back().kind == p.kind)
    {
      bool more = p.kind == Kind::Top ? p.high > pivots.back().high : p.low < pivots.back().low;
      if (more) pivots.back() = p;
      finalAt.back() = Later(finalAt.back(), f);
      continue;
    }
    // 异型点须价位推进（底低于前顶、顶高于前底），否则不成端点，并入前一组（其后同型点再取极值）
    if (!pivots.empty() && (p.kind == Kind::Top ? p.Price() <= pivots.back().Price() : p.Price() >= pivots.back().Price()))
    {
      finalAt.back() = Later(finalAt.back(), f);
      continue;
    }
    // 上一组的取舍在本组首个异型点出现时才确定
    if (!finalAt.empty()) finalAt.back() = Later(finalAt.back(), f);
    pivots.push_back(p);
    finalAt.push_back(f);
  }
}

void BuildStructure(RecursiveLevel &l)
{
  CenterStream stream;
  stream.Update(l.pivots, 0);
  l.centers = stream.Centers();
  l.centerFinalAt.assign(l.centers.size(), -1);
  int running = 0;
  for (std::size_t c = 0; c < l.centers.size(); c++)
  {
    Horizon h;
    if (!stream.HorizonAfter(c, h) || h.unbounded || h.max >= l.pivotFinalAt.size()) break;
    int f = running;
    for (std::size_t k = 0; k <= h.max && f >= 0; k++) f = Later(f, l.pivotFinalAt[k]);
    if (f < 0) break;
    l.centerFinalAt[c] = running = f;
  }
  l.movements = BuildMovements(l.centers);
  l.movementFinalAt.assign(l.movements.size(), -1);
  for (std::size_t m = 0; m < l.movements.size(); m++)
  {
    std::size_t next = static_cast<std::size_t>(l.movements[m].lastCenter) + 1;  // 分组由其后一个中枢截止
    if (next < l.centers.size()) l.movementFinalAt[m] = l.centerFinalAt[next];
  }
  l.boundaries = Boundaries(l);
}

// 计算本层信号的严格因果定型时刻（与 l.signals 一一对应；未定型 -1）。
// 任何 signalFinalAt[i] >= 0 的信号在任意更长前缀中类型、价位、背驰、上下文与定型时刻均永不变化。
void ComputeSignalFinalAt(RecursiveLevel &l, const std::vector<int> *knownBreakoutFinalAt = nullptr)
{
  auto finalRange = [&](std::size_t lo, std::size_t hi) -> int {
    if (lo > hi || hi >= l.pivotFinalAt.size()) return -1;
    int f = 0;
    for (std::size_t k = lo; k <= hi; ++k)
    {
      f = Later(f, l.pivotFinalAt[k]);
      if (f < 0) return -1;
    }
    return f;
  };
  auto movementOfCenter = [&](int center) -> int {
    if (center < 0) return -1;
    for (std::size_t m = 0; m < l.movements.size(); ++m)
      if (l.movements[m].firstCenter <= center && center <= l.movements[m].lastCenter) return static_cast<int>(m);
    return -1;
  };

  // 第20课：每个中枢的首次离开与回试定型时刻（含中枢自身定型与 BreakoutFor 读取视界）
  std::vector<int> breakoutFinalAt(l.centers.size(), -1);
  for (std::size_t ci = 0; ci < l.centers.size(); ++ci)
  {
    if (ci >= l.centerFinalAt.size() || l.centerFinalAt[ci] < 0) continue;
    Horizon bh;
    std::optional<Breakout> br = BreakoutFor(l.pivots, l.centers, ci, bh);
    if (!br || bh.unbounded || bh.max >= l.pivotFinalAt.size()) continue;
    int f = Later(l.centerFinalAt[ci], finalRange(0, bh.max));
    if (knownBreakoutFinalAt && ci < knownBreakoutFinalAt->size()) f = Later(f, (*knownBreakoutFinalAt)[ci]);
    breakoutFinalAt[ci] = f;
  }

  l.signalFinalAt.assign(l.signals.size(), -1);
  // 第一遍：先确定一类买卖点（第21/24/37课，涉及走势分组、同中枢去重与 B 中枢 abc 上下文）
  for (std::size_t i = 0; i < l.signals.size(); ++i)
  {
    const Signal &sig = l.signals[i];
    if (sig.type != SignalType::Buy1 && sig.type != SignalType::Sell1) continue;
    if (sig.pivot < 0 || static_cast<std::size_t>(sig.pivot) + 1 >= l.pivotFinalAt.size()) continue;
    if (sig.center < 0 || static_cast<std::size_t>(sig.center) >= l.centerFinalAt.size()) continue;
    int m = movementOfCenter(sig.center);
    if (m < 0 || static_cast<std::size_t>(m) >= l.movementFinalAt.size()) continue;
    int f = finalRange(0, static_cast<std::size_t>(sig.pivot) + 1);
    f = Later(f, l.centerFinalAt[static_cast<std::size_t>(sig.center)]);
    f = Later(f, l.movementFinalAt[static_cast<std::size_t>(m)]);
    f = Later(f, breakoutFinalAt[static_cast<std::size_t>(sig.center)]);
    l.signalFinalAt[i] = f;
  }

  // 第二遍：二类与三类买卖点（第20/21/44/61课）
  for (std::size_t i = 0; i < l.signals.size(); ++i)
  {
    const Signal &sig = l.signals[i];
    if (sig.type == SignalType::Buy1 || sig.type == SignalType::Sell1) continue;
    if (sig.pivot < 0 || static_cast<std::size_t>(sig.pivot) + 1 >= l.pivotFinalAt.size()) continue;
    int baseFinal = finalRange(0, static_cast<std::size_t>(sig.pivot) + 1);
    if (baseFinal < 0) continue;

    if (sig.type == SignalType::Buy2 || sig.type == SignalType::Sell2)
    {
      SignalType wantFirst = sig.type == SignalType::Buy2 ? SignalType::Buy1 : SignalType::Sell1;
      int firstFinal = -1;
      for (std::size_t j = 0; j < l.signals.size(); ++j)
      {
        if (l.signals[j].type == wantFirst && l.signals[j].index == sig.basedOnIndex)
        {
          firstFinal = l.signalFinalAt[j];
          break;
        }
      }
      int f = Later(baseFinal, firstFinal);
      if (sig.center >= 0 && static_cast<std::size_t>(sig.center) < l.centerFinalAt.size())
        f = Later(f, l.centerFinalAt[static_cast<std::size_t>(sig.center)]);
      l.signalFinalAt[i] = f;
    }
    else if (sig.type == SignalType::Buy3 || sig.type == SignalType::Sell3)
    {
      if (sig.center < 0 || static_cast<std::size_t>(sig.center) >= breakoutFinalAt.size()) continue;
      int m = movementOfCenter(sig.center);
      if (m < 0 || static_cast<std::size_t>(m) >= l.movementFinalAt.size()) continue;
      int f = Later(baseFinal, breakoutFinalAt[static_cast<std::size_t>(sig.center)]);
      f = Later(f, l.movementFinalAt[static_cast<std::size_t>(m)]);
      l.signalFinalAt[i] = f;
    }
  }
}

}  // namespace

std::vector<int> MovementBoundaries(const std::vector<Pivot> &pivots, const std::vector<Center> &centers,
                                    const std::vector<Movement> &movements)
{
  return Boundaries(pivots, centers, movements);
}

std::vector<RecursiveLevel> BuildRecursion(const Analysis &a, int maxLevels)
{
  std::vector<RecursiveLevel> levels;
  RecursiveLevel base;
  base.pivots = a.snapshot.pivots;
  base.pivotFinalAt = a.pivotFinalAt;
  base.centers = a.snapshot.centers;
  base.centerFinalAt = a.centerFinalAt;
  base.movements = a.snapshot.movements;
  base.movementFinalAt = a.movementFinalAt;
  base.boundaries = Boundaries(base);
  base.breakouts = a.snapshot.breakouts;
  base.signals = a.snapshot.signals;
  ComputeSignalFinalAt(base, &a.breakoutFinalAt);
  if (base.movements.empty()) return levels;
  levels.push_back(base);
  const EnergyTables *tables = a.inputs ? &a.inputs->energy : nullptr;
  while (static_cast<int>(levels.size()) < maxLevels && levels.back().movements.size() >= 3)
  {
    RecursiveLevel next;
    NextPivots(levels.back(), next.pivots, next.pivotFinalAt);
    if (next.pivots.size() < 4) break;
    if (tables) AssignEnergy(next.pivots, *tables);
    BuildStructure(next);
    if (next.centers.empty()) break;
    next.breakouts = BuildBreakouts(next.pivots, next.centers);
    next.signals = BuildSignals(next.pivots, next.centers, next.movements, next.breakouts, tables);
    ComputeSignalFinalAt(next);
    levels.push_back(std::move(next));
  }
  return levels;
}

}  // namespace chan
