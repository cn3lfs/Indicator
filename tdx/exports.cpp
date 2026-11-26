#include "tdx/presets.h"
#include "tdx/exports.h"
#include "tdx/event_projection.h"

#include "core/engine.h"
#include "core/morphology.h"
#include "core/structure.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

namespace tdx
{
namespace
{

using chan::Analysis;
using chan::LevelConfig;
using chan::Series;

//----------------------------------------------------------------------------
// 边界状态：Func40 注册的真实收盘价/成交量，以及分析结果缓存。只存在于适配层。
//----------------------------------------------------------------------------

struct Registered
{
  std::vector<float> close, volume;
} g_registered;

std::uint32_t Fnv(std::uint32_t h, const float *p, int n)
{
  const unsigned char *b = reinterpret_cast<const unsigned char *>(p);
  for (int i = 0; i < n * static_cast<int>(sizeof(float)); i++)
  {
    h ^= b[i];
    h *= 16777619u;
  }
  return h;
}

// 注册的收盘价只在长度一致且逐根落在 [L,H] 内时采用（Series::FromRaw 校验），否则回落 (H+L)/2
Series MakeSeries(int count, const float *high, const float *low)
{
  bool sameLength = static_cast<int>(g_registered.close.size()) == count;
  const float *close = sameLength ? g_registered.close.data() : nullptr;
  const float *volume = sameLength && static_cast<int>(g_registered.volume.size()) == count
                          ? g_registered.volume.data() : nullptr;
  return Series::FromRaw(count, high, low, close, volume);
}

// 同一图上常并用多套配置：4 槽 LRU，键为 (长度, 配置, H/L 与所用 C/V 指纹)
struct Slot
{
  int count = -1;
  std::string config;
  std::uint32_t hash = 0;
  unsigned tick = 0;
  std::unique_ptr<chan::FamilyAnalysis> analysis;
};
Slot g_slots[4];
unsigned g_tick = 0;
unsigned g_builds = 0;

const Analysis &Analyzed(int count, const float *high, const float *low, const LevelConfig &config)
{
  Series s = MakeSeries(count, high, low);
  std::uint32_t h = Fnv(Fnv(2166136261u, high, count), low, count);
  if (s.HasClose()) h = Fnv(h, s.close.data(), count);
  if (!s.volume.empty()) h = Fnv(h, s.volume.data(), count);
  std::string code = chan::AnalysisId(config.analysis);
  g_tick++;
  Slot *victim = &g_slots[0];
  for (Slot &slot : g_slots)
  {
    if (slot.analysis && slot.count == count && slot.config == code && slot.hash == h)
    {
      slot.tick = g_tick;
      return slot.analysis->levels[static_cast<int>(config.level)];
    }
    if (!slot.analysis || (victim->analysis && slot.tick < victim->tick)) victim = &slot;
  }
  ++g_builds;
  victim->analysis = std::make_unique<chan::FamilyAnalysis>(chan::AnalyzeFamily(s, config.analysis));
  victim->count = count;
  victim->config = code;
  victim->hash = h;
  victim->tick = g_tick;
  return victim->analysis->levels[static_cast<int>(config.level)];
}

//----------------------------------------------------------------------------
// 投影辅助
//----------------------------------------------------------------------------

void Clear(int count, float *out)
{
  for (int i = 0; i < count; i++) out[i] = 0;
}

// 通用入口：校验输入与配置码，非法则输出全 0
template <class Project>
void Run(int count, float *out, float *high, float *low, float *config, Project project, bool needsEvents = false)
{
  if (count <= 0 || out == nullptr) return;
  Clear(count, out);
  if (high == nullptr || low == nullptr) return;
  float code = config ? config[0] : 0.0f;
  if (!std::isfinite(code) || code != std::floor(code) || code<0 || code>9999) return;
  const Preset *preset=FindPreset(static_cast<int>(code));
  if(!preset || preset->error || (needsEvents && !preset->view.outputs.events))return;
  // 只复制视图配置与投影；共享family缓存不受level或投影影响。
  const Analysis &shared=Analyzed(count,high,low,preset->view);
  project(shared,preset->view);

}

bool InRange(int i, int count) { return i >= 0 && i < count; }

// 同一根上多个信号：高优先级（一类>三类>二类）胜出，同优先级后到者胜出
template <class Value>
void WriteEvents(int count, float *out, const std::vector<chan::SignalEvent> &events, bool revoked, Value value)
{
  std::vector<int> priority(static_cast<std::size_t>(count), -1);
  for (const chan::SignalEvent &e : events)
  {
    if (e.revoked != revoked || !InRange(e.bar, count)) continue;
    std::size_t b = static_cast<std::size_t>(e.bar);
    if (e.signal.priority >= priority[b])
    {
      out[b] = value(e.signal);
      priority[b] = e.signal.priority;
    }
  }
}

float Code(const chan::Signal &s) { return static_cast<float>(static_cast<int>(s.type)); }

// 线段转折原因映射为通达信调试码（第67/71课）
int EigenReasonCode(chan::SegmentBreakReason reason)
{
  switch (reason)
  {
    case chan::SegmentBreakReason::FeatureNoGap: return 1;
    case chan::SegmentBreakReason::FeatureGapConfirm: return 2;
    case chan::SegmentBreakReason::StartBreakKeep: return 3;
    case chan::SegmentBreakReason::StartBreakRevise:
    case chan::SegmentBreakReason::StartBreakStroke: return 4;
    case chan::SegmentBreakReason::Heuristic: return 5;
    case chan::SegmentBreakReason::None: return 0;
  }
  return 0;
}

// 特征序列区间写入辅助：overwrite=false 仅填当前为 0 的空位，overwrite=true 覆盖写入核心元素
void WriteFeatureSpan(int count, float *out, const chan::FeatureSpan &span, float value, bool overwrite)
{
  if (span.startBar < 0 || span.endBar < span.startBar) return;
  int from = std::max(span.startBar, 0);
  int to = std::min(span.endBar, count - 1);
  for (int i = from; i <= to; i++)
  {
    if (overwrite || out[i] == 0.0f) out[i] = value;
  }
}

}  // namespace

void Pivots(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    for (const chan::Pivot &p : a.snapshot.pivots)
    {
      int index = chan::DisplayPivotIndex(p, view);
      if (InRange(index, count)) out[index] = static_cast<float>(static_cast<int>(p.kind));
    }
  });
}

