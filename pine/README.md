# CZSC 缠论主图 · TradingView Pine Script v6

## 1. 简介与定位

[`chan-main.pine`](chan-main.pine) 是 `czsc-tdx` C++ 引擎（**api v23**）的 TradingView Pine Script v6 移植版本，口径以
《缠中说禅教你炒股票108课》原文为准，原文未定义处的取舍与 [`docs/chan-ambiguity-decisions.md`](../docs/chan-ambiguity-decisions.md)
保持一致。单文件、零外部库依赖，在 Pine Editor 中全文粘贴即可使用。

与常见的“全量批处理重算”脚本不同，本指标**只在每根闭合 K 线上推进一步**（`barstate.isconfirmed`），
笔、线段、中枢、走势与买卖点都按当下已知信息因果推进，**不使用未来函数**。信号先出现、后可能被结构否定；
出现与撤销都只写在各自发生的那根 K 线上，历史柱不会回溯改写。

当前版本默认口径为 **`new` 笔规则 + `bounded` 笔端点 + `feature` 特征序列线段 + `Revise` 起点被破 +
`Segment` 笔中枢归属 + `Early` 发布**。五种笔规则（`strict` / `new` / `czsc` / `4k` / `fractal`）、
三种笔端点（`extreme` / `second` / `bounded`）、三种缺口策略（`none` / `asbar` / `large`）与三种线段方法
（`feature` / `featureMerged` / `heuristic`）全部已移植，并可在面板中直接切换。高层多级递归、区间套、
均线吻、独立副图输出等仍未移植（见 §3.6）。

## 2. 安装与使用

1. 打开 TradingView，底部 **Pine Editor** → **打开** → **新建指标**；
2. 删除模板内容，把 [`chan-main.pine`](chan-main.pine) 全文粘贴进去；
3. **保存**（建议命名 `CZSC 缠论主图`），点击 **添加到图表**；
4. 指标已声明 `overlay=true`，直接叠加在主图上；建议日线或更高周期使用。

注意事项：

- 指标在每根**闭合** K 线上推进；盘中未闭合 K 线不进入分析状态。切换标的、周期或重新加载脚本会重建状态。
- TradingView 按历史容量逐根执行脚本；在常见的 10,000 根加载窗口内，`plotshape` / `plot` 输出的买卖点与
  冻结止损**全程保留**。`line` / `box` / `label` 绘图对象受 §5 的分层配额限制，只保留最近的部分。
- **所有输入按分组独立生效**，没有“预设 / 自定义”总开关；修改任一输入后，TradingView 会按新参数重算全部历史，
  不需要先切换到某个模式。输入项与绘图上限见文件头部 `input.*` 与 `indicator(...)` 声明；修改源码后需重新保存并重载指标。

## 3. 配置面板与口径对照

### 3.1 输入项（全部直接生效）

| 分组 | 输入标题 | 可选项 | 默认 | 说明 |
| --- | --- | --- | --- | --- |
| `笔划分` | `笔规则` | `strict` / `new` / `czsc` / `4k` / `fractal` | `new` | 跨度、价位推进与分型互含的取舍，见 §3.3 |
| `笔划分` | `笔端点` | `extreme` / `second` / `bounded` | `bounded` | 极值端点、次极值补选或合并 K 线包络 |
| `笔划分` | `笔中缺口` | `none` / `asbar` / `large` | `none` | 只统计笔端点闭区间内的同向原始跳空 |
| `笔划分` | `大缺口阈值` | `0.0001`–`0.9999`（步长 `0.005`） | `0.02` | 仅 `large` 生效，比例须严格大于阈值 |
| `线段划分` | `线段方法` | `feature` / `featureMerged` / `heuristic` | `feature` | 第 71 课特征序列 / 旧连续合并 / 启发式 |
| `线段划分` | `起点被破` | `Keep` / `Revise` / `Stroke` | `Revise` | 已确认线段起点被后一笔破坏时的处理 |
| `线段划分` | `线段显示端点` | `Extreme` / `First` / `Last` | `Extreme` | 只改显示坐标，不改划分与信号 |
| `中枢与买卖点` | `分析级别` | `笔` / `线段` | `笔` | 决定中枢、走势与买卖点的分析级别 |
| `中枢与买卖点` | `笔中枢归属` | `Entry` / `Segment` | `Segment` | 进入段成枢或按所属特征序列线段筛选 |
| `中枢与买卖点` | `中枢显示区间` | `Initial` / `Extended` | `Initial` | 只改中枢框，不改结构、信号与止损 |
| `中枢与买卖点` | `信号发布` | `Early` / `Standard` | `Early` | 端点确认即发布，或等待下一端点 |
| `显示与调试` | `DBG` | `0` / `1` / `2` / `3` | `0` | 调试图层，见 §5 |
| `显示与调试` | `显示盘中虚笔` | 开 / 关 | 开 | 盘中未闭合 K 线的只读预览 |
| `显示与调试` | `显示状态表` | 开 / 关 | 开 | 右上角 6 行状态表 |
| `显示与调试` | `运行结构自检` | 开 / 关 | 关 | 逐根检查端点交替、线段来自笔链、中枢区间等不变量，失败时 `runtime.error` |

