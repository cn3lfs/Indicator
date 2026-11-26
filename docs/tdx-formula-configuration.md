# 通达信公式配置指南（api v23）

当前公式使用小整数预设号。预设的分析参数、输出级别及显示投影写在 DLL 同目录的 UTF-8 `czsc-presets.ini` 中；公式通过 `TDXDLL1(函数号,H,L,预设号)` 选择预设。
本文适用于当前 [公式包](../formulas/README.md)。旧公式中的 `1100`、`101000` 等十进制配置码已经停用，升级当前 DLL 时须一并换用当前公式。

## 安装与生效

1. 安装与通达信位数匹配的 `CZSC.dll` 或 `CZSC64.dll`，绑定到1号DLL插件。
2. 将 [预设示例](../formulas/czsc-presets.ini) 复制到实际加载的 DLL 同目录，文件名固定为 `czsc-presets.ini`，使用UTF-8保存。不是放在宿主程序目录或公式目录，除非它们恰好也是DLL目录。
3. 在INI中新增预设，例如 `[5]`、`[6]`；编号允许0..9999。同一编号只能定义一次，同一预设内字段不能重复。新增预设未写字段使用默认值，不继承相邻预设；覆盖内置0/1/2时，未写字段保留该内置预设的原值。
4. 在主图及选股公式中同步修改调用的最后一个参数。
5. 修改INI后重载DLL，通常重启通达信。仅重新计算公式不会重新读取INI。

没有INI文件时使用内置0/1/2。文件存在但不可读时输出诊断错误，不静默使用内置默认。

## 内置预设与默认值

| 预设号 | 视图 | 中枢构成 | 买卖点发布 |
|---|---|---|---|
| 0 | 笔级 `stroke` | 按进入段 `entry` | 标准 `standard` |
| 1 | 线段级 `segment` | 按进入段 `entry` | 标准 `standard` |
| 2 | 笔级 `stroke` | 服从所属线段 `segment` | 快速 `early` |

三者均为严格笔、极值端点、不处理缺口、特征序列线段；通达信预设默认画最初三构件的中枢框。0/1共享同一分析，2的中枢与发布策略不同。
当前主图的黄笔用0、红线段用1、中枢/买卖点/止损用2；这意味着默认线条与信号使用不同的中枢/发布策略。若改变笔算法或笔端点，建议用下方成对预设同步所有图层。

INI可以显式覆盖0/1/2。新增预设未写字段的分析默认值与0相同，视图为笔级、中枢框为initial。C接口的配置/输出默认与通达信预设不同：C默认可同时输出两级，中枢投影为extended。

## 可配置字段

### 分析参数

| 字段 | 取值 | 默认 | 含义 |
|---|---|---|---|
| `stroke.rule` | `strict` / `new` / `czsc` / `4k` / `fractal` | `strict` | 严格笔 / 新笔 / czsc笔 / 4K笔 / 分型笔 |
| `stroke.endpoint` | `extreme` / `second` / `bounded` | `extreme` | 同型取更极值延伸 / 极值仅因跨度不足时补选其后相邻次高次低 / 合并K线包络约束 |
| `stroke.gap` | `none` / `asbar` / `large` | `none` | 不处理 / 同向原始缺口计入跨度 / 计入跨度且大缺口可跳过跨度门槛 |
| `stroke.gapThreshold` | 0与1之间的有限小数 | `0.02` | large策略的比例阈值，0.02为2%，严格超过才算大缺口 |
| `segment.method` | `feature` / `featureMerged` / `heuristic` | `feature` | 特征序列法（第71课，转折点两侧不合并）/ 特征序列连续合并（旧口径，社区）/ 保护点启发式 |
| `segment.startBreak` | `keep` / `revise` / `stroke` | `keep` | 已确认线段起点被其后一笔破坏：不回改（本段在被破前极值结束）/ 修正前段（前段延伸到新极值）/ 一笔成段（社区） |
| `center.strokeFormation` | `entry` / `segment` | `entry` | 按进入段 / 笔中枢服从所属线段方向 |
| `signals.publication` | `standard` / `early` | `standard` | 标准等待下一端点 / 真实端点分型确认且结构条件满足即提示 |

second为社区/非原文口径：正常取极值并继续延伸；只有极值因跨度不足、其他条件均合法时，才尝试其后时间上紧邻的一个同型分型。上升笔取次高顶，下降笔取次低底；不是价格排名第二，也不回选之前的分型。候选不合法就等待新极值，不再尝试第三、第四个较弱分型。等值极值按现有规则取后，并重新允许相邻候选。

跨度沿用所选笔规则与缺口策略。严格笔的合并K线下标差须≥4，即含两端至少5根；候选仍须满足价位推进、czsc互含等条件。分型直连无跨度门槛，因此不会触发补选。次高顶10元成笔后，后续10.5元顶可正常延伸，即使先前因跨度不足跳过了11元顶。只采用已确认分型，不回溯细化内部端点，沿用其后第二个端点出现后定型的保守边界。

