// 结构层（第17/18/20课）：中枢、相邻中枢关系、走势类型。输入为端点序列。
#pragma once

#include "core/model.h"
#include "core/morphology.h"

#include <vector>

namespace chan
{

// 中枢：由进入段之后的连续三段重叠成枢（第17课），[ZD,ZG] 成枢即固定（第20课），与之重叠的段延伸；
// 离开段后回抽不回 [ZD,ZG] 即破坏，离开段归入下一中枢的进入段（第18课定理一/三）。
std::vector<Center> BuildCenters(const std::vector<Pivot> &pivots);

// 社区父段区间：均为分析端点表下标，closed表示已观察到后继端点，非“已定型”。
struct CenterScope
{
  std::size_t first, last;
  int direction;
  bool closed;
  std::size_t segment = 0;  // 起点所在父线段端点下标
  Horizon boundary;         // 父段终点确认时的笔读取视界（增量用；批量为空）
};
std::vector<CenterScope> CenterScopes(const std::vector<Pivot> &strokes, const std::vector<Pivot> &segments);
std::vector<Center> BuildCentersInSegments(const std::vector<Pivot> &strokes, const std::vector<Pivot> &segments);

// 中枢流：Update(pivots, dirty) 表示端点从 dirty 起可能变化；返回首个变化的中枢下标（无变化 -1）
class CenterStream
{
public:
  int Update(const std::vector<Pivot> &pivots, std::size_t dirty);
  // 社区父段口径：按父线段区间更新中枢；finalScopeBar为两端已定型的最后父段终点，-1表示均未定型。
  int UpdateScoped(const std::vector<Pivot> &pivots, const std::vector<CenterScope> &scopes, int finalScopeBar = -1);
  // 社区父段增量续算：pivots 从 dirtyPivot 起可能变化，复用视界早于 dirtyPivot 且未变化的已闭合父段前缀。
  int UpdateScoped(const std::vector<Pivot> &pivots, const std::vector<CenterScope> &scopes, std::size_t dirtyPivot,
                   int finalScopeBar = -1);
  const std::vector<Center> &Centers() const { return out_; }
  // 已定型中枢数：端点前 pivotFinal 个不再改变时，视界落在其内的最后检查点之前的中枢不再改变
  std::size_t FinalCount(std::size_t pivotFinal) const;
  // 第 center 个中枢确定时的累计读取视界（其后首个检查点记录的视界）；中枢尚未收尾返回 false
  bool HorizonAfter(std::size_t center, Horizon &out) const;

private:
  struct Checkpoint
  {
    std::size_t i, outSize;
    Horizon horizon;
  };
  struct ScopedCheckpoint
  {
    std::size_t scopeIndex = 0, first = 0, last = 0;
    int direction = 0;
    std::size_t outSize = 0, cpSize = 0;
    Horizon horizon;
    Horizon boundary;
  };
  void Run(const std::vector<Pivot> &p, std::size_t i, std::size_t limit, int direction, bool closed);
  static bool Same(const Center &a, const Center &b);

  std::vector<Center> out_;
  std::vector<Checkpoint> checkpoints_;
  std::vector<ScopedCheckpoint> scopedCheckpoints_;
  Horizon horizon_;
  bool scoped_ = false;
  int finalScopeBar_ = -1;
};

// 中心定理二（第20课）：后DD>前GG 上涨，后GG<前DD 下跌，否则扩展（形成高级别中枢）
CenterRelation Relate(const Center &previous, const Center &next);

// 第20课：中枢延伸满9段升级与扩展簇只读标注（不合并中枢，不改 [ZD,ZG]）
inline int CenterMemberCount(const Center &c) { return c.lastPivot - c.firstPivot; }
inline bool CenterExtendedUpgrade(const Center &c) { return CenterMemberCount(c) >= 9; }
// 按相邻中枢 Relate == Expansion 分组：连续扩展链（含链首链尾）共享簇编号 0,1,...，孤立非扩展为 -1
std::vector<int> CenterExpansionClusters(const std::vector<Center> &centers);

// 走势类型（第17课）：连续同向关系的中枢合并为趋势，其余单中枢为盘整
std::vector<Movement> BuildMovements(const std::vector<Center> &centers);

// 中枢从 dirtyCenter 起变化后就地更新走势；返回首个变化的走势下标（无变化 -1）
int UpdateMovements(const std::vector<Center> &centers, std::vector<Movement> &moves, int dirtyCenter);

}  // namespace chan
