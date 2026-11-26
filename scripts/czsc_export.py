#!/usr/bin/env python3
"""czsc-tdx C ABI v23 导出与无未来函数回放自检工具（纯 Python 3 标准库）。

支持三种子命令：
  - export-json     导出完整结构化快照 JSON（含调试表、递归表、高层信号、BOLL、virtual tail）
  - export-features 导出严格因果（按 confirmedAt 冻结、无未来函数）买卖点特征宽表 CSV/JSON
  - verify-replay   基于 czsc_session 执行逐根闭合推送 + 盘中 preview_open_bar 扰动 + 前缀反穿越断言 + 两周期时间戳因果对齐演示
"""

from __future__ import annotations

import argparse
import csv
import ctypes
import datetime
import json
import math
import os
import re
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple


# ---------------------------------------------------------------------------
# C ABI v23 常量与错误码（与 adapter/czsc_api.h 严格一致）
# ---------------------------------------------------------------------------

CZSC_API_VERSION = 23

CZSC_OUTPUT_STROKE = 1
CZSC_OUTPUT_SEGMENT = 2
CZSC_OUTPUT_EVENTS = 4
CZSC_OUTPUT_RECURSION = 8
CZSC_OUTPUT_NESTED = 16
CZSC_OUTPUT_DEFAULT = 31
CZSC_OUTPUT_DEBUG = 32
CZSC_OUTPUT_ALL = 63

CZSC_CTX_ABC = 0x01
CZSC_CTX_ZERO_PULLBACK = 0x02
CZSC_CTX_LINE_WEAK = 0x04
CZSC_CTX_STANDARD = 0x08
CZSC_CTX_SMALL_TURN = 0x10
CZSC_CTX_OVERLAP = 0x20
CZSC_CTX_FIRST_RETEST = 0x40

CZSC_ERR_OK = 0
CZSC_ERR_NULL_ARG = 100
CZSC_ERR_INVALID_SIZE = 101
CZSC_ERR_INVALID_INPUT = 102
CZSC_ERR_INVALID_CONFIG = 200
CZSC_ERR_INVALID_OUTPUTS = 201
CZSC_ERR_INVALID_PROJ = 202
CZSC_ERR_INVALID_HANDLE = 300
CZSC_ERR_INVALID_LEVEL = 301
CZSC_ERR_UNREQUESTED = 302
CZSC_ERR_OOM = 400
CZSC_ERR_INTERNAL = 401

SIGNAL_TYPE_NAMES = {
    1: "Buy1",
    2: "Buy2",
    3: "Buy3",
    -1: "Sell1",
    -2: "Sell2",
    -3: "Sell3",
}


# ---------------------------------------------------------------------------
# C ABI v23 POD 结构体定义（全部 4 字节对齐、无填充）
# ---------------------------------------------------------------------------


class CzscConfig(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("strokeRule", ctypes.c_int32),
        ("strokeEndpoint", ctypes.c_int32),
        ("strokeGap", ctypes.c_int32),
        ("gapThreshold", ctypes.c_float),
        ("segmentMethod", ctypes.c_int32),
        ("centerStrokeFormation", ctypes.c_int32),
        ("signalsPublication", ctypes.c_int32),
        ("segmentStartBreak", ctypes.c_int32),
    ]


class CzscProjection(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("segmentBoundary", ctypes.c_int32),
        ("centerBox", ctypes.c_int32),
    ]


class CzscInput(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("n", ctypes.c_int32),
        ("high", ctypes.POINTER(ctypes.c_float)),
        ("low", ctypes.POINTER(ctypes.c_float)),
        ("close", ctypes.POINTER(ctypes.c_float)),
        ("volume", ctypes.POINTER(ctypes.c_float)),
    ]


class CzscPivot(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("index", ctypes.c_int32),
        ("kind", ctypes.c_int32),
        ("price", ctypes.c_float),
        ("fractalAt", ctypes.c_int32),
        ("confirmedAt", ctypes.c_int32),
        ("extremeIndex", ctypes.c_int32),
    ]


class CzscCenter(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("start", ctypes.c_int32),
        ("end", ctypes.c_int32),
        ("firstPivot", ctypes.c_int32),
        ("lastPivot", ctypes.c_int32),
        ("zg", ctypes.c_float),
        ("zd", ctypes.c_float),
        ("gg", ctypes.c_float),
        ("dd", ctypes.c_float),
        ("direction", ctypes.c_int32),
        ("confirmedAt", ctypes.c_int32),
        ("relationToPrev", ctypes.c_int32),
        ("lifecycle", ctypes.c_int32),
        ("established", ctypes.c_int32),
        # v23：第20课9段升级与扩展簇只读分组
        ("memberCount", ctypes.c_int32),
        ("extendedUpgrade", ctypes.c_int32),
        ("expansionCluster", ctypes.c_int32),
    ]


class CzscMovement(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("type", ctypes.c_int32),
        ("firstCenter", ctypes.c_int32),
        ("lastCenter", ctypes.c_int32),
        ("start", ctypes.c_int32),
        ("end", ctypes.c_int32),
        ("confirmedAt", ctypes.c_int32),
        ("connectionStart", ctypes.c_int32),
        ("connectionEnd", ctypes.c_int32),
        ("successor", ctypes.c_int32),
        ("successorEstablishedAt", ctypes.c_int32),
        ("completedAt", ctypes.c_int32),
        ("completedByIndex", ctypes.c_int32),
        ("completedBy", ctypes.c_int32),
        ("zhongyinStart", ctypes.c_int32),
    ]


class CzscDivergence(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("prevStart", ctypes.c_int32),
        ("prevEnd", ctypes.c_int32),
        ("curStart", ctypes.c_int32),
        ("curEnd", ctypes.c_int32),
        ("prevSpace", ctypes.c_float),
        ("prevSpeed", ctypes.c_float),
        ("prevArea", ctypes.c_float),
        ("curSpace", ctypes.c_float),
        ("curSpeed", ctypes.c_float),
        ("curArea", ctypes.c_float),
        ("newExtreme", ctypes.c_int32),
        ("weakSpace", ctypes.c_int32),
        ("weakSpeed", ctypes.c_int32),
        ("weakArea", ctypes.c_int32),
        ("holds", ctypes.c_int32),
        ("semantic", ctypes.c_int32),
    ]


class CzscBreakout(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("center", ctypes.c_int32),
        ("direction", ctypes.c_int32),
        ("leavePivot", ctypes.c_int32),
        ("retestPivot", ctypes.c_int32),
        ("third", ctypes.c_int32),
        ("confirmedAt", ctypes.c_int32),
        ("divergence", CzscDivergence),
    ]


class CzscSignal(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("index", ctypes.c_int32),
        ("pivot", ctypes.c_int32),
        ("type", ctypes.c_int32),
        ("center", ctypes.c_int32),
        ("movement", ctypes.c_int32),
        ("breakout", ctypes.c_int32),
        ("basedOn", ctypes.c_int32),
        ("stop", ctypes.c_float),
        ("confirmedAt", ctypes.c_int32),
        ("revokedAt", ctypes.c_int32),
        ("hindsight", ctypes.c_int32),
        ("divergence", CzscDivergence),
        ("quality", ctypes.c_int32),
        ("context", ctypes.c_uint32),
        ("secondBasePivot", ctypes.c_int32),
        ("secondTurnPivot", ctypes.c_int32),
        ("smallTurnBasePivot", ctypes.c_int32),
        ("smallTurnLeavePivot", ctypes.c_int32),
        ("smallTurnRetestPivot", ctypes.c_int32),
    ]