### 3.2 实时口径与状态表

`笔划分`、`线段划分`、`中枢与买卖点`、`显示与调试` 四组输入地位相同，任意组合都会直接参与计算；
不再需要先切到“自定义”，任何输入项都不会被隐藏的内置口径覆盖或锁定。

右上角状态表首行 `口径` 实时展示**归一化后的实际值**，格式为
`笔规则/笔端点[/缺口[(阈值)]] · 线段方法/起点被破`：

- 默认：`new/bounded · feature/Revise`；
- 启用缺口：`new/bounded/asbar · feature/Revise`；`large` 附带阈值，如 `new/bounded/large(0.02) · feature/Revise`；
- `fractal` 会省略缺口段；线段级中枢的归属在末行显示为 `Entry`。

末行 `端点 / 归属 / 区间` 展示 `线段显示端点 / 笔中枢归属 / 中枢显示区间`，例如默认的
`Extreme / Segment / Initial`。两行都反映归一化结果，而不是面板里可能已被自动忽略的原始选项。

### 3.3 笔规则、端点、缺口与线段的实际口径

`笔规则`：

| 值 | 成笔条件 |
| --- | --- |
| `strict` | 合并 K 线跨度 ≥ 4（原文严格笔） |
| `new` | 合并跨度 ≥ 3 且原始跨度 ≥ 4（默认） |
| `czsc` | 合并跨度 ≥ 3，并否决分型 K 线互含 |
| `4k` | 合并跨度 ≥ 3 且原始跨度 ≥ 3 |
| `fractal` | 分型直连，无跨度门槛，也不做极值推进与互含检查；自动忽略缺口 |

`笔端点`：

- `extreme`：同型分型取极值延伸；异型须满足跨度与价位推进（第 62/65 课）。
- `second`：仅在极值因跨度不足受阻时，尝试其后相邻的一个同型分型（次高顶 / 次低底）；失败不继续搜索。
- `bounded`：合并 K 线包络。同型末端照常延伸；原始影线只作延伸候选，不能反向成笔，也不满足 `Early`
  发布资格。已确认链仍可修正/回退，当前**不承诺端点定型**（对应 C 引擎 `confirmedAt = -1`），
  笔级 `finalPivots = 0`；`DBG >= 2` 时最近至多 60 个端点会标 `未定`。

`笔中缺口`：

- `none`：不启用。
- `asbar`：每个同向缺口给合并跨度与原始跨度各 +1，其余笔约束不变。
- `large`：包含 `asbar` 计数；同向缺口比例严格大于 `大缺口阈值` 时只跳过跨度，其他约束（价位推进、
  顶高于底、`czsc` 互含、`bounded` 包络）仍须成立。
- 缺口只统计端点闭区间内、原始相邻 K 线的同向跳空，不等待回补，也不读取未来。`fractal` 强制 `none`。

`线段方法`：

- `feature`：第 71 课特征序列，转折两侧元素不合并（默认）。
- `featureMerged`：旧连续合并特征序列。
- `heuristic`：启发式转折；`线段显示端点` 会被强制为 `Extreme`。

`起点被破`：`Keep` 保留既有段边界，不向前修正；`Revise` 在起点被破后把本段起点修正到新极值（默认）；
`Stroke` 在 `Keep` 基础上允许破坏起点的那一笔直接升级为线段（一笔成段）。

### 3.4 自动约束归一化

以下组合会自动归一化，状态表按归一化后的值显示：

| 选择 | 自动约束 |
| --- | --- |
| `笔规则=fractal` | `笔中缺口` 强制 `none`，`大缺口阈值` 不参与；状态表不显示缺口段 |
| `线段方法=heuristic` | `线段显示端点` 强制 `Extreme`，`First` / `Last` 不生效 |
| `分析级别=线段` | `笔中枢归属` 强制 `Entry`（线段级沿用进入段），即使面板仍选 `Segment` |
| `笔端点=bounded` | 末端延伸候选不触发 `Early` 信号；笔级 `finalPivots = 0`，端点不承诺定型 |

