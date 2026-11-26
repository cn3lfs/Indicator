#include "check.h"
#include "adapter/czsc_api.h"
#include "core/dynamics.h"
#include "core/engine.h"
#include "core/morphology.h"
#include "core/structure.h"
#include "sse_data.h"
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <vector>
namespace
{
template<class T> std::vector<T> Schema(int32_t (*get)(T*,int32_t))
{
  int n=get(nullptr,0); std::vector<T> rows(n); CHECK(get(rows.data(),n)==n); return rows;
}
template<class T> std::vector<T> Read(const T *(*get)(void*,int32_t,int32_t*),void *h,int level)
{
  int32_t n=0;auto *p=get(h,level,&n); if(!n)return {}; return {p,p+n};
}
template<class T> bool Same(const std::vector<T> &a,const std::vector<T> &b)
{
  return a.size()==b.size() && (a.empty() || !std::memcmp(a.data(),b.data(),a.size()*sizeof(T)));
}
}
TEST(Api20ConfigSchemaAndValidation)
{
  CHECK(sizeof(czsc_config)==36); CHECK(sizeof(czsc_projection)==12);
  CHECK(sizeof(czsc_config_field)==92); CHECK(sizeof(czsc_config_choice)==396); CHECK(sizeof(czsc_config_rule)==204);
  CHECK(sizeof(czsc_input)==(sizeof(void*)==8?40:24));
  czsc_config c{}; REQUIRE(czsc_config_default(&c)==0); CHECK(c.segmentMethod==1);
  CHECK(czsc_config_validate(&c)==0);
  int n=czsc_config_id(&c,nullptr,0); REQUIRE(n>1);std::vector<char> id(n);
  CHECK(czsc_config_id(&c,id.data(),n)==n);
  czsc_config parsed{}; CHECK(czsc_config_parse(id.data(),&parsed)==0);CHECK(!std::memcmp(&c,&parsed,sizeof c));
  CHECK(czsc_config_parse("stroke.rule=4k",&parsed)==0);CHECK(parsed.strokeRule==3 && parsed.segmentMethod==1);
  CHECK(czsc_config_parse("stroke.rule=strict;stroke.rule=new",&parsed)!=0);
  CHECK(czsc_config_parse("unknown=0",&parsed)!=0);
  c.gapThreshold=.25f;std::vector<char> normalized(n);CHECK(czsc_config_id(&c,normalized.data(),n)==n);CHECK(normalized==id);
  c.gapThreshold=std::numeric_limits<float>::quiet_NaN();CHECK(czsc_config_validate(&c)!=0);CHECK(std::strlen(czsc_last_error())>0);
  c.gapThreshold=.02f;c.strokeEndpoint=3;CHECK(czsc_config_validate(&c)!=0);
  auto fields=Schema(czsc_config_fields); auto choices=Schema(czsc_config_choices); auto rules=Schema(czsc_config_rules);
  CHECK(fields.size()==15); CHECK(rules.size()>=5);
  std::set<std::string> unique, keys;
  bool foundDebugField = false;
  for(const auto &f:fields)
  {
    CHECK(f.size==sizeof(f));
    CHECK(unique.insert(f.key).second);
    keys.insert(f.key);
    if (std::string(f.key) == "outputs.debug")
    {
      foundDebugField = true;
      CHECK(f.layer == 1 && f.kind == 0 && f.defaultValue == 0);
    }
  }
  CHECK(foundDebugField);
  int debugChoices = 0;
  for(const auto &o:choices)
  {
    CHECK(o.size==sizeof(o));
    CHECK(unique.insert(o.key).second);
    CHECK(keys.count(o.field)==1);
    CHECK(o.note[0]!=0);
    CHECK(o.original==0 || o.lessons[0]!=0);
    if (std::string(o.field) == "outputs.debug") debugChoices++;
  }
  CHECK(debugChoices == 2);
  for(const auto &r:rules){CHECK(keys.count(r.whenField)==1 && keys.count(r.field)==1);CHECK(r.reason[0]!=0);}
}
TEST(Api20FamilyProjectionAndOutputSelection)
{
  czsc_input in{sizeof(in),SSE_DAILY_COUNT,SSE_DAILY_HIGH,SSE_DAILY_LOW,SSE_DAILY_CLOSE,SSE_DAILY_VOLUME};
  czsc_config c{};czsc_config_default(&c);
  void *h=czsc_build(&in,&c,CZSC_OUTPUT_DEFAULT);REQUIRE(h!=nullptr);
  auto raw=Read(czsc_level_pivots,h,1); auto centers=Read(czsc_level_centers,h,1);
  auto events=Read(czsc_level_events,h,1); auto signals=Read(czsc_level_signals,h,1);
  int count=0;auto *nested=czsc_nested_rows(h,&count);std::vector<czsc_nested> original(nested,nested+count);
  czsc_projection p{sizeof(p),2,0};CHECK(czsc_set_projection(h,&p)==0);  // 第71课第二元素自转折点起，首笔投影即极值
  auto projected=Read(czsc_level_pivots,h,1);CHECK(projected.size()==raw.size());
  bool changed=false;for(std::size_t i=0;i<raw.size();++i){CHECK(projected[i].extremeIndex==raw[i].extremeIndex);changed|=projected[i].index!=raw[i].index;}
  CHECK(changed);CHECK(Same(events,Read(czsc_level_events,h,1)));CHECK(Same(signals,Read(czsc_level_signals,h,1)));
  nested=czsc_nested_rows(h,&count);CHECK(Same(original,std::vector<czsc_nested>(nested,nested+count)));
  p.segmentBoundary=0;p.centerBox=1;CHECK(czsc_set_projection(h,&p)==0);
  CHECK(Same(raw,Read(czsc_level_pivots,h,1)));CHECK(Same(centers,Read(czsc_level_centers,h,1)));
  p.segmentBoundary=99;CHECK(czsc_set_projection(h,&p)!=0);CHECK(Same(raw,Read(czsc_level_pivots,h,1)));
  czsc_snapshot_free(h);
  CHECK(czsc_build(&in,&c,0)==nullptr);CHECK(czsc_build(&in,&c,CZSC_OUTPUT_STROKE|CZSC_OUTPUT_NESTED)==nullptr);
  h=czsc_build(&in,&c,CZSC_OUTPUT_STROKE);REQUIRE(h);CHECK(czsc_level_pivots(h,1,&count)==nullptr && count==0);
  CHECK(czsc_level_events(h,0,&count)==nullptr && count==0);czsc_snapshot_free(h);
  c.segmentMethod=0;h=czsc_build(&in,&c,3);REQUIRE(h);p.segmentBoundary=1;CHECK(czsc_set_projection(h,&p)!=0);czsc_snapshot_free(h);
}