SSE日线样本（2038根、真实收盘价/成交量），`strict + second + gap=none + feature + entry` 的当前统计：

| 发布 | 级别 | 端点 | 中枢 | 走势 | 最终信号 | 事件（含撤销） | 撤销 |
|---|---|---:|---:|---:|---:|---:|---:|
| standard | 笔级 | 158 | 14 | 10 | 13 | 23 | 5 |
| early | 笔级 | 158 | 14 | 10 | 13 | 50 | 19 |
| standard | 线段级 | 11 | 1 | 1 | 0 | 0 | 0 |
| early | 线段级 | 11 | 1 | 1 | 0 | 0 | 0 |

v21删除旧first策略。`stroke.endpoint=first`会使该预设诊断报错（4）；须由使用者显式选择second或extreme，不静默转换。C API枚举值1现为second，调用方须核对`czsc_api_version()==21`。`projection.segmentBoundary=first`是独立的显示字段，仍保留。

bounded以包含处理后的合并K线判包络：两端极值闭区间内不得超过端点，相等允许。被包含处理舍弃的原始影线不作阻塞条件，所以它不等于“所有原始影线都不得越界”。同型末端继续延伸，未确认极值仅作延伸候选，不能反向成笔或确认信号；尾部失效时保留合法前缀并重建，当前不承诺bounded端点定型。

`center.strokeFormation=segment`只改变笔中枢：上升父线段取下上下，下降父线段取上下上，进入/离开笔不作为这三笔构件，构件及延伸不跨父线段。线段级中枢和高层递归仍按进入段。

快速发布是允许失败、后续可结构撤销的概率信号，不等待下一反向笔完成；提示位于当下可知K线，不回填到历史极值K线。快速止损价取原买卖点顶底分型极值，并在发布时冻结；标准三类失效价仍使用ZG/ZD。结构撤销与价格触及止损是两件事，公式不自动执行交易。

4K、分型直连、包络、缺口等可选社区策略，以及父方向成枢工程口径的来源与边界见 [歧义决策表](chan-ambiguity-decisions.md)，不把全部选项当作108课原文规则。

### 输出与显示

| 字段 | 取值 | 通达信预设默认 | 含义 |
|---|---|---|---|
| `outputs.levels` | `stroke` / `segment` | `stroke` | 该预设输出笔级或线段级；TDX单次调用只取一个级别 |
| `outputs.events` | `on` / `off` | `on` | 事件输出；主图买卖点及有效状态使用的预设应保持on |
| `outputs.recursion` | `on` / `off` | `on` | 递归结构输出 |
| `outputs.nested` | `on` / `off` | `on` | 区间套输出 |
| `outputs.debug` | `on` / `off` | `off` | 调试透视输出标记（与 C ABI `CZSC_OUTPUT_DEBUG` 对齐；通达信 `50..58` 号调试函数始终按预设可读，不依赖该开关） |
| `projection.segmentBoundary` | `extreme` / `first` / `last` | `extreme` | 线段显示分界为极值笔 / 合并特征元素的起始原始笔 / 最后原始笔 |
| `projection.centerBox` | `initial` / `extended` | `initial` | 框画到最初三构件末端 / 最后成员末端 |

projection只改变显示位置，不改变线段划分、真实极值、力度区间、信号和止损口径。框只画前三构件也不会关闭中枢结构延伸。

依赖约束：

- `stroke.rule=fractal`只能使用`stroke.gap=none`。
- `segment.method=heuristic`只能使用`projection.segmentBoundary=extreme`。
- `segment.method=feature`的第二元素从转折点起算，`projection.segmentBoundary=first`与极值相同；需要旧“合并首笔”显示时用`featureMerged`。
- `stroke.endpoint`一次只能选一种策略；second与bounded不能同时开启。
- `stroke.gapThreshold`即使在none/asbar下也须为合法有限小数；只有large策略使用其数值参与分析身份。

## 示例：同步改为bounded，并保留快速买卖点

以下是一组完整的5/6预设。两个预设的分析字段相同，只切换输出级别，因此笔、线段、中枢及买卖点来自同一次分析。

```ini
[5]
stroke.rule=strict
stroke.endpoint=bounded
stroke.gap=none
segment.method=feature
center.strokeFormation=segment
signals.publication=early
outputs.levels=stroke
projection.segmentBoundary=extreme
projection.centerBox=initial

[6]
stroke.rule=strict
stroke.endpoint=bounded
stroke.gap=none
segment.method=feature
center.strokeFormation=segment
signals.publication=early
outputs.levels=segment
projection.segmentBoundary=extreme
projection.centerBox=initial
```