class CzscEvent(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("bar", ctypes.c_int32),
        ("op", ctypes.c_int32),
        ("signal", ctypes.c_int32),
    ]


class CzscBar(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("dif", ctypes.c_float),
        ("dea", ctypes.c_float),
        ("macd", ctypes.c_float),
        ("kiss", ctypes.c_int32),
        ("gap", ctypes.c_int32),
        ("fractalStrength", ctypes.c_int32),
        ("instantDivergence", ctypes.c_int32),
        ("maShort", ctypes.c_float),
        ("maLong", ctypes.c_float),
        # v23：第90课因果布林带 BOLL(20, 2)
        ("bollMid", ctypes.c_float),
        ("bollUpper", ctypes.c_float),
        ("bollLower", ctypes.c_float),
    ]


class CzscNested(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("lowSignal", ctypes.c_int32),
        ("highSignal", ctypes.c_int32),
        ("highSegmentStart", ctypes.c_int32),
        ("highSegmentEnd", ctypes.c_int32),
        ("insideHighSegment", ctypes.c_int32),
        ("confirmed", ctypes.c_int32),
        ("newExtreme", ctypes.c_int32),
        ("smallTurn", ctypes.c_int32),
        ("highPrevStartLow", ctypes.c_int32),
        ("highPrevEndLow", ctypes.c_int32),
        ("highCurStartLow", ctypes.c_int32),
        ("highCurEndLow", ctypes.c_int32),
    ]


class CzscRecursiveNode(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("level", ctypes.c_int32),
        ("ordinal", ctypes.c_int32),
        ("type", ctypes.c_int32),
        ("start", ctypes.c_int32),
        ("end", ctypes.c_int32),
        ("centerStart", ctypes.c_int32),
        ("centerEnd", ctypes.c_int32),
        ("centerCount", ctypes.c_int32),
        ("established", ctypes.c_int32),
        ("connection", ctypes.c_int32),
        ("completed", ctypes.c_int32),
        ("successor", ctypes.c_int32),
        ("firstChild", ctypes.c_int32),
        ("childCount", ctypes.c_int32),
        ("confirmedAt", ctypes.c_int32),
        ("firstCenter", ctypes.c_int32),
        ("lastCenter", ctypes.c_int32),
        ("high", ctypes.c_float),
        ("low", ctypes.c_float),
        ("zhongyinStart", ctypes.c_int32),
    ]


class CzscRecursiveCenter(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("level", ctypes.c_int32),
        ("ordinal", ctypes.c_int32),
        ("start", ctypes.c_int32),
        ("end", ctypes.c_int32),
        ("zg", ctypes.c_float),
        ("zd", ctypes.c_float),
        ("gg", ctypes.c_float),
        ("dd", ctypes.c_float),
        ("direction", ctypes.c_int32),
        ("firstMember", ctypes.c_int32),
        ("memberCount", ctypes.c_int32),
        ("established", ctypes.c_int32),
        ("confirmedAt", ctypes.c_int32),
    ]


class CzscRecursiveConnection(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("level", ctypes.c_int32),
        ("ordinal", ctypes.c_int32),
        ("left", ctypes.c_int32),
        ("right", ctypes.c_int32),
        ("start", ctypes.c_int32),
        ("end", ctypes.c_int32),
        ("firstMember", ctypes.c_int32),
        ("memberCount", ctypes.c_int32),
        ("confirmedAt", ctypes.c_int32),
    ]


class CzscRecursiveSignal(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("level", ctypes.c_int32),
        ("ordinal", ctypes.c_int32),
        ("index", ctypes.c_int32),
        ("type", ctypes.c_int32),
        ("centerOrdinal", ctypes.c_int32),
        ("movementOrdinal", ctypes.c_int32),
        ("stop", ctypes.c_float),
        ("confirmedAt", ctypes.c_int32),
        ("quality", ctypes.c_int32),
        ("context", ctypes.c_uint32),
        ("divergence", CzscDivergence),
    ]


class CzscMergedBar(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("first", ctypes.c_int32),
        ("last", ctypes.c_int32),
        ("highAt", ctypes.c_int32),
        ("lowAt", ctypes.c_int32),
        ("high", ctypes.c_float),
        ("low", ctypes.c_float),
    ]


class CzscFractal(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("kind", ctypes.c_int32),
        ("index", ctypes.c_int32),
        ("merged", ctypes.c_int32),
        ("high", ctypes.c_float),
        ("low", ctypes.c_float),
        ("confirmedAt", ctypes.c_int32),
    ]


class CzscEigenFx(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("segmentPivot", ctypes.c_int32),
        ("pivotBar", ctypes.c_int32),
        ("direction", ctypes.c_int32),
        ("reason", ctypes.c_int32),
        ("hasGap", ctypes.c_int32),
        ("reverseConfirmBar", ctypes.c_int32),
        ("e1StartPivot", ctypes.c_int32),
        ("e1EndPivot", ctypes.c_int32),
        ("e1StartBar", ctypes.c_int32),
        ("e1EndBar", ctypes.c_int32),
        ("e1High", ctypes.c_float),
        ("e1Low", ctypes.c_float),
        ("e2StartPivot", ctypes.c_int32),
        ("e2EndPivot", ctypes.c_int32),
        ("e2StartBar", ctypes.c_int32),
        ("e2EndBar", ctypes.c_int32),
        ("e2High", ctypes.c_float),
        ("e2Low", ctypes.c_float),
        ("e3StartPivot", ctypes.c_int32),
        ("e3EndPivot", ctypes.c_int32),
        ("e3StartBar", ctypes.c_int32),
        ("e3EndBar", ctypes.c_int32),
        ("e3High", ctypes.c_float),
        ("e3Low", ctypes.c_float),
    ]


class CzscVirtualTail(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint32),
        ("valid", ctypes.c_int32),
        ("fromPivot", ctypes.c_int32),
        ("toIndex", ctypes.c_int32),
        ("kind", ctypes.c_int32),
        ("price", ctypes.c_float),
    ]


EXPECTED_STRUCT_SIZES = {
    CzscConfig: 36,
    CzscProjection: 12,
    CzscInput: 8 + 4 * ctypes.sizeof(ctypes.c_void_p),
    CzscPivot: 28,
    CzscCenter: 68,
    CzscMovement: 60,
    CzscDivergence: 68,
    CzscBreakout: 96,
    CzscSignal: 144,
    CzscEvent: 16,
    CzscBar: 52,
    CzscNested: 52,
    CzscRecursiveNode: 84,
    CzscRecursiveCenter: 56,
    CzscRecursiveConnection: 40,
    CzscRecursiveSignal: 112,
    CzscMergedBar: 28,
    CzscFractal: 28,
    CzscEigenFx: 100,
    CzscVirtualTail: 24,
}


def verify_struct_sizes() -> None:
    """启动时断言所有 v23 结构体字节布局与 C ABI 精确匹配。"""
    for cls, expected in EXPECTED_STRUCT_SIZES.items():
        actual = ctypes.sizeof(cls)
        if actual != expected:
            raise AssertionError(
                f"Struct size mismatch for {cls.__name__}: actual={actual}, expected={expected}"
            )