// v23：调试透视表（CZSC_OUTPUT_DEBUG）与只读末端预览虚笔（不改变核心划分）
TEST(Api23DebugTablesAndVirtualTail)
{
  czsc_input in{sizeof(in), SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME};
  czsc_config cfg{};
  REQUIRE(czsc_config_default(&cfg) == 0);

  // 未请求 CZSC_OUTPUT_DEBUG：所有 czsc_debug_* 返回 NULL、count=0 并置 CZSC_ERR_UNREQUESTED
  void *hDef = czsc_build(&in, &cfg, CZSC_OUTPUT_DEFAULT);
  REQUIRE(hDef != nullptr);
  int32_t count = 99;
  CHECK(czsc_debug_merged_bars(hDef, &count) == nullptr && count == 0 && czsc_last_error_code() == CZSC_ERR_UNREQUESTED);
  count = 99;
  CHECK(czsc_debug_fractals(hDef, &count) == nullptr && count == 0 && czsc_last_error_code() == CZSC_ERR_UNREQUESTED);
  count = 99;
  CHECK(czsc_debug_eigen_fx(hDef, &count) == nullptr && count == 0 && czsc_last_error_code() == CZSC_ERR_UNREQUESTED);

  // 请求 CZSC_OUTPUT_ALL（含 CZSC_OUTPUT_DEBUG）：全部核心业务表与 CZSC_OUTPUT_DEFAULT 逐字节一致
  void *hAll = czsc_build(&in, &cfg, CZSC_OUTPUT_ALL);
  REQUIRE(hAll != nullptr);
  CHECK(czsc_last_error_code() == CZSC_ERR_OK);
  for (int level = 0; level < 2; ++level)
  {
    CHECK(Same(Read(czsc_level_pivots, hDef, level), Read(czsc_level_pivots, hAll, level)));
    CHECK(Same(Read(czsc_level_centers, hDef, level), Read(czsc_level_centers, hAll, level)));
    CHECK(Same(Read(czsc_level_movements, hDef, level), Read(czsc_level_movements, hAll, level)));
    CHECK(Same(Read(czsc_level_breakouts, hDef, level), Read(czsc_level_breakouts, hAll, level)));
    CHECK(Same(Read(czsc_level_signals, hDef, level), Read(czsc_level_signals, hAll, level)));
    CHECK(Same(Read(czsc_level_events, hDef, level), Read(czsc_level_events, hAll, level)));
    CHECK(Same(Read(czsc_level_bars, hDef, level), Read(czsc_level_bars, hAll, level)));
  }

  // 对照核心模块输出：合并K线、分型、特征序列证据
  chan::Series s;
  s.high.assign(SSE_DAILY_HIGH, SSE_DAILY_HIGH + SSE_DAILY_COUNT);
  s.low.assign(SSE_DAILY_LOW, SSE_DAILY_LOW + SSE_DAILY_COUNT);
  s.close.assign(SSE_DAILY_CLOSE, SSE_DAILY_CLOSE + SSE_DAILY_COUNT);
  s.volume.assign(SSE_DAILY_VOLUME, SSE_DAILY_VOLUME + SSE_DAILY_COUNT);
  chan::FamilyAnalysis fam = chan::AnalyzeFamily(s, chan::AnalysisConfig{});

  int32_t mbCount = 0;
  const czsc_merged_bar *mb = czsc_debug_merged_bars(hAll, &mbCount);
  REQUIRE(mb != nullptr && mbCount == static_cast<int32_t>(fam.levels[0].inputs->bars.size()));
  CHECK(czsc_last_error_code() == CZSC_ERR_OK);
  for (int32_t i = 0; i < mbCount; ++i)
  {
    const chan::MergedBar &ref = fam.levels[0].inputs->bars[static_cast<std::size_t>(i)];
    CHECK(mb[i].size == sizeof(czsc_merged_bar) && mb[i].first == ref.first && mb[i].last == ref.last &&
          mb[i].highAt == ref.highAt && mb[i].lowAt == ref.lowAt && mb[i].high == ref.high && mb[i].low == ref.low);
  }

  int32_t fxCount = 0;
  const czsc_fractal *fx = czsc_debug_fractals(hAll, &fxCount);
  REQUIRE(fx != nullptr && fxCount == static_cast<int32_t>(fam.levels[0].inputs->fractals.size()));
  for (int32_t i = 0; i < fxCount; ++i)
  {
    const chan::Fractal &ref = fam.levels[0].inputs->fractals[static_cast<std::size_t>(i)];
    CHECK(fx[i].size == sizeof(czsc_fractal) && fx[i].kind == static_cast<int32_t>(ref.kind) &&
          fx[i].index == ref.index && fx[i].merged == ref.merged && fx[i].high == ref.high &&
          fx[i].low == ref.low && fx[i].confirmedAt == ref.confirmedAt);
  }

  int32_t evCount = 0;
  const czsc_eigen_fx *evs = czsc_debug_eigen_fx(hAll, &evCount);
  REQUIRE(evs != nullptr && evCount == static_cast<int32_t>(fam.levels[1].segmentEvidences.size()) && evCount > 0);
  for (int32_t i = 0; i < evCount; ++i)
  {
    const chan::SegmentEvidence &ref = fam.levels[1].segmentEvidences[static_cast<std::size_t>(i)];
    CHECK(evs[i].size == sizeof(czsc_eigen_fx) && evs[i].segmentPivot == ref.segmentPivot &&
          evs[i].pivotBar == ref.pivotBar && evs[i].direction == ref.direction &&
          evs[i].reason == static_cast<int32_t>(ref.reason) && evs[i].hasGap == (ref.hasGap ? 1 : 0) &&
          evs[i].reverseConfirmBar == ref.reverseConfirmBar &&
          evs[i].e1StartPivot == ref.e1.startPivot && evs[i].e1EndPivot == ref.e1.endPivot &&
          evs[i].e2StartBar == ref.e2.startBar && evs[i].e2High == ref.e2.high &&
          evs[i].e3EndBar == ref.e3.endBar && evs[i].e3Low == ref.e3.low);
  }

  // 只读末端预览虚笔：对照 ComputeVirtualTail 且绝不写入 pivots
  for (int level = 0; level < 2; ++level)
  {
    czsc_virtual_tail vt{};
    REQUIRE(czsc_level_virtual_tail(hAll, level, &vt) == 0);
    CHECK(czsc_last_error_code() == CZSC_ERR_OK);
    chan::VirtualTail ref = chan::ComputeVirtualTail(s, fam.levels[static_cast<std::size_t>(level)].snapshot.pivots);
    CHECK(vt.size == sizeof(czsc_virtual_tail) && vt.valid == (ref.valid ? 1 : 0) &&
          vt.fromPivot == ref.fromPivot && vt.toIndex == ref.toIndex && vt.price == ref.price);
    if (vt.valid) CHECK(vt.kind == static_cast<int32_t>(ref.kind));
    else CHECK(vt.kind == 0);
  }

  // 仅请求笔级 + 调试表时，仍可导出特征序列调试表；访问未请求级别返回 CZSC_ERR_UNREQUESTED
  void *hStrokeDebug = czsc_build(&in, &cfg, CZSC_OUTPUT_STROKE | CZSC_OUTPUT_DEBUG);
  REQUIRE(hStrokeDebug != nullptr);
  int32_t evCountStroke = 0;
  CHECK(czsc_debug_eigen_fx(hStrokeDebug, &evCountStroke) != nullptr && evCountStroke == evCount);
  czsc_virtual_tail vtUnreq{};
  CHECK(czsc_level_virtual_tail(hStrokeDebug, 1, &vtUnreq) != 0 && czsc_last_error_code() == CZSC_ERR_UNREQUESTED);

  // 空序列的虚拟尾与调试表
  czsc_input emptyIn{sizeof(emptyIn), 0, nullptr, nullptr, nullptr, nullptr};
  void *hEmpty = czsc_build(&emptyIn, &cfg, CZSC_OUTPUT_ALL);
  REQUIRE(hEmpty != nullptr);
  czsc_virtual_tail emptyVt{};
  REQUIRE(czsc_level_virtual_tail(hEmpty, 0, &emptyVt) == 0);
  CHECK(emptyVt.size == sizeof(czsc_virtual_tail) && emptyVt.valid == 0 && emptyVt.fromPivot == -1 && emptyVt.toIndex == -1);
  int32_t emptyN = -1;
  czsc_debug_merged_bars(hEmpty, &emptyN);
  CHECK(emptyN == 0 && czsc_last_error_code() == CZSC_ERR_OK);

  czsc_snapshot_free(hEmpty);
  czsc_snapshot_free(hStrokeDebug);
  czsc_snapshot_free(hAll);
  czsc_snapshot_free(hDef);
}