在现有主图中替换这些赋值，保留后面的画线、文字及止损显示语句：

```text
XC:=TDXDLL1(40,C,V,0);
BI:=TDXDLL1(1,H,L,5);
SEG:=TDXDLL1(1,H,L,6);
ZG:=TDXDLL1(2,H,L,5);
ZD:=TDXDLL1(3,H,L,5);
BS:=TDXDLL1(41,H,L,5);
ST:=TDXDLL1(43,H,L,5);
```

40号注册真实收盘价和成交量，不按预设选择分析，继续保留这行。买点选股的44号、卖点选股的45号也同步改用5：

```text
{买点选股}
XC:=TDXDLL1(40,C,V,0);
LIVE:=TDXDLL1(44,H,L,5);
LIVE>=1 AND LIVE<=3;
```

```text
{卖点选股}
XC:=TDXDLL1(40,C,V,0);
LIVE:=TDXDLL1(45,H,L,5);
LIVE>=11 AND LIVE<=13;
```

若要切换4K笔，两节都改`stroke.rule=4k`；若要启用大缺口，两节都改`stroke.gap=large`并添加`stroke.gapThreshold=0.02`。不要只改黄笔预设而保留中枢/买卖点的旧笔算法。
函数41并不强制开启early：5/41、6/42、7/43各组同类函数都遵从预设的`signals.publication`。

## 调试函数（50..58）与主图 DBG 开关

`Main.cpp` 额外注册了 `50..58` 号只读调试导出函数，全部复用现有 4 槽 LRU `FamilyAnalysis` 缓存（与 `1..13`/`41..45` 共享同一分析结果，零额外分析构建），绝不改动核心笔/线段/中枢/买卖点：

| 编号 | 含义 | 主图默认预设 |
|---|---|---|
| `50` / `51` | 发生包含合并（`last > first`）的合并 K 线上沿 / 下沿，其余为 `0`（第 62/65 课） | `0` |
| `52` | 合并分型标注：极值 K 线优先写 `+1`（顶）/ `-1`（底），成立 K 线在空位写 `+2` / `-2`（第 62 课） | `0` |
| `53` | 线段转折特征序列原因码：转折点写 `±1` 无缺口 / `±2` 缺口反确 / `±3` 起点被破 Keep / `±4` Revise/Stroke / `±5` 启发式；缺口反向分型确认点空位写 `±21`（第 67/71 课） | `1` |
| `54` / `55` | 线段特征序列元素上沿 / 下沿：空位补 `e1`/`e3`，核心转折元素 `e2` 覆盖（第 67/71 课） | `1` |
| `56` | 显示端点定型状态：`+1` 已定型 / `-1` 演化未定型 | `0` |
| `57` | 末端只读预览虚笔：最后已确认端点写 `±1`，预览极值 K 线写 `±2`（绝不修改核心端点） | `0` |
| `58` | 中枢延伸满 9 段升级提示：第 9 段终点输出 `+9`（上升中枢）/ `-9`（下降中枢）（第 20 课） | `2` |

[主图公式](../formulas/chan-main.txt) 顶部提供默认关闭的 `DBG:=0;` 开关（`0` 关 / `1` 合并 K 线与分型 / `2` 特征序列+定型+虚笔+9段 / `3` 全部）。为避免通达信公式变量名长度受限，所有调试变量统一采用 2~3 字母英文（`DBG`/`DM`/`DS`/`MH`/`ML`/`FX`/`EC`/`EH`/`EL`/`PF`/`VT`/`CU`）。建议删去 `DBG:=0;` 后在通达信公式参数栏建立参数 `DBG(0,3,0)`，以便看盘时通过调参快捷键即时开关。若在自定义 INI 中改用成对预设（如 `5`/`6`），可将 `50/51/52/56/57/58` 的预设号同步改为 `5`、`53/54/55` 同步改为 `6`。

## 配置诊断

可在临时指标中加入：

```text
配置状态:TDXDLL1(46,H,L,5),NODRAW;
```

| 返回值 | 含义 | 检查项 |
|---|---|---|
| 0 | 合法 | 预设已加载 |
| 1 | 编号非法 | 须为0..9999整数，不能传旧整数配置码 |
| 2 | 预设不存在 | INI是否在DLL目录、是否已重载、是否有该节 |
| 3 | 文件无法读取 | INI路径、访问权限、文件是否可读 |
| 4 | 字段或依赖非法 | 拼写、枚举值、重复字段/节、阈值及依赖约束 |

非法预设输出0，可能表现为没有线条或买卖点，先用46号检查。空白图表不代表结构算法没有找到信号。
接口开发与旧配置一次性迁移见 [配置体系重构文档](nextjs-quant-config-redesign.md) 和 [映射表](legacy-config-map.csv)。旧映射表用于迁移，不能直接将旧码传给当前DLL。