void CenterHigh(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    for (const chan::Center &c : a.snapshot.centers)
    {
      // 显示口径：只画最初三笔／三段（第17/18课成枢构件），延伸仍由结构层计算。
      int end = view.projection.centerBox==chan::CenterBox::Initial
          ? a.snapshot.pivots[static_cast<std::size_t>(c.firstPivot + 3)].index : c.end;
      for (int i = std::max(c.start, 0); i <= end && i < count; i++) out[i] = c.zg;
    }
  });
}

void CenterLow(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    for (const chan::Center &c : a.snapshot.centers)
    {
      int end = view.projection.centerBox==chan::CenterBox::Initial
          ? a.snapshot.pivots[static_cast<std::size_t>(c.firstPivot + 3)].index : c.end;
      for (int i = std::max(c.start, 0); i <= end && i < count; i++) out[i] = c.zd;
    }
  });
}

void CenterRelation(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    const std::vector<chan::Center> &c = a.snapshot.centers;
    for (std::size_t i = 1; i < c.size(); i++)
      if (InRange(c[i].start, count)) out[c[i].start] = static_cast<float>(static_cast<int>(chan::Relate(c[i - 1], c[i])));
  });
}


// 社区快速提示：端点分型确认即输出，后续延伸或结构变化可失效；不回填历史K线。
void EarlySignals(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) { WriteEvents(count, out, a.events, false, Code); }, true);
}

void EarlyRevokes(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) { WriteEvents(count, out, a.events, true, Code); }, true);
}

// 精确关联原买卖点的近三根有效信号，避免旧点失效误伤新点。
void RecentLiveBuys(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    auto values = RecentLiveSignals(a.events, count, true);
    std::copy(values.begin(), values.end(), out);
  }, true);
}

void RecentLiveSells(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    auto values = RecentLiveSignals(a.events, count, false);
    std::copy(values.begin(), values.end(), out);
  }, true);
}

void EarlyStops(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    WriteEvents(count, out, a.events, false, [](const chan::Signal &s) { return s.stop; });
  }, true);
}

void Signals(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) { WriteEvents(count, out, a.events, false, Code); }, true);
}

void Revokes(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) { WriteEvents(count, out, a.events, true, Code); }, true);
}

void Stops(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    WriteEvents(count, out, a.events, false, [](const chan::Signal &s) { return s.stop; });
  }, true);
}

void Divergence(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    WriteEvents(count, out, a.events, false, [](const chan::Signal &s) {
      const chan::Divergence &d = s.divergence;
      return d.previous.area > 0 ? d.current.area / d.previous.area * 100.0f : 0.0f;
    });
  }, true);
}

void Movements(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    for (const chan::Movement &m : a.snapshot.movements)
      for (int i = std::max(m.start, 0); i <= m.end && i < count; i++) out[i] = static_cast<float>(static_cast<int>(m.type));
  });
}