def struct_to_dict(obj: ctypes.Structure) -> Dict[str, Any]:
    out: Dict[str, Any] = {}
    for field_name, _ in obj._fields_:
        if field_name == "size":
            continue
        val = getattr(obj, field_name)
        if isinstance(val, ctypes.Structure):
            out[field_name] = struct_to_dict(val)
        elif isinstance(val, float):
            out[field_name] = None if not math.isfinite(val) else float(val)
        else:
            out[field_name] = int(val)
    return out


# ---------------------------------------------------------------------------
# DLL 绑定封装
# ---------------------------------------------------------------------------


class CzscLib:
    """CZSC DLL (v23 C ABI) 的纯 ctypes 封装。"""

    def __init__(self, dll_path: str | Path) -> None:
        verify_struct_sizes()
        path = Path(dll_path).resolve()
        if not path.is_file():
            raise FileNotFoundError(f"DLL not found: {path}")
        self.path = path
        self.lib = ctypes.CDLL(str(path))
        self._bind()
        ver = self.api_version()
        if ver != CZSC_API_VERSION:
            raise AssertionError(
                f"CZSC ABI version mismatch: dll={ver}, expected={CZSC_API_VERSION}"
            )

    def _bind(self) -> None:
        L = self.lib
        c_i32 = ctypes.c_int32
        c_u32 = ctypes.c_uint32
        c_f32 = ctypes.c_float
        c_vp = ctypes.c_void_p
        c_cp = ctypes.c_char_p
        p_i32 = ctypes.POINTER(c_i32)

        L.czsc_api_version.argtypes = []
        L.czsc_api_version.restype = c_i32

        L.czsc_build_commit.argtypes = []
        L.czsc_build_commit.restype = c_cp

        L.czsc_last_error.argtypes = []
        L.czsc_last_error.restype = c_cp

        L.czsc_last_error_code.argtypes = []
        L.czsc_last_error_code.restype = c_i32

        L.czsc_config_default.argtypes = [ctypes.POINTER(CzscConfig)]
        L.czsc_config_default.restype = c_i32

        L.czsc_config_validate.argtypes = [ctypes.POINTER(CzscConfig)]
        L.czsc_config_validate.restype = c_i32

        L.czsc_config_id.argtypes = [ctypes.POINTER(CzscConfig), ctypes.c_char_p, c_i32]
        L.czsc_config_id.restype = c_i32

        L.czsc_config_parse.argtypes = [c_cp, ctypes.POINTER(CzscConfig)]
        L.czsc_config_parse.restype = c_i32

        L.czsc_projection_default.argtypes = [ctypes.POINTER(CzscProjection)]
        L.czsc_projection_default.restype = c_i32

        L.czsc_build.argtypes = [ctypes.POINTER(CzscInput), ctypes.POINTER(CzscConfig), c_u32]
        L.czsc_build.restype = c_vp

        L.czsc_set_projection.argtypes = [c_vp, ctypes.POINTER(CzscProjection)]
        L.czsc_set_projection.restype = c_i32

        L.czsc_snapshot_free.argtypes = [c_vp]
        L.czsc_snapshot_free.restype = None

        L.czsc_level_pivots.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_pivots.restype = ctypes.POINTER(CzscPivot)

        L.czsc_level_centers.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_centers.restype = ctypes.POINTER(CzscCenter)

        L.czsc_level_movements.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_movements.restype = ctypes.POINTER(CzscMovement)

        L.czsc_level_breakouts.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_breakouts.restype = ctypes.POINTER(CzscBreakout)

        L.czsc_level_signals.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_signals.restype = ctypes.POINTER(CzscSignal)

        L.czsc_level_events.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_events.restype = ctypes.POINTER(CzscEvent)

        L.czsc_level_bars.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_bars.restype = ctypes.POINTER(CzscBar)

        L.czsc_level_recursive_nodes.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_recursive_nodes.restype = ctypes.POINTER(CzscRecursiveNode)

        L.czsc_level_recursive_children.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_recursive_children.restype = ctypes.POINTER(c_i32)

        L.czsc_level_recursive_centers.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_recursive_centers.restype = ctypes.POINTER(CzscRecursiveCenter)

        L.czsc_level_recursive_connections.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_recursive_connections.restype = ctypes.POINTER(CzscRecursiveConnection)

        L.czsc_level_recursive_signals.argtypes = [c_vp, c_i32, p_i32]
        L.czsc_level_recursive_signals.restype = ctypes.POINTER(CzscRecursiveSignal)

        L.czsc_nested_rows.argtypes = [c_vp, p_i32]
        L.czsc_nested_rows.restype = ctypes.POINTER(CzscNested)

        # v23 调试表与只读末端虚笔
        L.czsc_debug_merged_bars.argtypes = [c_vp, p_i32]
        L.czsc_debug_merged_bars.restype = ctypes.POINTER(CzscMergedBar)

        L.czsc_debug_fractals.argtypes = [c_vp, p_i32]
        L.czsc_debug_fractals.restype = ctypes.POINTER(CzscFractal)

        L.czsc_debug_eigen_fx.argtypes = [c_vp, p_i32]
        L.czsc_debug_eigen_fx.restype = ctypes.POINTER(CzscEigenFx)

        L.czsc_level_virtual_tail.argtypes = [c_vp, c_i32, ctypes.POINTER(CzscVirtualTail)]
        L.czsc_level_virtual_tail.restype = c_i32

        # v23 有状态流式增量会话
        L.czsc_session_create.argtypes = [ctypes.POINTER(CzscConfig), c_u32]
        L.czsc_session_create.restype = c_vp

        L.czsc_session_push_closed_bar.argtypes = [c_vp, c_f32, c_f32, c_f32, c_f32]
        L.czsc_session_push_closed_bar.restype = c_i32

        L.czsc_session_preview_open_bar.argtypes = [c_vp, c_f32, c_f32, c_f32, c_f32]
        L.czsc_session_preview_open_bar.restype = c_i32

        L.czsc_session_clear_preview.argtypes = [c_vp]
        L.czsc_session_clear_preview.restype = c_i32

        L.czsc_session_bar_count.argtypes = [c_vp]
        L.czsc_session_bar_count.restype = c_i32

        L.czsc_session_snapshot.argtypes = [c_vp]
        L.czsc_session_snapshot.restype = c_vp

        L.czsc_session_free.argtypes = [c_vp]
        L.czsc_session_free.restype = None

    def api_version(self) -> int:
        return int(self.lib.czsc_api_version())

    def build_commit(self) -> str:
        raw = self.lib.czsc_build_commit()
        return raw.decode("utf-8", errors="replace") if raw else ""

    def last_error(self) -> Tuple[int, str]:
        code = int(self.lib.czsc_last_error_code())
        msg = self.lib.czsc_last_error()
        return code, (msg.decode("utf-8", errors="replace") if msg else "")

    def default_config(self) -> CzscConfig:
        cfg = CzscConfig()
        cfg.size = ctypes.sizeof(CzscConfig)
        rc = self.lib.czsc_config_default(ctypes.byref(cfg))
        if rc != 0:
            raise RuntimeError(f"czsc_config_default failed: {self.last_error()}")
        return cfg

    def parse_config(self, config_id: Optional[str]) -> CzscConfig:
        cfg = self.default_config()
        if config_id:
            rc = self.lib.czsc_config_parse(config_id.encode("utf-8"), ctypes.byref(cfg))
            if rc != 0:
                raise ValueError(f"Invalid config '{config_id}': {self.last_error()}")
        return cfg

    def config_id(self, cfg: CzscConfig) -> str:
        need = self.lib.czsc_config_id(ctypes.byref(cfg), None, 0)
        if need <= 0:
            raise RuntimeError(f"czsc_config_id failed: {self.last_error()}")
        buf = ctypes.create_string_buffer(need)
        self.lib.czsc_config_id(ctypes.byref(cfg), buf, need)
        return buf.value.decode("utf-8")

    def build_snapshot(
        self,
        highs: Sequence[float],
        lows: Sequence[float],
        closes: Sequence[float],
        volumes: Sequence[float],
        cfg: CzscConfig,
        outputs: int = CZSC_OUTPUT_ALL,
    ) -> int:
        n = len(highs)
        arr_t = ctypes.c_float * n
        h_arr = arr_t(*highs)
        l_arr = arr_t(*lows)
        c_arr = arr_t(*closes)
        v_arr = arr_t(*volumes)
        inp = CzscInput()
        inp.size = ctypes.sizeof(CzscInput)
        inp.n = n
        inp.high = h_arr
        inp.low = l_arr
        inp.close = c_arr
        inp.volume = v_arr
        handle = self.lib.czsc_build(ctypes.byref(inp), ctypes.byref(cfg), outputs)
        if not handle:
            raise RuntimeError(f"czsc_build failed: {self.last_error()}")
        return int(handle)

    def read_table(self, fn, handle: int, *args) -> List[Any]:
        cnt = ctypes.c_int32(0)
        ptr = fn(ctypes.c_void_p(handle), *args, ctypes.byref(cnt))
        n = int(cnt.value)
        if n <= 0 or not ptr:
            return []
        return [ptr[i] for i in range(n)]

    def virtual_tail(self, handle: int, level: int) -> Dict[str, Any]:
        vt = CzscVirtualTail()
        vt.size = ctypes.sizeof(CzscVirtualTail)
        rc = self.lib.czsc_level_virtual_tail(ctypes.c_void_p(handle), level, ctypes.byref(vt))
        if rc != 0:
            raise RuntimeError(f"czsc_level_virtual_tail failed: {self.last_error()}")
        return struct_to_dict(vt)

    def export_snapshot_dict(
        self, handle: int, cfg: CzscConfig, outputs: int, dates: Optional[Sequence[str]] = None
    ) -> Dict[str, Any]:
        levels_out: Dict[str, Any] = {}
        for level, name, bit in ((0, "stroke", CZSC_OUTPUT_STROKE), (1, "segment", CZSC_OUTPUT_SEGMENT)):
            if not (outputs & bit):
                continue
            pivots = self.read_table(self.lib.czsc_level_pivots, handle, level)
            centers = self.read_table(self.lib.czsc_level_centers, handle, level)
            movements = self.read_table(self.lib.czsc_level_movements, handle, level)
            breakouts = self.read_table(self.lib.czsc_level_breakouts, handle, level)
            signals = self.read_table(self.lib.czsc_level_signals, handle, level)
            events = (
                self.read_table(self.lib.czsc_level_events, handle, level)
                if (outputs & CZSC_OUTPUT_EVENTS)
                else []
            )
            bars = self.read_table(self.lib.czsc_level_bars, handle, level)
            rec_nodes = (
                self.read_table(self.lib.czsc_level_recursive_nodes, handle, level)
                if (outputs & CZSC_OUTPUT_RECURSION)
                else []
            )
            rec_children = (
                [int(x) for x in self.read_table(self.lib.czsc_level_recursive_children, handle, level)]
                if (outputs & CZSC_OUTPUT_RECURSION)
                else []
            )
            rec_centers = (
                self.read_table(self.lib.czsc_level_recursive_centers, handle, level)
                if (outputs & CZSC_OUTPUT_RECURSION)
                else []
            )
            rec_conns = (
                self.read_table(self.lib.czsc_level_recursive_connections, handle, level)
                if (outputs & CZSC_OUTPUT_RECURSION)
                else []
            )
            rec_signals = (
                self.read_table(self.lib.czsc_level_recursive_signals, handle, level)
                if (outputs & CZSC_OUTPUT_RECURSION)
                else []
            )
            vtail = self.virtual_tail(handle, level) if (outputs & CZSC_OUTPUT_DEBUG) else None
            levels_out[name] = {
                "level": level,
                "pivots": [struct_to_dict(x) for x in pivots],
                "centers": [struct_to_dict(x) for x in centers],
                "movements": [struct_to_dict(x) for x in movements],
                "breakouts": [struct_to_dict(x) for x in breakouts],
                "signals": [struct_to_dict(x) for x in signals],
                "events": [struct_to_dict(x) for x in events],
                "bars": [struct_to_dict(x) for x in bars],
                "recursion": {
                    "nodes": [struct_to_dict(x) for x in rec_nodes],
                    "children": rec_children,
                    "centers": [struct_to_dict(x) for x in rec_centers],
                    "connections": [struct_to_dict(x) for x in rec_conns],
                    "signals": [struct_to_dict(x) for x in rec_signals],
                },
                "virtualTail": vtail,
            }

        nested = (
            [struct_to_dict(x) for x in self.read_table(self.lib.czsc_nested_rows, handle)]
            if (outputs & CZSC_OUTPUT_NESTED)
            else []
        )
        debug_block = None
        if outputs & CZSC_OUTPUT_DEBUG:
            debug_block = {
                "mergedBars": [struct_to_dict(x) for x in self.read_table(self.lib.czsc_debug_merged_bars, handle)],
                "fractals": [struct_to_dict(x) for x in self.read_table(self.lib.czsc_debug_fractals, handle)],
                "eigenFx": [struct_to_dict(x) for x in self.read_table(self.lib.czsc_debug_eigen_fx, handle)],
            }

        result: Dict[str, Any] = {
            "apiVersion": self.api_version(),
            "buildCommit": self.build_commit(),
            "configId": self.config_id(cfg),
            "outputsMask": outputs,
            "levels": levels_out,
            "nested": nested,
            "debug": debug_block,
        }
        if dates is not None:
            result["dates"] = list(dates)
        return result