// v23：中枢9段升级/扩展簇、BOLL(20,2)因果性 与 高层递归信号表
TEST(Api23CenterUpgradeBollAndRecursiveSignals)
{
  // 1) SSE 上的中枢字段与 BOLL(20, 2)
  czsc_input sseIn{sizeof(sseIn), SSE_DAILY_COUNT, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME};
  czsc_config cfg{};
  REQUIRE(czsc_config_default(&cfg) == 0);
  void *hSse = czsc_build(&sseIn, &cfg, CZSC_OUTPUT_DEFAULT);
  REQUIRE(hSse != nullptr);

  chan::Series s;
  s.high.assign(SSE_DAILY_HIGH, SSE_DAILY_HIGH + SSE_DAILY_COUNT);
  s.low.assign(SSE_DAILY_LOW, SSE_DAILY_LOW + SSE_DAILY_COUNT);
  s.close.assign(SSE_DAILY_CLOSE, SSE_DAILY_CLOSE + SSE_DAILY_COUNT);
  s.volume.assign(SSE_DAILY_VOLUME, SSE_DAILY_VOLUME + SSE_DAILY_COUNT);
  chan::FamilyAnalysis fam = chan::AnalyzeFamily(s, chan::AnalysisConfig{});
  chan::Bollinger refBoll = chan::BuildBollinger(s);

  for (int level = 0; level < 2; ++level)
  {
    auto centers = Read(czsc_level_centers, hSse, level);
    const auto &refCenters = fam.levels[static_cast<std::size_t>(level)].snapshot.centers;
    auto refClusters = chan::CenterExpansionClusters(refCenters);
    REQUIRE(centers.size() == refCenters.size());
    for (std::size_t i = 0; i < centers.size(); ++i)
    {
      int expectMembers = refCenters[i].lastPivot - refCenters[i].firstPivot;
      CHECK(centers[i].memberCount == expectMembers);
      CHECK(centers[i].extendedUpgrade == (expectMembers >= 9 ? 1 : 0));
      CHECK(centers[i].expansionCluster == refClusters[i]);
    }
  }

  auto bars = Read(czsc_level_bars, hSse, 0);
  REQUIRE(bars.size() == static_cast<std::size_t>(SSE_DAILY_COUNT));
  for (std::size_t i = 0; i < bars.size(); ++i)
  {
    CHECK(bars[i].bollMid == refBoll.mid[i] && bars[i].bollUpper == refBoll.upper[i] &&
          bars[i].bollLower == refBoll.lower[i]);
    CHECK(bars[i].bollLower <= bars[i].bollMid && bars[i].bollMid <= bars[i].bollUpper);
    CHECK(std::fabs(bars[i].bollMid - bars[i].maLong) <= 1e-3f * std::fabs(bars[i].maLong) + 1e-4f);
  }
  // BOLL 严格因果：前缀与全量逐根逐位一致
  czsc_input preIn = sseIn;
  preIn.n = 300;
  void *hPre = czsc_build(&preIn, &cfg, CZSC_OUTPUT_STROKE);
  REQUIRE(hPre != nullptr);
  auto preBars = Read(czsc_level_bars, hPre, 0);
  REQUIRE(preBars.size() == 300);
  for (std::size_t i = 0; i < 300; ++i)
  {
    CHECK(preBars[i].bollMid == bars[i].bollMid && preBars[i].bollUpper == bars[i].bollUpper &&
          preBars[i].bollLower == bars[i].bollLower);
  }
  czsc_snapshot_free(hPre);
  czsc_snapshot_free(hSse);

  // 2) 手工构造震荡横盘序列验证第20课中枢延伸满9段升级（extendedUpgrade == 1）
  std::vector<float> oscH, oscL, oscC, oscV;
  auto pushWave = [&](float from, float to, int steps) {
    for (int i = 1; i <= steps; ++i)
    {
      float p = from + (to - from) * (static_cast<float>(i) / static_cast<float>(steps));
      oscH.push_back(p + 0.5f);
      oscL.push_back(p - 0.5f);
      oscC.push_back(p);
      oscV.push_back(100.0f);
    }
  };
  oscH.push_back(90.5f); oscL.push_back(89.5f); oscC.push_back(90.0f); oscV.push_back(100.0f);
  pushWave(90.0f, 110.0f, 6);
  for (int w = 0; w < 6; ++w)
  {
    pushWave(110.0f, 100.0f, 6);
    pushWave(100.0f, 110.0f, 6);
  }
  czsc_input oscIn{sizeof(oscIn), static_cast<int32_t>(oscH.size()), oscH.data(), oscL.data(), oscC.data(), oscV.data()};
  void *hOsc = czsc_build(&oscIn, &cfg, CZSC_OUTPUT_STROKE);
  REQUIRE(hOsc != nullptr);
  auto oscCenters = Read(czsc_level_centers, hOsc, 0);
  bool foundNine = false;
  for (const auto &c : oscCenters)
    if (c.memberCount >= 9 && c.extendedUpgrade == 1) foundNine = true;
  CHECK(foundNine);
  czsc_snapshot_free(hOsc);

  // 3) 12 倍拼接上证序列上的高层递归信号（level >= 1）与前缀因果验证
  std::vector<float> rh, rl, rc, rv;
  for (const SseSample &sample : SseSamples())
  {
    if (std::string(sample.name) == "sse-x12")
    {
      rh = sample.high;
      rl = sample.low;
      break;
    }
  }
  rc.resize(rh.size());
  rv.assign(rh.size(), 1.0f);
  for (std::size_t i = 0; i < rh.size(); ++i) rc[i] = (rh[i] + rl[i]) * 0.5f;
  czsc_input riseIn{sizeof(riseIn), static_cast<int32_t>(rh.size()), rh.data(), rl.data(), rc.data(), rv.data()};
  void *hNoRec = czsc_build(&riseIn, &cfg, CZSC_OUTPUT_STROKE);
  REQUIRE(hNoRec != nullptr);
  CHECK(Read(czsc_level_recursive_signals, hNoRec, 0).empty());
  czsc_snapshot_free(hNoRec);

  void *hRise = czsc_build(&riseIn, &cfg, CZSC_OUTPUT_DEFAULT);
  REQUIRE(hRise != nullptr);
  auto rsignals = Read(czsc_level_recursive_signals, hRise, 0);
  REQUIRE(!rsignals.empty());
  for (const czsc_recursive_signal &rs : rsignals)
  {
    CHECK(rs.size == sizeof(czsc_recursive_signal));
    CHECK(rs.level >= 1 && rs.ordinal >= 0 && rs.index >= 0 && rs.index < riseIn.n);
    int absType = rs.type > 0 ? rs.type : -rs.type;
    CHECK(absType >= 1 && absType <= 3);
    CHECK(rs.quality == 1 || rs.quality == 2);
    CHECK(rs.divergence.size == sizeof(czsc_divergence));
    CHECK(rs.divergence.semantic == 0 || rs.divergence.semantic == (absType == 1 ? 1 : 2));
  }
  // 高层递归信号前缀因果性：前缀中已定型信号（confirmedAt >= 0）与全量逐值一致
  int verifiedFinal = 0;
  for (int k = 8000; k < riseIn.n; k += 4000)
  {
    czsc_input pIn = riseIn;
    pIn.n = k + 1;
    void *hp = czsc_build(&pIn, &cfg, CZSC_OUTPUT_STROKE | CZSC_OUTPUT_RECURSION);
    REQUIRE(hp != nullptr);
    auto preSig = Read(czsc_level_recursive_signals, hp, 0);
    for (const czsc_recursive_signal &x : preSig)
    {
      if (x.confirmedAt < 0) continue;
      CHECK(x.confirmedAt <= k);
      const czsc_recursive_signal *match = nullptr;
      for (const czsc_recursive_signal &y : rsignals)
      {
        if (y.level == x.level && y.index == x.index && y.type == x.type && y.confirmedAt == x.confirmedAt)
        {
          match = &y;
          break;
        }
      }
      REQUIRE(match != nullptr);
      CHECK(x.stop == match->stop && x.quality == match->quality && x.context == match->context &&
            x.divergence.holds == match->divergence.holds && x.divergence.curArea == match->divergence.curArea &&
            x.divergence.prevArea == match->divergence.prevArea);
      verifiedFinal++;
    }
    czsc_snapshot_free(hp);
  }
  CHECK(verifiedFinal > 0);
  czsc_snapshot_free(hRise);
}

