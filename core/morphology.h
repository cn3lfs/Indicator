// 形态学（第62/65/67/71课）：包含处理 → 分型 → 笔端点 → 线段端点。
// 包含处理与分型是流式的（BarMerger / DetectFractals 的结果对任意前缀都稳定），
// 笔与线段是对分型/端点前缀的纯函数，供全量计算与增量引擎共用。
#pragma once

#include "core/config.h"
#include "core/model.h"
#include "core/series.h"

#include <vector>

namespace chan
{

// 流式包含处理：逐根喂入原始K线；最后一根合并K线在下一根非包含K线到来前仍可能变化。
class BarMerger
{
public:
  // 返回 true 表示新增了一根合并K线（此前的最后一根由此定型）
  bool Push(int index, float high, float low);
  const std::vector<MergedBar> &Bars() const { return bars_; }

private:
  std::vector<MergedBar> bars_;
  int direction_ = 0;
};

std::vector<MergedBar> MergeBars(const Series &s);

// 分型：合并K线无包含 → 顶底严格交替，且分型在右侧首根非包含K线出现时即定型（confirmedAt）。
std::vector<Fractal> DetectFractals(const std::vector<MergedBar> &bars);

// 社区百万位1插入当根可见的延伸候选；真实分型表不变，候选不能用于反向成笔。
std::vector<Fractal> StrokeInputs(const std::vector<Fractal> &fractals, const Series &source, const LevelConfig &config);

// 社区缺口的因果前缀计数，一份笔流一次建立；区间查询O(1)。
struct StrokeGapCounts
{
  std::vector<int> up, down, largeUp, largeDown;
};

// 笔端点流：按顺序逐个加入分型（同型更极端者延伸、异型须跨度与价位达标），并即时细化倒数第二个端点。
// 细化只读取早于下一端点的分型，故 Add 到第 k 个分型时的 Ends() 恰等于对前 k+1 个分型的批量结果。
class StrokeStream
{
public:
  StrokeStream(const std::vector<Fractal> &fractals, const LevelConfig &config, const Series *source = nullptr, const std::vector<MergedBar> *bars = nullptr);
  // 加入 fractals[k]（须按顺序）；返回首个发生变化的端点下标，无变化返回 -1
  int Add(std::size_t k);
  const std::vector<Fractal> &Ends() const { return ends_; }
  // 默认第i个端点在第i+2个未细化端点出现后定型；百万位1可回退尾部链，暂不承诺定型前缀。
  std::size_t FinalCount() const { return (config_.analysis.stroke.endpoint == chan::StrokeEnd::Bounded) ? 0 : (raw_.size() >= 2 ? raw_.size() - 2 : 0); }

private:
  int AddSecond(std::size_t k);
  int AddBounded(std::size_t k);
  std::optional<Fractal> secondExtreme_;  // 当前起点之后因成笔条件受阻的反向极值。
  bool secondEligible_ = false;  // 仅跨度不足，其他条件成立。
  bool secondTried_ = false;     // 每个极值只试其后紧邻的一个同型分型。
  StrokeGapCounts gaps_;
  const std::vector<MergedBar> *boundSource_ = nullptr;
  std::vector<MergedBar> boundedBars_;
  std::vector<Fractal> boundedFractals_;  // 已确认分型；不含影线候选，端点修正只查询当下已知数据。
  const Series *source_ = nullptr;
  const std::vector<Fractal> *fractals_;
  LevelConfig config_;
  std::vector<Fractal> raw_;   // 未细化端点
  std::vector<Fractal> ends_;  // 细化后端点
};

// 笔端点（批量）：把全部分型依次加入 StrokeStream；百万位1必须传清洗后的原始Series。
std::vector<Fractal> BuildStrokeEnds(const std::vector<Fractal> &fractals, const LevelConfig &config, const Series *source = nullptr);

// 读取视界：一个增量阶段读到的最远输入下标；判断若依赖“数据到头”则为无界。
// 续算时只有视界早于输入变化位置（dirty）的检查点可复用。
struct Horizon
{
  std::size_t max = 0;
  bool unbounded = false;
  void Read(std::size_t i) { if (i > max) max = i; }
  void Bound() { unbounded = true; }
  bool Before(std::size_t dirty) const { return !unbounded && max < dirty; }
};

// 线段流：输入为笔端点序列，Update(strokes, dirty) 表示 strokes 从 dirty 起可能变化；返回首个变化的输出下标（无变化 -1）
class SegmentStream
{
public:
  explicit SegmentStream(SegmentConfig config) : method_(config.method), startBreak_(config.startBreak) {}
  int Update(const std::vector<Pivot> &strokes, std::size_t dirty);
  const std::vector<Pivot> &Pivots() const { return out_; }
  const std::vector<SegmentEvidence> &Evidences() const { return evidences_; }
  // 已定型线段端点数：输入前 inputFinal 个端点不再改变时，视界落在其内的最后检查点之前的输出不再改变
  std::size_t FinalCount(std::size_t inputFinal) const;
  // 第 k 个输出端点不再是末元素时的累计读取视界；仍为末元素则无界
  Horizon HorizonAfter(std::size_t k) const;

private:
  struct Checkpoint
  {
    std::size_t start = 0, i = 0, candidate = 0, protect = 0, outSize = 0;
    bool has = false;
    Pivot outBack;
    std::size_t evidenceSize = 0;
    bool hasEvidenceBack = false;
    SegmentEvidence evidenceBack;
    Horizon horizon;
  };
  void Save();
  void RunFeature(const std::vector<Pivot> &s, bool fresh);
  void RunHeuristic(const std::vector<Pivot> &s, bool fresh);

  SegmentMethod method_;
  SegmentStartBreak startBreak_;
  std::vector<Pivot> out_;
  std::vector<SegmentEvidence> evidences_;
  std::vector<Checkpoint> checkpoints_;
  Horizon horizon_;
  std::size_t start_ = 0, i_ = 0, candidate_ = 0, protect_ = 0;
  bool has_ = false;
};

// 端点序列：笔端点，或按配置进一步划分的线段端点
std::vector<Pivot> StrokePivots(const std::vector<Fractal> &ends);
std::vector<Pivot> SegmentPivotsHeuristic(const std::vector<Pivot> &strokes);
std::vector<Pivot> SegmentPivotsFeature(const std::vector<Pivot> &strokes, SegmentMethod method = SegmentMethod::Feature);
std::vector<Pivot> SegmentPivots(const std::vector<Pivot> &strokes, const SegmentConfig &config);
// 仅用于输出投影；不可将此位置作为中枢/背驰/买卖点输入。
int DisplayPivotIndex(const Pivot &pivot, const LevelConfig &config);
// 只读末端预览虚笔（纯显示投影辅助，严禁进入核心结构/信号计算）。
VirtualTail ComputeVirtualTail(const Series &s, const std::vector<Pivot> &pivots);
std::vector<Pivot> BuildPivots(const std::vector<Fractal> &fractals, const LevelConfig &config, const Series *source = nullptr);

}  // namespace chan