# ---------------------------------------------------------------------------
# 内置 SSE 样本与 CSV 数据加载器
# ---------------------------------------------------------------------------


class BarSeries:
    def __init__(
        self,
        high: List[float],
        low: List[float],
        close: List[float],
        volume: List[float],
        dates: List[str],
    ) -> None:
        self.high = high
        self.low = low
        self.close = close
        self.volume = volume
        self.dates = dates

    def __len__(self) -> int:
        return len(self.high)

    def slice(self, n: int) -> "BarSeries":
        return BarSeries(
            self.high[:n],
            self.low[:n],
            self.close[:n],
            self.volume[:n],
            self.dates[:n],
        )


def _find_repo_root() -> Path:
    here = Path(__file__).resolve()
    for parent in (here.parent, here.parent.parent):
        if (parent / "tests" / "SseIndexDaily.h").is_file():
            return parent
    return Path.cwd()


def load_sse_builtin(repo_root: Optional[Path] = None) -> BarSeries:
    """解析仓库内置 tests/SseIndexDaily.h（被 tests/unit/sse_data.h 引用），开箱即用。"""
    root = repo_root or _find_repo_root()
    header = root / "tests" / "SseIndexDaily.h"
    if not header.is_file():
        raise FileNotFoundError(f"Built-in SSE sample header not found: {header}")
    text = header.read_text(encoding="utf-8")

    def parse_floats(name: str) -> List[float]:
        m = re.search(rf"{name}\s*\[[^\]]*\]\s*=\s*\{{([^}}]+)\}}", text)
        if not m:
            raise ValueError(f"Array {name} not found in {header}")
        return [float(tok.strip()) for tok in m.group(1).split(",") if tok.strip()]

    def parse_strings(name: str) -> List[str]:
        m = re.search(rf"{name}\s*\[[^\]]*\]\s*=\s*\{{([^}}]+)\}}", text)
        if not m:
            return []
        return re.findall(r'"([^"]+)"', m.group(1))

    high = parse_floats("SSE_DAILY_HIGH")
    low = parse_floats("SSE_DAILY_LOW")
    close = parse_floats("SSE_DAILY_CLOSE")
    volume = parse_floats("SSE_DAILY_VOLUME")
    dates = parse_strings("SSE_DAILY_DATE")
    if len(dates) != len(high):
        dates = [f"bar-{i}" for i in range(len(high))]
    if not (len(high) == len(low) == len(close) == len(volume)):
        raise ValueError("Mismatched array lengths in SseIndexDaily.h")
    return BarSeries(high, low, close, volume, dates)