// v23：有状态增量会话（push / preview / clear / projection）与全分域机器错误码
TEST(Api23SessionPushPreviewAndErrorCodes)
{
  czsc_config cfg{};
  REQUIRE(czsc_config_default(&cfg) == 0);
  CHECK(czsc_last_error_code() == CZSC_ERR_OK);

  // 1) 会话全生命周期：空会话 → 逐根推进 + 穿插多次盘中预览与清预览 → 与批量 czsc_build 逐字节一致
  void *sess = czsc_session_create(&cfg, CZSC_OUTPUT_ALL);
  REQUIRE(sess != nullptr);
  CHECK(czsc_last_error_code() == CZSC_ERR_OK);
  CHECK(czsc_session_bar_count(sess) == 0);
  CHECK(czsc_session_clear_preview(sess) == 0);
  void *emptySnap = czsc_session_snapshot(sess);
  REQUIRE(emptySnap != nullptr);
  CHECK(Read(czsc_level_bars, emptySnap, 0).empty());

  const int totalBars = 360;
  for (int i = 0; i < totalBars; ++i)
  {
    // 每隔若干根，对当前未闭合K线进行 3 次扰动预览，校验预览快照与批量等价且不污染闭合态
    if (i > 20 && i % 47 == 0)
    {
      float baseH = SSE_DAILY_HIGH[i], baseL = SSE_DAILY_LOW[i], baseC = SSE_DAILY_CLOSE[i], baseV = SSE_DAILY_VOLUME[i];
      float delta[3] = {0.0f, 300.0f, -250.0f};
      for (int p = 0; p < 3; ++p)
      {
        float ph = std::max(baseH + delta[p], baseL);
        float pl = std::min(baseL + delta[p], baseH);
        if (pl <= 0.0f) pl = 1.0f;
        if (ph < pl) ph = pl + 1.0f;
        float pc = (ph + pl) * 0.5f;
        REQUIRE(czsc_session_preview_open_bar(sess, ph, pl, pc, baseV) == 0);
        CHECK(czsc_session_bar_count(sess) == i + 1);
        void *pSnap = czsc_session_snapshot(sess);
        REQUIRE(pSnap != nullptr);

        std::vector<float> bh(SSE_DAILY_HIGH, SSE_DAILY_HIGH + i), bl(SSE_DAILY_LOW, SSE_DAILY_LOW + i),
            bc(SSE_DAILY_CLOSE, SSE_DAILY_CLOSE + i), bv(SSE_DAILY_VOLUME, SSE_DAILY_VOLUME + i);
        bh.push_back(ph); bl.push_back(pl); bc.push_back(pc); bv.push_back(baseV);
        czsc_input refIn{sizeof(refIn), i + 1, bh.data(), bl.data(), bc.data(), bv.data()};
        void *refSnap = czsc_build(&refIn, &cfg, CZSC_OUTPUT_ALL);
        REQUIRE(refSnap != nullptr);
        for (int level = 0; level < 2; ++level)
        {
          CHECK(Same(Read(czsc_level_pivots, pSnap, level), Read(czsc_level_pivots, refSnap, level)));
          CHECK(Same(Read(czsc_level_centers, pSnap, level), Read(czsc_level_centers, refSnap, level)));
          CHECK(Same(Read(czsc_level_signals, pSnap, level), Read(czsc_level_signals, refSnap, level)));
          CHECK(Same(Read(czsc_level_events, pSnap, level), Read(czsc_level_events, refSnap, level)));
          CHECK(Same(Read(czsc_level_bars, pSnap, level), Read(czsc_level_bars, refSnap, level)));
        }
        czsc_snapshot_free(refSnap);
      }
      REQUIRE(czsc_session_clear_preview(sess) == 0);
      CHECK(czsc_session_bar_count(sess) == i);
    }
    REQUIRE(czsc_session_push_closed_bar(sess, SSE_DAILY_HIGH[i], SSE_DAILY_LOW[i], SSE_DAILY_CLOSE[i], SSE_DAILY_VOLUME[i]) == 0);
    CHECK(czsc_session_bar_count(sess) == i + 1);
  }

  void *finalSnap = czsc_session_snapshot(sess);
  REQUIRE(finalSnap != nullptr);
  czsc_input batchIn{sizeof(batchIn), totalBars, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME};
  void *batchSnap = czsc_build(&batchIn, &cfg, CZSC_OUTPUT_ALL);
  REQUIRE(batchSnap != nullptr);
  for (int level = 0; level < 2; ++level)
  {
    CHECK(Same(Read(czsc_level_pivots, finalSnap, level), Read(czsc_level_pivots, batchSnap, level)));
    CHECK(Same(Read(czsc_level_centers, finalSnap, level), Read(czsc_level_centers, batchSnap, level)));
    CHECK(Same(Read(czsc_level_movements, finalSnap, level), Read(czsc_level_movements, batchSnap, level)));
    CHECK(Same(Read(czsc_level_breakouts, finalSnap, level), Read(czsc_level_breakouts, batchSnap, level)));
    CHECK(Same(Read(czsc_level_signals, finalSnap, level), Read(czsc_level_signals, batchSnap, level)));
    CHECK(Same(Read(czsc_level_events, finalSnap, level), Read(czsc_level_events, batchSnap, level)));
    CHECK(Same(Read(czsc_level_bars, finalSnap, level), Read(czsc_level_bars, batchSnap, level)));
  }
  int32_t sMb = 0, bMb = 0, sFx = 0, bFx = 0, sEv = 0, bEv = 0;
  const czsc_merged_bar *pSMb = czsc_debug_merged_bars(finalSnap, &sMb), *pBMb = czsc_debug_merged_bars(batchSnap, &bMb);
  const czsc_fractal *pSFx = czsc_debug_fractals(finalSnap, &sFx), *pBFx = czsc_debug_fractals(batchSnap, &bFx);
  const czsc_eigen_fx *pSEv = czsc_debug_eigen_fx(finalSnap, &sEv), *pBEv = czsc_debug_eigen_fx(batchSnap, &bEv);
  REQUIRE(sMb == bMb && sFx == bFx && sEv == bEv);
  if (sMb > 0) CHECK(std::memcmp(pSMb, pBMb, static_cast<std::size_t>(sMb) * sizeof(czsc_merged_bar)) == 0);
  if (sFx > 0) CHECK(std::memcmp(pSFx, pBFx, static_cast<std::size_t>(sFx) * sizeof(czsc_fractal)) == 0);
  if (sEv > 0) CHECK(std::memcmp(pSEv, pBEv, static_cast<std::size_t>(sEv) * sizeof(czsc_eigen_fx)) == 0);

  // 会话快照所有权保护：czsc_snapshot_free 拒绝释放并置 CZSC_ERR_INVALID_HANDLE，快照仍有效
  czsc_snapshot_free(finalSnap);
  CHECK(czsc_last_error_code() == CZSC_ERR_INVALID_HANDLE);
  CHECK(Read(czsc_level_bars, finalSnap, 0).size() == static_cast<std::size_t>(totalBars));

  // 在会话快照上切换投影后，再推新K线时投影保持生效
  czsc_projection proj{sizeof(proj), 2, 0};
  REQUIRE(czsc_set_projection(finalSnap, &proj) == 0);
  REQUIRE(czsc_session_push_closed_bar(sess, SSE_DAILY_HIGH[totalBars], SSE_DAILY_LOW[totalBars],
                                       SSE_DAILY_CLOSE[totalBars], SSE_DAILY_VOLUME[totalBars]) == 0);
  void *afterPushSnap = czsc_session_snapshot(sess);
  REQUIRE(afterPushSnap != nullptr);
  czsc_input batchIn2{sizeof(batchIn2), totalBars + 1, SSE_DAILY_HIGH, SSE_DAILY_LOW, SSE_DAILY_CLOSE, SSE_DAILY_VOLUME};
  void *batchSnap2 = czsc_build(&batchIn2, &cfg, CZSC_OUTPUT_ALL);
  REQUIRE(batchSnap2 != nullptr && czsc_set_projection(batchSnap2, &proj) == 0);
  CHECK(Same(Read(czsc_level_pivots, afterPushSnap, 1), Read(czsc_level_pivots, batchSnap2, 1)));
  CHECK(Same(Read(czsc_level_centers, afterPushSnap, 0), Read(czsc_level_centers, batchSnap2, 0)));
  czsc_snapshot_free(batchSnap2);

  // 2) 全分域机器可读错误码覆盖
  // CZSC_ERR_NULL_ARG
  CHECK(czsc_config_default(nullptr) != 0 && czsc_last_error_code() == CZSC_ERR_NULL_ARG);
  CHECK(czsc_projection_default(nullptr) != 0 && czsc_last_error_code() == CZSC_ERR_NULL_ARG);
  CHECK(czsc_build(nullptr, &cfg, CZSC_OUTPUT_DEFAULT) == nullptr && czsc_last_error_code() == CZSC_ERR_NULL_ARG);
  CHECK(czsc_level_virtual_tail(batchSnap, 0, nullptr) != 0 && czsc_last_error_code() == CZSC_ERR_NULL_ARG);

  // CZSC_ERR_INVALID_SIZE
  czsc_input smallIn = batchIn; smallIn.size = 4;
  CHECK(czsc_build(&smallIn, &cfg, CZSC_OUTPUT_DEFAULT) == nullptr && czsc_last_error_code() == CZSC_ERR_INVALID_SIZE);
  czsc_config smallCfg = cfg; smallCfg.size = 4;
  CHECK(czsc_config_validate(&smallCfg) != 0 && czsc_last_error_code() == CZSC_ERR_INVALID_SIZE);
  czsc_projection smallProj = proj; smallProj.size = 4;
  CHECK(czsc_set_projection(batchSnap, &smallProj) != 0 && czsc_last_error_code() == CZSC_ERR_INVALID_SIZE);

  // CZSC_ERR_INVALID_INPUT（push / preview 非法参数拒绝且不改变状态）
  int32_t countBeforeBad = czsc_session_bar_count(sess);
  float nanVal = std::numeric_limits<float>::quiet_NaN();
  CHECK(czsc_session_push_closed_bar(sess, nanVal, 10.0f, 10.0f, 1.0f) == -1 && czsc_last_error_code() == CZSC_ERR_INVALID_INPUT);
  CHECK(czsc_session_push_closed_bar(sess, 9.0f, 10.0f, 9.5f, 1.0f) == -1 && czsc_last_error_code() == CZSC_ERR_INVALID_INPUT);
  CHECK(czsc_session_push_closed_bar(sess, 10.0f, 9.0f, 11.0f, 1.0f) == -1 && czsc_last_error_code() == CZSC_ERR_INVALID_INPUT);
  CHECK(czsc_session_push_closed_bar(sess, 10.0f, 9.0f, 9.5f, -1.0f) == -1 && czsc_last_error_code() == CZSC_ERR_INVALID_INPUT);
  CHECK(czsc_session_preview_open_bar(sess, 9.0f, 10.0f, 9.5f, 1.0f) == -1 && czsc_last_error_code() == CZSC_ERR_INVALID_INPUT);
  CHECK(czsc_session_preview_open_bar(sess, 10.0f, 9.0f, 9.5f, -0.1f) == -1 && czsc_last_error_code() == CZSC_ERR_INVALID_INPUT);
  CHECK(czsc_session_bar_count(sess) == countBeforeBad);

  // CZSC_ERR_INVALID_CONFIG
  czsc_config badCfg = cfg; badCfg.strokeRule = 99;
  CHECK(czsc_config_validate(&badCfg) != 0 && czsc_last_error_code() == CZSC_ERR_INVALID_CONFIG);
  CHECK(czsc_session_create(&badCfg, CZSC_OUTPUT_DEFAULT) == nullptr && czsc_last_error_code() == CZSC_ERR_INVALID_CONFIG);
  CHECK(czsc_config_parse("unknown=1", &badCfg) != 0 && czsc_last_error_code() == CZSC_ERR_INVALID_CONFIG);

  // CZSC_ERR_INVALID_OUTPUTS
  CHECK(czsc_build(&batchIn, &cfg, 0) == nullptr && czsc_last_error_code() == CZSC_ERR_INVALID_OUTPUTS);
  CHECK(czsc_build(&batchIn, &cfg, 128u) == nullptr && czsc_last_error_code() == CZSC_ERR_INVALID_OUTPUTS);
  CHECK(czsc_session_create(&cfg, CZSC_OUTPUT_STROKE | CZSC_OUTPUT_NESTED) == nullptr &&
        czsc_last_error_code() == CZSC_ERR_INVALID_OUTPUTS);

  // CZSC_ERR_INVALID_PROJ
  czsc_projection badProj{sizeof(badProj), 99, 1};
  CHECK(czsc_set_projection(batchSnap, &badProj) != 0 && czsc_last_error_code() == CZSC_ERR_INVALID_PROJ);

  // CZSC_ERR_INVALID_HANDLE（互传 session/snapshot 句柄或空句柄）
  CHECK(czsc_session_bar_count(nullptr) == -1 && czsc_last_error_code() == CZSC_ERR_INVALID_HANDLE);
  CHECK(czsc_session_snapshot(batchSnap) == nullptr && czsc_last_error_code() == CZSC_ERR_INVALID_HANDLE);
  CHECK(czsc_level_pivots(sess, 0, nullptr) == nullptr && czsc_last_error_code() == CZSC_ERR_INVALID_HANDLE);

  // CZSC_ERR_INVALID_LEVEL 与 CZSC_ERR_UNREQUESTED
  int32_t dummy = 0;
  CHECK(czsc_level_pivots(batchSnap, 2, &dummy) == nullptr && czsc_last_error_code() == CZSC_ERR_INVALID_LEVEL);
  CHECK(czsc_level_pivots(batchSnap, -1, &dummy) == nullptr && czsc_last_error_code() == CZSC_ERR_INVALID_LEVEL);
  void *strokeOnly = czsc_build(&batchIn, &cfg, CZSC_OUTPUT_STROKE);
  REQUIRE(strokeOnly != nullptr);
  CHECK(czsc_level_pivots(strokeOnly, 1, &dummy) == nullptr && czsc_last_error_code() == CZSC_ERR_UNREQUESTED);
  CHECK(czsc_nested_rows(strokeOnly, &dummy) == nullptr && czsc_last_error_code() == CZSC_ERR_UNREQUESTED);
  CHECK(czsc_debug_merged_bars(strokeOnly, &dummy) == nullptr && czsc_last_error_code() == CZSC_ERR_UNREQUESTED);

  czsc_snapshot_free(strokeOnly);
  czsc_snapshot_free(batchSnap);
  czsc_session_free(sess);
  CHECK(czsc_last_error_code() == CZSC_ERR_OK);
  czsc_session_free(nullptr);
  CHECK(czsc_last_error_code() == CZSC_ERR_OK);
}