`线段显示端点` 与 `中枢显示区间` 都只改变绘图坐标，不改变笔/线段划分、中枢区间、买卖点与冻结止损。
`Early` 只对真实已确认分型（`fractalAt >= 0` 且非延伸候选）发布，后续结构变化可撤销。

### 3.5 经典通达信内置 0/1/2 口径速查

Pine 默认值已不是通达信内置预设。要复现内置 0/1/2，把面板改为下表中的组合即可；
尤其注意 `笔端点` 默认是 `bounded`，必须改回 `extreme`。

| 通达信预设 | `笔规则` | `笔端点` | `笔中缺口` | `线段方法` | `起点被破` | `分析级别` | `笔中枢归属` | `中枢显示区间` | `信号发布` |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `0 笔级` | `strict` | `extreme` | `none` | `feature` | `Keep` | `笔` | `Entry` | `Initial` | `Standard` |
| `1 线段级` | `strict` | `extreme` | `none` | `feature` | `Keep` | `线段` | `Entry`（自动） | `Initial` | `Standard` |
| `2 所属线段笔中枢` | `strict` | `extreme` | `none` | `feature` | `Keep` | `笔` | `Segment` | `Initial` | `Early` |

说明：

- 内置 `0` / `1` 使用进入段成枢与标准发布；内置 `2` 使用所属特征序列线段笔中枢与快速发布。
- `Segment` 归属按父线段筛选笔中枢：上升父段下上下、下降父段上下上，三笔及延伸不跨父段；父段未定型则中枢未定型。
- `Initial` 中枢框只画前三构件范围，`Extended` 画到最后成员真实极值；两者都不改变结构、信号与止损。
- `First` / `Last` 只改变线段端点行的显示坐标，划分与信号仍按真实极值。

### 3.6 支持与延后项

已支持：

- 五种笔规则 `strict` / `new` / `czsc` / `4k` / `fractal`；
- 三种笔端点 `extreme` / `second` / `bounded`，以及 `bounded` 的合并 K 线包络与尾部修复；
- 笔中缺口 `none` / `asbar` / `large` 与 `大缺口阈值`；
- 特征序列线段 `feature` / `featureMerged` 与启发式 `heuristic`，起点被破 `Keep` / `Revise` / `Stroke`；
- 笔级、线段级中枢，以及所属特征序列线段笔中枢（`Segment`）；
- 三类买卖点与 `Early` / `Standard` 两种发布口径；
- MACD 能量表（EMA12/26、DEA、红/绿柱面积）与背驰力度（第 15/24 课），用于一类买卖点判定；
- 冻结止损、信号撤销、近三根有效状态；
- 合并且分型、特征序列、9 段升级等调试图层。

明确延后（Pine 版暂不提供）：

- 高层多级递归信号（R4）与区间套；
- 均线吻（第 11/12 课）；
- 通达信独立副图 4 / 8 / 9 / 10–12 号数值输出；
- 第 90 课因果 BOLL；
- 事后复盘 13 号。

完整 C 接口能力仍以根 README 与 `adapter/czsc_api.h` 为准。

## 4. 当下买卖点、冻结止损与盘中预览

- **历史买卖点**由 6 个 `plotshape` 输出：一/二/三买为红色向上标签（码 `1/2/3`），一/二/三卖为绿色向下标签
  （码 `11/12/13`）。标记写在信号**当下可知**的那根闭合 K 线上，不回填到历史极值。
- **冻结止损**由两条 `plot`（`style_circles`）输出，口径随 `信号发布` 变化，并在发布时冻结；
  后续结构撤销不会移动历史止损点：
  - **`Early`（默认）**：一/二/三类买卖点均冻结原信号端点顶/底分型极值——买点取底分型最低价，
    卖点取顶分型最高价；
  - **`Standard`（经典预设 0 / 1）**：一/二类使用信号点极值；三类买点使用对应中枢上沿 `ZG`，
    三类卖点使用下沿 `ZD`（第 20/21 课）。
- **同根取胜**：同一根 K 线按一类 `30` > 三类 `20` > 二类 `10` 的优先级只显示一个买卖方向。
- **撤销**：结构被否定时删除有效状态，并在撤销发生的 K 线上触发撤销事件；已画出的历史标签保持不变。
  这不是自动成交止损，价格触及止损线需自行处理。