void Kisses(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    for (int i = 0; i < count && i < static_cast<int>(a.inputs->ma.kisses.size()); i++)
      out[i] = static_cast<float>(static_cast<int>(a.inputs->ma.kisses[static_cast<std::size_t>(i)]));
  });
}

// 缺口（借鉴 czsc check_gap_info，只输出当下可知部分；“是否回补”需未来K线，不输出）
void Gaps(int count, float *out, float *high, float *low, float *config)
{
  Run(count,out,high,low,config,[&](const Analysis &,const LevelConfig &) {
    auto g=chan::Gaps(MakeSeries(count,high,low));
    for(int i=0;i<count;++i)out[i]=static_cast<float>(g[i]);
  });
}

void PresetDiagnostic(int count,float *out,float *,float *,float *config)
{
  if(count<=0 || !out)return;
  float code=config?config[0]:0;int error=0;
  if(!std::isfinite(code) || code!=std::floor(code) || code<0 || code>9999)error=1;
  else { auto *p=FindPreset(static_cast<int>(code));error=p?p->error:2; }
  for(int i=0;i<count;++i)out[i]=static_cast<float>(error);
}

void FractalStrength(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    std::vector<int8_t> f = chan::FractalStrengths(MakeSeries(count, high, low), a.inputs->bars, a.inputs->fractals);
    for (int i = 0; i < count; i++) out[i] = static_cast<float>(f[static_cast<std::size_t>(i)]);
  });
}

void HindsightSignals(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    std::vector<int> priority(static_cast<std::size_t>(count), -1);
    for (const chan::Signal &s : a.snapshot.signals)
    {
      if (!InRange(s.index, count)) continue;
      std::size_t b = static_cast<std::size_t>(s.index);
      if (s.priority >= priority[b])
      {
        out[b] = Code(s);
        priority[b] = s.priority;
      }
    }
  });
}

void RegisterCloseVolume(int count, float *out, float *close, float *volume, float *unused)
{
  (void)unused;
  if (count <= 0 || close == nullptr)
  {
    g_registered = Registered();
  }
  else
  {
    g_registered.close = chan::Sanitize(count, close);
    g_registered.volume = volume ? chan::Sanitize(count, volume) : std::vector<float>();
  }
  if (count <= 0 || out == nullptr) return;
  for (int i = 0; i < count; i++) out[i] = close ? close[i] : 0.0f;  // 透传收盘价，便于公式写成 XC:=TDXDLL1(40,C,V,0)
}

// 50 调试：被包含合并（last > first）的原始K线区间输出所属合并K线上沿（第62/65课）
void DebugMergedHigh(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &) {
    if (!a.inputs) return;
    for (const chan::MergedBar &b : a.inputs->bars)
    {
      if (b.last <= b.first) continue;
      for (int i = std::max(b.first, 0); i <= b.last && i < count; i++) out[i] = b.high;
    }
  });
}

// 51 调试：被包含合并（last > first）的原始K线区间输出所属合并K线下沿（第62/65课）
void DebugMergedLow(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &) {
    if (!a.inputs) return;
    for (const chan::MergedBar &b : a.inputs->bars)
    {
      if (b.last <= b.first) continue;
      for (int i = std::max(b.first, 0); i <= b.last && i < count; i++) out[i] = b.low;
    }
  });
}

// 52 调试：合并分型标注（第62课）。
// 极值K线（f.index）优先写入 +1（顶）/ -1（底）；成立K线（f.confirmedAt）在与极值不同根且当前槽仍为 0 时
// 写入 +2（顶成立）/ -2（底成立），防止“前分型右侧首根恰为后一反分型极值”时覆盖顶底标记。
void DebugFractals(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &) {
    if (!a.inputs) return;
    for (const chan::Fractal &f : a.inputs->fractals)
    {
      if (InRange(f.index, count)) out[f.index] = f.kind == chan::Kind::Top ? 1.0f : -1.0f;
    }
    for (const chan::Fractal &f : a.inputs->fractals)
    {
      if (f.confirmedAt != f.index && InRange(f.confirmedAt, count) && out[f.confirmedAt] == 0.0f)
      {
        out[f.confirmedAt] = f.kind == chan::Kind::Top ? 2.0f : -2.0f;
      }
    }
  });
}

