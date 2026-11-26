// 缠论领域模型：只含不可变值类型，不含任何算法、输出或全局状态。
// 层次（第72课懒人线路图）：K线 → 合并K线 → 分型 → 笔 → 线段 → 中枢 → 走势类型 → 买卖点。
// 分型带 confirmedAt（右侧首根非包含K线出现即成立）；端点、中枢等何时定型、此后不再改变，由引擎另行给出（Analysis::*FinalAt）。
#pragma once

#include <cstdint>
#include <vector>

namespace chan
{

// 顶/底（分型、端点）。值与 TDX 输出约定一致：顶 +1、底 -1。
enum class Kind : int8_t
{
  Top = 1,
  Bottom = -1,
};

inline Kind Opposite(Kind k) { return k == Kind::Top ? Kind::Bottom : Kind::Top; }

// 包含处理后的K线（第62/65课）。[first,last] 为覆盖的原始K线区间。
struct MergedBar
{
  int first = 0;
  int last = 0;
  int highAt = 0;   // 高点所在原始K线
  int lowAt = 0;    // 低点所在原始K线
  float high = 0;
  float low = 0;
};

// 分型（第62课）。index 为极值原始K线；merged 为中间合并K线下标。
struct Fractal
{
  Kind kind = Kind::Top;
  int index = 0;
  int merged = 0;
  float high = 0;   // 中间合并K线的高
  float low = 0;    // 中间合并K线的低
  int confirmedAt = -1;  // 右侧首根非包含K线出现即成立
  bool extensionOnly = false;  // 社区百万位1：原始影线只作未确认末端延伸，不是可成笔的分型。
};

// 端点：笔或线段的转折点，附该点累积 MACD 数据（动力学）。
struct Pivot
{
  Kind kind = Kind::Top;
  int index = 0;
  float high = 0;
  float low = 0;
  int fractalAt = -1;  // 端点所在分型成立的K线（端点此后仍可能被延伸替换，定型时刻见 Analysis::pivotFinalAt）
  bool extensionOnly = false;  // 百万位1未确认延伸候选，不能确认买卖点。
  // 社区显示位置：分析index始终是真实极值（第67/71课）；-1表示无合并分型映射。
  int firstFeatureIndex = -1;
  int lastFeatureIndex = -1;
  // 动力学：截至 index 的累积 MACD 柱（代数和/红/绿）与 DIF/DEA
  float energy = 0;
  float energyRed = 0;
  float energyGreen = 0;
  float dif = 0;
  float dea = 0;