- **盘中预览**：未闭合 K 线上，若开启 `显示盘中虚笔`，用黄色点线把最后一个已确认端点连到当前极值
  （`VirtualTail`）。它只读查询闭合数据与当前高低价，不写入分析状态、不改变闭合 K 线的笔/线段/信号。
  `DBG >= 2` 时，最后已确认 K 线也会显示“收盘预览”虚笔。
- 状态表“虚笔”一行显示 `盘中预览` / `收盘预览` / `—`，便于确认当前预览来源。

## 5. 调试透视（`DBG 0..3`）与 10,000 根绘图配额

`DBG` 对应通达信 `formulas/chan-main.txt` 的 50–58 号调试图层：

| DBG | 叠加内容 | 对应编号 |
| --- | --- | --- |
| `0` | 关闭，主图保持默认视觉 | — |
| `1` | 合并 K 线框（青色）、顶底分型标签（`顶`/`底` 与成立点 `成`） | `50/51`、`52` |
| `2` | 特征序列元素框（蓝色）、线段转折原因（`无缺`/`缺确`/`破起`/`修/笔`/`反确`）、未定端点提醒（`未定`）、9 段升级标签（`9段`）、最后已确认 K 线的收盘虚笔 | `54/55`、`53`、`56`、`58`、`57` |
| `3` | 全部调试图层 | `50`–`58` |

绘图池按层**独占配额**，超出时从最旧对象开始删除；`indicator(...)` 声明 `max_lines_count=500`、
`max_boxes_count=500`、`max_labels_count=500`。实际分配如下：

| 池 | 实际使用 / 上限 | 构成 |
| --- | --- | --- |
| 线 | **481 / 500** | 320 笔 + 160 线段 + 1 虚笔 |
| 框 | **480 / 500** | 120 中枢 + 180 合并 K 线 + 180 特征元素 |
| 标签 | **440 / 500** | 200 分型 + 120 转折/反确 + 60 未定 + 60 九段升级 |

因此调试开关只会占用各自层的剩余余量，不会挤掉其他层的对象；`plotshape` / `plot` 属于序列输出，
不受上述 500 配额影响，10,000 根内的历史信号全程保留。

## 6. 告警配置与状态表

### 6.1 `alertcondition()`

| 条件名 | 触发含义 | 默认消息 |
| --- | --- | --- |
| `出现买点` | 闭合 K 线上显示任一买点（`1/2/3`） | `CZSC 出现买点` |
| `出现卖点` | 闭合 K 线上显示任一卖点（`11/12/13`） | `CZSC 出现卖点` |
| `结构撤销` | 闭合 K 线上发生结构否定 | `CZSC 信号失效` |

在 TradingView **创建告警** 对话框中选择本指标与对应条件即可；消息模板可自行改写。

### 6.2 单根收盘聚合 `alert()`

当一根闭合 K 线产生任意出现/撤销事件时，指标调用
`alert(alertPayload(engine), alert.freq_once_per_bar_close)`，载荷为单行 JSON：

```json
{
  "level": "stroke | segment",
  "publication": "Early | Standard",
  "events": [
    {
      "action": "appear | revoke",
      "bar": 1234,
      "eventTime": 1735689600000,
      "originIndex": 1200,
      "originTime": 1735000000000,
      "type": 1,
      "stop": 3301.25
    }
  ]
}
```

`type` 为买卖点码（`1/2/3/11/12/13`），`stop` 为发布时冻结的失效价（口径同 §4：`Early` 取信号端点分型极值；
`Standard` 一/二类取信号点极值、三类取中枢 `ZG`/`ZD`），`originIndex` / `originTime` 指向信号原始极值位置。
同一根 K 线可包含多个事件，按 `(originIndex, type)` 排序，先出现后撤销。

### 6.3 状态表

右上角 6 行状态表（`显示状态表` 可关）：

| 行 | 内容 |
| --- | --- |
| 1 | 当前生效口径（`笔规则/笔端点[/缺口[(阈值)]] · 线段方法/起点被破`，如 `new/bounded · feature/Revise`） |
| 2 | 级别 / 发布（`笔`/`线段` + `Early`/`Standard`） |
| 3 | 分析起点时间 |
| 4 | 近三根买 / 卖码 |
| 5 | 虚笔状态（`盘中预览` / `收盘预览` / `—`） |
| 6 | 端点 / 归属 / 区间（如 `Extreme / Segment / Initial`） |