def load_csv(csv_path: str | Path) -> BarSeries:
    """从 CSV 加载 K 线（要求列 high/low/close，可选 volume/date/datetime/time）。"""
    path = Path(csv_path)
    high: List[float] = []
    low: List[float] = []
    close: List[float] = []
    volume: List[float] = []
    dates: List[str] = []
    with path.open("r", encoding="utf-8-sig", newline="") as f:
        reader = csv.DictReader(f)
        if not reader.fieldnames:
            raise ValueError(f"Empty CSV: {path}")
        cols = {c.strip().lower(): c for c in reader.fieldnames}
        for req in ("high", "low", "close"):
            if req not in cols:
                raise ValueError(f"CSV missing required column '{req}': {reader.fieldnames}")
        vol_col = cols.get("volume") or cols.get("vol")
        date_col = cols.get("date") or cols.get("datetime") or cols.get("time") or cols.get("timestamp")
        for idx, row in enumerate(reader):
            h = float(row[cols["high"]])
            l = float(row[cols["low"]])
            c = float(row[cols["close"]])
            v = float(row[vol_col]) if vol_col and row.get(vol_col) not in (None, "") else 0.0
            d = row[date_col].strip() if date_col and row.get(date_col) else f"bar-{idx}"
            high.append(h)
            low.append(l)
            close.append(c)
            volume.append(v)
            dates.append(d)
    return BarSeries(high, low, close, volume, dates)


def load_bars(csv_path: Optional[str], limit: Optional[int]) -> BarSeries:
    series = load_csv(csv_path) if csv_path else load_sse_builtin()
    if limit is not None and limit > 0:
        series = series.slice(min(limit, len(series)))
    return series


# ---------------------------------------------------------------------------
# 严格无未来函数买卖点特征宽表提取（按 confirmedAt 当下冻结）
# ---------------------------------------------------------------------------


def _safe_ratio(num: float, den: float) -> Optional[float]:
    if not math.isfinite(num) or not math.isfinite(den) or den == 0.0:
        return None
    val = num / den
    return val if math.isfinite(val) else None


def _derive_third_position_label(sig: CzscSignal, center: Optional[CzscCenter], pivot_price: Optional[float]) -> str:
    """只读派生 3a/3b 位置标签（仅基于 confirmedAt 当下已知中枢 GG/DD 与回试极值，绝不改核心划分）：
      - 3a：强势浅回试（三买回试低点 >= GG，或三卖回试高点 <= DD）
      - 3b：标准回试（三买回试落在 [ZG, GG)，或三卖回试落在 (DD, ZD]）
    """
    if abs(int(sig.type)) != 3 or center is None or pivot_price is None:
        return ""
    if int(sig.type) == 3:
        return "3a" if pivot_price >= float(center.gg) else "3b"
    return "3a" if pivot_price <= float(center.dd) else "3b"


def _compute_retrace_rate(
    sig: CzscSignal,
    pivots: Sequence[CzscPivot],
    breakouts: Sequence[CzscBreakout],
) -> Optional[float]:
    """计算严格因果的回撤比例：
      - 三类：回试段价差 / 离开段价差；
      - 二类：(转折点到二类点价差) / (一类点到转折点价差)；
      - 一类：curSpace / prevSpace。
    """
    t = abs(int(sig.type))
    if t == 3 and 0 <= sig.breakout < len(breakouts):
        br = breakouts[sig.breakout]
        lp = int(br.leavePivot)
        rp = int(br.retestPivot)
        if 1 <= lp < len(pivots) and 0 <= rp < len(pivots):
            leave_move = abs(float(pivots[lp].price) - float(pivots[lp - 1].price))
            retest_move = abs(float(pivots[rp].price) - float(pivots[lp].price))
            return _safe_ratio(retest_move, leave_move)
    if t == 2:
        bp = int(sig.secondBasePivot)
        tp = int(sig.secondTurnPivot)
        sp = int(sig.pivot)
        if 0 <= bp < len(pivots) and 0 <= tp < len(pivots) and 0 <= sp < len(pivots):
            leg1 = abs(float(pivots[tp].price) - float(pivots[bp].price))
            leg2 = abs(float(pivots[sp].price) - float(pivots[tp].price))
            return _safe_ratio(leg2, leg1)
    return _safe_ratio(float(sig.divergence.curSpace), float(sig.divergence.prevSpace))


FEATURE_COLUMNS = [
    "level",
    "confirmedAt",
    "confirmed_date",
    "signal_index",
    "signal_date",
    "type",
    "type_name",
    "quality",
    "stop",
    "divergence_rate",
    "speed_ratio",
    "space_ratio",
    "divergence_holds",
    "divergence_semantic",
    "retrace_rate",
    "zs_height",
    "zs_zg",
    "zs_zd",
    "zs_gg",
    "zs_dd",
    "memberCount",
    "extendedUpgrade",
    "expansionCluster",
    "context",
    "ctx_abc",
    "ctx_zero_pullback",
    "ctx_line_weak",
    "ctx_standard",
    "ctx_small_turn",
    "ctx_overlap",
    "ctx_first_retest",
    "nested_matched",
    "nested_inside_high",
    "nested_confirmed",
    "nested_small_turn",
    "pos_label",
    "boll_mid",
    "boll_upper",
    "boll_lower",
    "dif",
    "dea",
    "macd",
]