  float Price() const { return kind == Kind::Top ? high : low; }
};

// 中枢（第17/18/20课）。[firstPivot,lastPivot] 为构成中枢的端点下标；
// zg/zd 由成枢前两个 Zn 固定，gg/dd 随延伸扩张。direction 为进入段方向。
struct Center
{
  int firstPivot = 0;
  int lastPivot = 0;
  int start = 0;  // 起点原始K线
  int end = 0;    // 终点原始K线
  float zg = 0;
  float zd = 0;
  float gg = 0;
  float dd = 0;
  int direction = 0;
};

// 相邻同级中枢关系（第20课中心定理二）。
enum class CenterRelation : int8_t
{
  Up = 1,
  Down = -1,
  Expansion = 2,
};

// 走势类型（第17课）：盘整=1 个中枢，趋势=≥2 个依次同向中枢。
enum class MovementType : int8_t
{
  Consolidation = 0,
  Up = 1,
  Down = -1,
};

struct Movement
{
  MovementType type = MovementType::Consolidation;
  int firstCenter = 0;
  int lastCenter = 0;
  int start = 0;
  int end = 0;
};

// 买卖点类别（第20/21课）。数值即 TDX 输出码。
enum class SignalType : int8_t
{
  Buy1 = 1, Buy2 = 2, Buy3 = 3,
  Sell1 = 11, Sell2 = 12, Sell3 = 13,
};

inline bool IsBuy(SignalType t) { return static_cast<int>(t) < 10; }

// 背驰度量（第15/24课）：c 段相对 b 段。
struct Strength
{
  float space = 0;   // 价差
  float speed = 0;   // 价差/K线数
  float area = 0;    // 同色 MACD 柱面积
};

struct Divergence
{
  Strength previous;  // b 段（或 A 段）
  Strength current;   // c 段
  int previousStart = -1, previousEnd = -1, currentStart = -1, currentEnd = -1;  // 端点下标
  int previousStartIndex = -1, previousEndIndex = -1, currentStartIndex = -1, currentEndIndex = -1;  // 对应K线下标
  bool newExtreme = false;
  bool weakSpace = false;
  bool weakSpeed = false;
  bool weakArea = false;
  bool holds = false;  // newExtreme && (weakArea || (weakSpace && weakSpeed))
};

// 买卖点上下文标志位（研判语义，信号产生当时计算、随信号冻结）
enum SignalContext : uint32_t
{
  kContextAbc = 0x01,           // a+A+b+B+c 完整：一类的 c 段内含 B 中枢的三类点（第37课）
  kContextZeroPullback = 0x02,  // B 中枢期间黄白线回拉零轴（第24/25课）
  kContextLineWeak = 0x04,      // c 段黄白线极值不及 b 段（第25课）
  kContextStandard = 0x08,      // 标准背驰：同色面积背驰 + 黄白线回零（第24课）
  kContextSmallTurn = 0x10,     // 小转大必要条件：同中枢先有同向一类点、其后出现三类点（第44课）
  kContextOverlap = 0x20,       // 二三类重合（第21/61课）
  kContextFirstRetest = 0x40,   // 三类为首次回试（第20课）
};

struct Signal
{
  SignalType type = SignalType::Buy1;
  int pivot = 0;       // 信号端点
  int index = 0;       // 信号所在原始K线
  int center = -1;     // 所属中枢
  int centerStart = -1;   // 所属中枢起点K线（跨时刻引用中枢用）
  int basedOnIndex = -1;  // 二类：所依一类买卖点所在K线
  int quality = 0;        // 1 确认 / 2 强质（见 docs/chan-ambiguity-decisions.md）
  uint32_t context = 0;   // SignalContext 位掩码
  int secondBaseIndex = -1, secondTurnIndex = -1;  // 二类：一类基点K线、其后转折端点K线（第21课）
  int smallTurnBaseIndex = -1, smallTurnLeaveIndex = -1, smallTurnRetestIndex = -1;  // 小转大：一类基点、离开、回试K线
  int priority = 0;    // 同根取胜优先级：一类(30)>三类(20)>二类(10)
  float stop = 0;      // 失效价（第20/21/27课）
  Divergence divergence;
};

// 当下事件：信号在 bar 这根K线上出现或失效。
struct SignalEvent
{
  int bar = 0;
  Signal signal;
  bool revoked = false;
};

// 线段转折原因（第67/71课特征序列与起点被破调试证据，纯只读）
enum class SegmentBreakReason : int8_t
{
  None = 0,
  FeatureNoGap = 1,       // 第67课第一种情况：特征序列无缺口分型
  FeatureGapConfirm = 2,  // 第67课第二种情况：有缺口，反向特征序列分型确认
  StartBreakKeep = 3,     // 起点被破：已确认分界点不回改，在被破前极值收段（第64/71课）
  StartBreakRevise = 4,   // 起点被破：修正前段延伸
  StartBreakStroke = 5,   // 起点被破：社区一笔成段
  Heuristic = 6,          // 保护点启发式确认
};

// 单个特征序列元素的区间证据（笔端点下标与覆盖原始K线范围，第67/71课）
struct FeatureSpan
{
  int startPivot = -1, endPivot = -1;
  int startBar = -1, endBar = -1;
  float high = 0, low = 0;
};

// 线段转折点的特征序列调试证据（与线段转折端点一一对应，纯只读，不影响划分逻辑）
struct SegmentEvidence
{
  int segmentPivot = -1;     // 对应线段端点下标
  int pivotBar = -1;         // 线段端点真实极值K线下标
  int direction = 0;         // 原线段方向 +1/-1
  SegmentBreakReason reason = SegmentBreakReason::None;
  bool hasGap = false;       // 第一元素与第二元素原始笔之间是否存在缺口（第67课）
  int reverseConfirmBar = -1;// 第二种情况反向特征分型确认K线；无则 -1
  FeatureSpan e1, e2, e3;    // 特征序列第一/二/三元素
};

// 只读末端预览虚笔（纯显示投影辅助，严禁进入核心结构/信号计算）
struct VirtualTail
{
  bool valid = false;
  int fromPivot = -1;        // 起点端点表下标（当前最后一个已确认端点）
  int toIndex = -1;          // 预览末端原始K线下标
  Kind kind = Kind::Top;     // 预览末端顶/底方向
  float price = 0;           // 预览末端高/低价
};

}  // namespace chan