“近三根”与通达信 44/45 号一致：按原 `(index, type)` 关联撤销，同类型旧点失效不会误伤新点；
超过三根的信号退出窗口。

## 7. 校验与 TradingView 手动验收

### 7.1 本地静态校验

```bash
python tests/check_pine.py
make test
```

`tests/check_pine.py` 对 Pine 源文件做静态校验；`make test` 会一并运行它（以及原有的单元测试与公式校验）。

### 7.2 SSE 2,038 根 C++ Oracle 对齐

默认新口径（`new` + `bounded` + `Revise`）：

```bash
python tests/pine_parity.py generate-harness \
  --stroke-rule new --stroke-endpoint bounded --start-break Revise \
  --out build/chan-main-parity-sse.pine
python tests/pine_parity.py compare <pine-logs.txt> \
  --stroke-rule new --stroke-endpoint bounded --start-break Revise
```

经典预设 2（`strict` + `extreme` + `Keep` + `Segment` + `Early`）：

```bash
python tests/pine_parity.py generate-harness --preset 2 --start-break Keep \
  --out build/chan-main-parity-sse-preset2.pine
python tests/pine_parity.py compare <pine-logs.txt> --preset 2 --start-break Keep
```

`generate-harness` 生成内嵌 2,038 根上证指数日线数据的 Pine 验收脚本；`compare` 将 TradingView 导出的
Pine 日志与 C++ Oracle 逐根比对。`--stroke-rule` / `--stroke-endpoint` / `--start-break` 指定被验收口径：
工具的笔参数默认值是经典 `strict/extreme/none/feature`，`generate-harness` / `export-oracle` 的
`--start-break` 默认 `Keep`；因此验证 Pine 默认口径时必须显式传入
`--stroke-rule new --stroke-endpoint bounded --start-break Revise`。缺口与线段还可用
`--stroke-gap`、`--gap-threshold`、`--segment-method` 指定。

1. 用 `generate-harness` 生成验收脚本；
2. 在 TradingView 中加载该脚本，按 harness 说明导出 Pine 日志；
3. 用 `compare` 与 C++ Oracle 逐根比对，重点抽查 **bar 294 / bar 309** 的端点与信号。

必要时可先导出 Oracle：

```bash
python tests/pine_parity.py export-oracle --preset 2 --start-break Keep --out build/oracle.txt
```

### 7.3 TradingView 托管端手动验收清单

以下步骤必须在 TradingView 网页端**人工执行**；本仓库只提供静态校验与 Oracle 比对工具：

1. **配置生效与归一化**：Pine Editor 编译无错误；分别修改 `笔划分` / `线段划分` / `中枢与买卖点` /
   `显示与调试` 中任一输入，确认无需切换任何预设即按新参数重算；检查状态表首行与末行同步更新。
   重点验证 `fractal` 隐藏缺口、`heuristic` 强制 `Extreme`、线段级强制 `Entry`、`bounded` 下 `未定`
   标记与 `Early` 不发布延伸候选。
2. **默认口径与经典预设 2 对齐**：分别加载 §7.2 的两份 harness，导出日志并 `compare`；人工抽查
   bar 294 / bar 309 的笔线段端点、中枢区间与买卖点。
3. **Bar Replay 与实时未闭合隔离**：进入 Bar Replay 逐步回放，确认盘中虚笔只读、不改变已闭合结构；
   暂停/继续时信号不跳变，只有收盘后才落定；切换周期后状态正确重建。
4. **10k 根 Profiler 性能与配额压测**：加载长历史标的，用 Pine Profiler 观察逐根耗时；
   确认线/框/标签不超过 §5 配额，调试开关全开时无运行时报错。
5. **实时收盘告警实测**：创建 `出现买点` / `出现卖点` / `结构撤销` 告警（或使用 JSON `alert()`），
   确认只在收盘触发，且 `action`、`type`、`stop`、`originIndex` 与图表标记一致。

## 8. 限制与风险

- Pine 版是显示与验收级移植，不包含 C API 的全部能力；需要高层多级递归、区间套、均线吻、独立副图数值、
  第 90 课 BOLL 或事后复盘时，请使用 DLL / Python 接口。
- 绘图对象只保留最近配额内的内容；历史结构需缩小图表或依赖信号序列，而不是依赖 500 个绘图对象。
- 市场有风险，指标输出不构成投资建议；信号失败与止损执行由使用者自行判断。