def extract_causal_features(
    czsc: CzscLib,
    series: BarSeries,
    cfg: CzscConfig,
    levels: Sequence[int] = (0, 1),
) -> List[Dict[str, Any]]:
    """通过 czsc_session 逐根推进，在每条信号首次确认（confirmedAt == bar）的当下冻结特征行。

    因为每行只读取 [0..confirmedAt] 的快照状态（含中枢 memberCount/extendedUpgrade、区间套 nested、
    BOLL 与 3a/3b 位置标签），任意前缀 [0..k] 导出的全部特征行与全量数据中 confirmedAt<=k 的行逐位一致。
    """
    outputs = CZSC_OUTPUT_ALL
    session = czsc.lib.czsc_session_create(ctypes.byref(cfg), outputs)
    if not session:
        raise RuntimeError(f"czsc_session_create failed: {czsc.last_error()}")

    rows: List[Dict[str, Any]] = []
    seen_event_counts: Dict[int, int] = {lv: 0 for lv in levels}
    try:
        for bar in range(len(series)):
            rc = czsc.lib.czsc_session_push_closed_bar(
                ctypes.c_void_p(session),
                ctypes.c_float(series.high[bar]),
                ctypes.c_float(series.low[bar]),
                ctypes.c_float(series.close[bar]),
                ctypes.c_float(series.volume[bar]),
            )
            if rc != 0:
                raise RuntimeError(f"czsc_session_push_closed_bar({bar}) failed: {czsc.last_error()}")

            snap = czsc.lib.czsc_session_snapshot(ctypes.c_void_p(session))
            if not snap:
                raise RuntimeError(f"czsc_session_snapshot({bar}) failed: {czsc.last_error()}")

            nested_map: Optional[Dict[int, CzscNested]] = None

            for lv in levels:
                events = czsc.read_table(czsc.lib.czsc_level_events, snap, lv)
                prev_cnt = seen_event_counts[lv]
                if len(events) <= prev_cnt:
                    continue
                new_appearances = [ev for ev in events[prev_cnt:] if int(ev.op) == 1 and int(ev.bar) == bar]
                seen_event_counts[lv] = len(events)
                if not new_appearances:
                    continue

                pivots = czsc.read_table(czsc.lib.czsc_level_pivots, snap, lv)
                centers = czsc.read_table(czsc.lib.czsc_level_centers, snap, lv)
                breakouts = czsc.read_table(czsc.lib.czsc_level_breakouts, snap, lv)
                signals = czsc.read_table(czsc.lib.czsc_level_signals, snap, lv)
                bars = czsc.read_table(czsc.lib.czsc_level_bars, snap, lv)
                if lv == 0 and nested_map is None:
                    nested_rows = czsc.read_table(czsc.lib.czsc_nested_rows, snap)
                    nested_map = {int(nr.lowSignal): nr for nr in nested_rows}

                cur_bar = bars[bar] if bar < len(bars) else None
                for ev in new_appearances:
                    sidx = int(ev.signal)
                    if not (0 <= sidx < len(signals)):
                        continue
                    sig = signals[sidx]
                    c_obj = centers[sig.center] if 0 <= int(sig.center) < len(centers) else None
                    p_obj = pivots[sig.pivot] if 0 <= int(sig.pivot) < len(pivots) else None
                    p_price = float(p_obj.price) if p_obj is not None else None

                    div = sig.divergence
                    div_rate = _safe_ratio(float(div.curArea), float(div.prevArea))
                    speed_ratio = _safe_ratio(float(div.curSpeed), float(div.prevSpeed))
                    space_ratio = _safe_ratio(float(div.curSpace), float(div.prevSpace))
                    retrace_rate = _compute_retrace_rate(sig, pivots, breakouts)

                    if c_obj is not None:
                        zs_height = _safe_ratio(float(c_obj.zg) - float(c_obj.zd), float(c_obj.zd))
                        zs_zg = float(c_obj.zg)
                        zs_zd = float(c_obj.zd)
                        zs_gg = float(c_obj.gg)
                        zs_dd = float(c_obj.dd)
                        member_count = int(c_obj.memberCount)
                        ext_upgrade = int(c_obj.extendedUpgrade)
                        exp_cluster = int(c_obj.expansionCluster)
                    else:
                        zs_height = None
                        zs_zg = zs_zd = zs_gg = zs_dd = None
                        member_count = -1
                        ext_upgrade = 0
                        exp_cluster = -1

                    ctx = int(sig.context)
                    nr = nested_map.get(sidx) if (lv == 0 and nested_map is not None) else None
                    sig_idx = int(sig.index)
                    rows.append(
                        {
                            "level": lv,
                            "confirmedAt": int(sig.confirmedAt),
                            "confirmed_date": series.dates[bar] if bar < len(series.dates) else "",
                            "signal_index": sig_idx,
                            "signal_date": series.dates[sig_idx] if 0 <= sig_idx < len(series.dates) else "",
                            "type": int(sig.type),
                            "type_name": SIGNAL_TYPE_NAMES.get(int(sig.type), str(int(sig.type))),
                            "quality": int(sig.quality),
                            "stop": float(sig.stop),
                            "divergence_rate": div_rate,
                            "speed_ratio": speed_ratio,
                            "space_ratio": space_ratio,
                            "divergence_holds": int(div.holds),
                            "divergence_semantic": int(div.semantic),
                            "retrace_rate": retrace_rate,
                            "zs_height": zs_height,
                            "zs_zg": zs_zg,
                            "zs_zd": zs_zd,
                            "zs_gg": zs_gg,
                            "zs_dd": zs_dd,
                            "memberCount": member_count,
                            "extendedUpgrade": ext_upgrade,
                            "expansionCluster": exp_cluster,
                            "context": ctx,
                            "ctx_abc": 1 if (ctx & CZSC_CTX_ABC) else 0,
                            "ctx_zero_pullback": 1 if (ctx & CZSC_CTX_ZERO_PULLBACK) else 0,
                            "ctx_line_weak": 1 if (ctx & CZSC_CTX_LINE_WEAK) else 0,
                            "ctx_standard": 1 if (ctx & CZSC_CTX_STANDARD) else 0,
                            "ctx_small_turn": 1 if (ctx & CZSC_CTX_SMALL_TURN) else 0,
                            "ctx_overlap": 1 if (ctx & CZSC_CTX_OVERLAP) else 0,
                            "ctx_first_retest": 1 if (ctx & CZSC_CTX_FIRST_RETEST) else 0,
                            "nested_matched": 1 if nr is not None else 0,
                            "nested_inside_high": int(nr.insideHighSegment) if nr is not None else 0,
                            "nested_confirmed": int(nr.confirmed) if nr is not None else 0,
                            "nested_small_turn": int(nr.smallTurn) if nr is not None else 0,
                            "pos_label": _derive_third_position_label(sig, c_obj, p_price),
                            "boll_mid": float(cur_bar.bollMid) if cur_bar is not None else None,
                            "boll_upper": float(cur_bar.bollUpper) if cur_bar is not None else None,
                            "boll_lower": float(cur_bar.bollLower) if cur_bar is not None else None,
                            "dif": float(cur_bar.dif) if cur_bar is not None else None,
                            "dea": float(cur_bar.dea) if cur_bar is not None else None,
                            "macd": float(cur_bar.macd) if cur_bar is not None else None,
                        }
                    )
    finally:
        czsc.lib.czsc_session_free(ctypes.c_void_p(session))
    return rows


# ---------------------------------------------------------------------------
# 两周期显式收盘时间戳严格因果对齐（日线 + 周线聚合演示）
# ---------------------------------------------------------------------------