// 53 调试：线段转折点特征序列原因码（第67/71课）。
// 转折点写入 sign * code（1无缺口/2缺口反确/3起点被破Keep/4 Revise或Stroke/5启发式）；
// 第二种情况有缺口且存在反向分型确认点时，若目标槽仍为 0，在 reverseConfirmBar 写入 sign * 21。
void DebugEigenCode(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &) {
    for (const chan::SegmentEvidence &ev : a.segmentEvidences)
    {
      int code = EigenReasonCode(ev.reason);
      if (code == 0 || !InRange(ev.pivotBar, count)) continue;
      float sign = ev.direction >= 0 ? 1.0f : -1.0f;
      out[ev.pivotBar] = sign * static_cast<float>(code);
    }
    for (const chan::SegmentEvidence &ev : a.segmentEvidences)
    {
      if (ev.hasGap && ev.reverseConfirmBar >= 0 && InRange(ev.reverseConfirmBar, count) &&
          out[ev.reverseConfirmBar] == 0.0f)
      {
        float sign = ev.direction >= 0 ? 1.0f : -1.0f;
        out[ev.reverseConfirmBar] = sign * 21.0f;
      }
    }
  });
}

// 54 调试：线段特征序列元素上沿（第67/71课）。先在空位填 e1/e3，再用核心转折元素 e2 覆盖填入。
void DebugEigenHigh(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &) {
    for (const chan::SegmentEvidence &ev : a.segmentEvidences)
    {
      if (ev.e2.startBar < 0) continue;
      WriteFeatureSpan(count, out, ev.e1, ev.e1.high, false);
      WriteFeatureSpan(count, out, ev.e3, ev.e3.high, false);
    }
    for (const chan::SegmentEvidence &ev : a.segmentEvidences)
    {
      if (ev.e2.startBar < 0) continue;
      WriteFeatureSpan(count, out, ev.e2, ev.e2.high, true);
    }
  });
}

// 55 调试：线段特征序列元素下沿（第67/71课）。与 54 号配对画特征序列元素框。
void DebugEigenLow(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &) {
    for (const chan::SegmentEvidence &ev : a.segmentEvidences)
    {
      if (ev.e2.startBar < 0) continue;
      WriteFeatureSpan(count, out, ev.e1, ev.e1.low, false);
      WriteFeatureSpan(count, out, ev.e3, ev.e3.low, false);
    }
    for (const chan::SegmentEvidence &ev : a.segmentEvidences)
    {
      if (ev.e2.startBar < 0) continue;
      WriteFeatureSpan(count, out, ev.e2, ev.e2.low, true);
    }
  });
}

// 56 调试：显示端点定型状态，+1 已定型（pivotFinalAt >= 0），-1 演化未定型。
void DebugPivotFinal(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &view) {
    for (std::size_t i = 0; i < a.snapshot.pivots.size(); i++)
    {
      int idx = chan::DisplayPivotIndex(a.snapshot.pivots[i], view);
      if (!InRange(idx, count)) continue;
      bool finalized = i < a.pivotFinalAt.size() && a.pivotFinalAt[i] >= 0;
      out[idx] = finalized ? 1.0f : -1.0f;
    }
  });
}

// 57 调试：末端只读预览虚笔（不修改核心端点）。起点写 ±1，预览末端写 ±2（向上 +1/+2，向下 -1/-2）。
void DebugVirtualTail(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &) {
    chan::VirtualTail vt = chan::ComputeVirtualTail(MakeSeries(count, high, low), a.snapshot.pivots);
    if (!vt.valid || vt.fromPivot < 0 || static_cast<std::size_t>(vt.fromPivot) >= a.snapshot.pivots.size()) return;
    float dir = vt.kind == chan::Kind::Top ? 1.0f : -1.0f;
    int fromIdx = a.snapshot.pivots[static_cast<std::size_t>(vt.fromPivot)].index;
    if (InRange(fromIdx, count)) out[fromIdx] = dir;
    if (InRange(vt.toIndex, count)) out[vt.toIndex] = dir * 2.0f;
  });
}

// 58 调试：中枢延伸满9段升级提示（第20课）。在第9段终点写入 +9（上升中枢）/ -9（下降中枢）。
void DebugCenterUpgrade(int count, float *out, float *high, float *low, float *config)
{
  Run(count, out, high, low, config, [&](const Analysis &a, const LevelConfig &) {
    for (const chan::Center &c : a.snapshot.centers)
    {
      if (!chan::CenterExtendedUpgrade(c) || c.firstPivot < 0) continue;
      std::size_t ninth = static_cast<std::size_t>(c.firstPivot + 9);
      if (ninth >= a.snapshot.pivots.size()) continue;
      int idx = a.snapshot.pivots[ninth].index;
      if (InRange(idx, count)) out[idx] = c.direction >= 0 ? 9.0f : -9.0f;
    }
  });
}

unsigned AnalysisBuildsForTesting() { return g_builds; }

void ResetForTesting()
{
  g_registered = Registered();
  for (Slot &slot : g_slots) slot = Slot();
  g_tick = 0;
  g_builds = 0;
  ResetPresetsForTesting();
}

}  // namespace tdx