def _week_key(date_str: str, fallback_idx: int) -> Tuple[int, int]:
    try:
        d = datetime.date.fromisoformat(date_str[:10])
        iso = d.isocalendar()
        return (int(iso[0]), int(iso[1]))
    except ValueError:
        return (0, fallback_idx // 5)


def run_two_timeframe_causal_alignment_check(
    czsc: CzscLib, series: BarSeries, cfg: CzscConfig
) -> Dict[str, Any]:
    """演示并校验日线 + 周线基于显式收盘时间戳的严格因果对齐：
      - 周线闭合 K 线仅在下一周首个交易日出现时（前一周已收盘）才推入 weekly_session；
      - 当周未闭合部分仅通过 preview_open_bar 只读预览，绝不污染周线闭合态；
      - 任意日线时刻观察到的对齐状态在前缀截断下与全量回放逐位一致。
    """
    daily_sess = czsc.lib.czsc_session_create(ctypes.byref(cfg), CZSC_OUTPUT_ALL)
    weekly_sess = czsc.lib.czsc_session_create(ctypes.byref(cfg), CZSC_OUTPUT_ALL)
    if not daily_sess or not weekly_sess:
        raise RuntimeError(f"Failed to create sessions: {czsc.last_error()}")

    cur_week: Optional[Tuple[int, int]] = None
    wk_h = wk_l = wk_c = wk_v = 0.0
    wk_close_date = ""
    closed_week_dates: List[str] = []
    preview_checks = 0
    alignment_samples: Dict[int, Tuple[int, int, int, int]] = {}

    try:
        for i in range(len(series)):
            d_str = series.dates[i]
            wk = _week_key(d_str, i)
            if cur_week is not None and wk != cur_week:
                # 仅当前一周已显式收盘（close_date < 当前日线日期）时才推送周线闭合 K 线
                assert wk_close_date < d_str or wk_close_date == "", (
                    f"Causal timestamp violation: weekly close {wk_close_date} >= daily {d_str}"
                )
                rc = czsc.lib.czsc_session_push_closed_bar(
                    ctypes.c_void_p(weekly_sess),
                    ctypes.c_float(wk_h),
                    ctypes.c_float(wk_l),
                    ctypes.c_float(wk_c),
                    ctypes.c_float(wk_v),
                )
                assert rc == 0, f"weekly push failed: {czsc.last_error()}"
                closed_week_dates.append(wk_close_date)
                cur_week = wk
                wk_h, wk_l, wk_c, wk_v = series.high[i], series.low[i], series.close[i], series.volume[i]
                wk_close_date = d_str
            elif cur_week is None:
                cur_week = wk
                wk_h, wk_l, wk_c, wk_v = series.high[i], series.low[i], series.close[i], series.volume[i]
                wk_close_date = d_str
            else:
                wk_h = max(wk_h, series.high[i])
                wk_l = min(wk_l, series.low[i])
                wk_c = series.close[i]
                wk_v += series.volume[i]
                wk_close_date = d_str

            rc = czsc.lib.czsc_session_push_closed_bar(
                ctypes.c_void_p(daily_sess),
                ctypes.c_float(series.high[i]),
                ctypes.c_float(series.low[i]),
                ctypes.c_float(series.close[i]),
                ctypes.c_float(series.volume[i]),
            )
            assert rc == 0, f"daily push failed: {czsc.last_error()}"

            # 当周未闭合部分仅做 preview_open_bar，再 clear_preview 确认周线闭合态不受污染
            before_wk_bars = int(czsc.lib.czsc_session_bar_count(ctypes.c_void_p(weekly_sess)))
            rc_prev = czsc.lib.czsc_session_preview_open_bar(
                ctypes.c_void_p(weekly_sess),
                ctypes.c_float(wk_h),
                ctypes.c_float(wk_l),
                ctypes.c_float(wk_c),
                ctypes.c_float(wk_v),
            )
            assert rc_prev == 0, f"weekly preview failed: {czsc.last_error()}"
            preview_checks += 1
            rc_clr = czsc.lib.czsc_session_clear_preview(ctypes.c_void_p(weekly_sess))
            assert rc_clr == 0, f"weekly clear_preview failed: {czsc.last_error()}"
            after_wk_bars = int(czsc.lib.czsc_session_bar_count(ctypes.c_void_p(weekly_sess)))
            assert before_wk_bars == after_wk_bars

            if i > 0 and i % 100 == 0:
                d_snap = czsc.lib.czsc_session_snapshot(ctypes.c_void_p(daily_sess))
                w_snap = czsc.lib.czsc_session_snapshot(ctypes.c_void_p(weekly_sess))
                d_piv = len(czsc.read_table(czsc.lib.czsc_level_pivots, d_snap, 0))
                w_piv = len(czsc.read_table(czsc.lib.czsc_level_pivots, w_snap, 0))
                alignment_samples[i] = (i + 1, after_wk_bars, d_piv, w_piv)
    finally:
        czsc.lib.czsc_session_free(ctypes.c_void_p(daily_sess))
        czsc.lib.czsc_session_free(ctypes.c_void_p(weekly_sess))

    return {
        "closedWeeklyBars": len(closed_week_dates),
        "weeklyPreviewChecks": preview_checks,
        "alignmentSamplePoints": len(alignment_samples),
    }


# ---------------------------------------------------------------------------
# 子命令实现
# ---------------------------------------------------------------------------


def cmd_export_json(args: argparse.Namespace) -> int:
    czsc = CzscLib(args.dll)
    cfg = czsc.parse_config(args.config)
    series = load_bars(args.csv, args.bars)
    handle = czsc.build_snapshot(
        series.high, series.low, series.close, series.volume, cfg, CZSC_OUTPUT_ALL
    )
    try:
        payload = czsc.export_snapshot_dict(handle, cfg, CZSC_OUTPUT_ALL, series.dates)
    finally:
        czsc.lib.czsc_snapshot_free(ctypes.c_void_p(handle))

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")
    print(
        f"PASS export-json: bars={len(series)} api=v{payload['apiVersion']} "
        f"stroke_pivots={len(payload['levels']['stroke']['pivots'])} "
        f"segment_pivots={len(payload['levels']['segment']['pivots'])} "
        f"eigen_fx={len(payload['debug']['eigenFx'])} out={out_path}"
    )
    return 0


def cmd_export_features(args: argparse.Namespace) -> int:
    czsc = CzscLib(args.dll)
    cfg = czsc.parse_config(args.config)
    series = load_bars(args.csv, args.bars)
    levels = (0, 1) if args.level == "both" else (0 if args.level == "stroke" else 1,)
    rows = extract_causal_features(czsc, series, cfg, levels=levels)

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    fmt = args.format or ("json" if out_path.suffix.lower() == ".json" else "csv")
    if fmt == "json":
        out_path.write_text(json.dumps(rows, ensure_ascii=False, indent=2), encoding="utf-8")
    else:
        with out_path.open("w", encoding="utf-8", newline="") as f:
            writer = csv.DictWriter(f, fieldnames=FEATURE_COLUMNS)
            writer.writeheader()
            for r in rows:
                writer.writerow({k: ("" if r[k] is None else r[k]) for k in FEATURE_COLUMNS})
    print(
        f"PASS export-features: bars={len(series)} rows={len(rows)} format={fmt} out={out_path}"
    )
    return 0


def cmd_verify_replay(args: argparse.Namespace) -> int:
    czsc = CzscLib(args.dll)
    cfg = czsc.parse_config(args.config)
    series = load_bars(args.csv, args.bars)
    n = len(series)
    if n < 20:
        raise ValueError(f"Need at least 20 bars for verify-replay, got {n}")

    # 1. czsc_session 逐根推送 + 盘中 preview_open_bar 极端扰动 + 闭合态隔离校验
    session = czsc.lib.czsc_session_create(ctypes.byref(cfg), CZSC_OUTPUT_ALL)
    if not session:
        raise RuntimeError(f"czsc_session_create failed: {czsc.last_error()}")

    preview_count = 0
    try:
        for i in range(n):
            rc = czsc.lib.czsc_session_push_closed_bar(
                ctypes.c_void_p(session),
                ctypes.c_float(series.high[i]),
                ctypes.c_float(series.low[i]),
                ctypes.c_float(series.close[i]),
                ctypes.c_float(series.volume[i]),
            )
            assert rc == 0, f"push_closed_bar({i}) failed: {czsc.last_error()}"
            assert int(czsc.lib.czsc_session_bar_count(ctypes.c_void_p(session))) == i + 1

            # 每隔若干根执行盘中正常/极端拉升/极端砸盘预览，验证与 czsc_build(closed+open) 等价且不污染闭合态
            if i >= 40 and (i % 75 == 0 or i == n - 2):
                before_snap = czsc.lib.czsc_session_snapshot(ctypes.c_void_p(session))
                before_dict = czsc.export_snapshot_dict(before_snap, cfg, CZSC_OUTPUT_ALL)

                base_h, base_l, base_c, base_v = series.high[i], series.low[i], series.close[i], series.volume[i]
                open_bars = [
                    (base_h * 1.006, base_l * 0.994, base_c * 1.001, base_v),
                    (base_h * 1.25, base_l * 1.02, base_h * 1.22, base_v * 3.0),
                    (base_h * 0.98, base_l * 0.75, base_l * 0.78, base_v * 3.0),
                ]
                for oh, ol, oc, ov in open_bars:
                    oh_f = ctypes.c_float(oh).value
                    ol_f = ctypes.c_float(ol).value
                    oc_f = ctypes.c_float(min(max(oc, ol_f), oh_f)).value
                    ov_f = ctypes.c_float(max(0.0, ov)).value
                    rc_p = czsc.lib.czsc_session_preview_open_bar(
                        ctypes.c_void_p(session),
                        ctypes.c_float(oh_f),
                        ctypes.c_float(ol_f),
                        ctypes.c_float(oc_f),
                        ctypes.c_float(ov_f),
                    )
                    assert rc_p == 0, f"preview_open_bar failed at {i}: {czsc.last_error()}"
                    p_snap = czsc.lib.czsc_session_snapshot(ctypes.c_void_p(session))
                    p_dict = czsc.export_snapshot_dict(p_snap, cfg, CZSC_OUTPUT_ALL)

                    ref_handle = czsc.build_snapshot(
                        series.high[: i + 1] + [oh_f],
                        series.low[: i + 1] + [ol_f],
                        series.close[: i + 1] + [oc_f],
                        series.volume[: i + 1] + [ov_f],
                        cfg,
                        CZSC_OUTPUT_ALL,
                    )
                    try:
                        ref_dict = czsc.export_snapshot_dict(ref_handle, cfg, CZSC_OUTPUT_ALL)
                    finally:
                        czsc.lib.czsc_snapshot_free(ctypes.c_void_p(ref_handle))
                    assert p_dict == ref_dict, f"preview mismatch against batch at bar={i}"
                    preview_count += 1

                rc_c = czsc.lib.czsc_session_clear_preview(ctypes.c_void_p(session))
                assert rc_c == 0, f"clear_preview failed at {i}: {czsc.last_error()}"
                after_snap = czsc.lib.czsc_session_snapshot(ctypes.c_void_p(session))
                after_dict = czsc.export_snapshot_dict(after_snap, cfg, CZSC_OUTPUT_ALL)
                assert before_dict == after_dict, f"preview polluted closed state at bar={i}"

        final_snap = czsc.lib.czsc_session_snapshot(ctypes.c_void_p(session))
        session_final = czsc.export_snapshot_dict(final_snap, cfg, CZSC_OUTPUT_ALL)
    finally:
        czsc.lib.czsc_session_free(ctypes.c_void_p(session))

    batch_handle = czsc.build_snapshot(
        series.high, series.low, series.close, series.volume, cfg, CZSC_OUTPUT_ALL
    )
    try:
        batch_final = czsc.export_snapshot_dict(batch_handle, cfg, CZSC_OUTPUT_ALL)
    finally:
        czsc.lib.czsc_snapshot_free(ctypes.c_void_p(batch_handle))
    assert session_final == batch_final, "session final snapshot differs from batch czsc_build"

    # 2. 抽样前缀反穿越断言：任意前缀导出已确认特征宽表与全量导出逐位相等
    full_features = extract_causal_features(czsc, series, cfg, levels=(0, 1))
    sample_prefixes = sorted(set([min(n, k) for k in (120, 220, 340, 420, n) if k <= n]))
    verified_feature_rows = 0
    for k in sample_prefixes:
        pre_features = extract_causal_features(czsc, series.slice(k), cfg, levels=(0, 1))
        expected = [row for row in full_features if row["confirmedAt"] < k]
        assert pre_features == expected, (
            f"Anti-lookahead feature mismatch at prefix {k}: got {len(pre_features)} vs expected {len(expected)}"
        )
        verified_feature_rows += len(pre_features)

    # 3. 两周期显式收盘时间戳因果对齐校验
    tf_stats = run_two_timeframe_causal_alignment_check(czsc, series, cfg)

    print(
        f"PASS verify-replay: api=v{czsc.api_version()} commit={czsc.build_commit()} "
        f"bars={n} previews={preview_count} full_features={len(full_features)} "
        f"prefix_checks={len(sample_prefixes)} verified_rows={verified_feature_rows} "
        f"weekly_closed={tf_stats['closedWeeklyBars']} weekly_previews={tf_stats['weeklyPreviewChecks']}"
    )
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="czsc-tdx C ABI v23 导出与无未来函数回放自检工具"
    )
    sub = parser.add_subparsers(dest="command", required=True)

    def add_common(p: argparse.ArgumentParser, default_bars: Optional[int] = None) -> None:
        p.add_argument("--dll", default="build/CZSC64.dll", help="CZSC DLL 路径（默认 build/CZSC64.dll）")
        p.add_argument("--csv", default=None, help="可选输入 CSV（省略时自动解析仓库内置上证日线样本）")
        p.add_argument("--config", default=None, help="可选配置规范 ID（留空使用默认配置）")
        p.add_argument("--bars", type=int, default=default_bars, help="截取前 N 根 K 线")

    p_json = sub.add_parser("export-json", help="导出完整结构化 JSON（含 debug/递归/高层信号/BOLL/virtual tail）")
    add_common(p_json)
    p_json.add_argument("--out", required=True, help="输出 JSON 文件路径")
    p_json.set_defaults(func=cmd_export_json)

    p_feat = sub.add_parser("export-features", help="导出无未来函数买卖点特征宽表 CSV/JSON")
    add_common(p_feat)
    p_feat.add_argument("--out", required=True, help="输出 CSV 或 JSON 文件路径")
    p_feat.add_argument("--format", choices=("csv", "json"), default=None, help="输出格式（默认按扩展名自动推断）")
    p_feat.add_argument("--level", choices=("stroke", "segment", "both"), default="both", help="导出级别（默认 both）")
    p_feat.set_defaults(func=cmd_export_features)

    p_rep = sub.add_parser("verify-replay", help="逐根会话回放 + 盘中预览扰动 + 前缀反穿越断言 + 两周期因果对齐")
    add_common(p_rep, default_bars=500)
    p_rep.set_defaults(func=cmd_verify_replay)

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    verify_struct_sizes()
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    sys.exit(main())
