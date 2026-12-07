#!/usr/bin/env python3
"""Replay the SSE fixture in Pine and compare its logs with the C++ oracle.

Log records (zero-based; END is exclusive):
  PARITY_EVENT|bar|revoked|origin|code|stop
  PARITY_WINNER|bar|buy|sell|buy_stop|sell_stop|active_buy|active_sell
  PARITY_SNAP|bar|stroke_pivots|segment_pivots|centers|last_center_start|last_center_end|zg|zd
  PARITY_STROKE|idx|bar|kind|price|fractal_at
  PARITY_SEGMENT|idx|bar|kind|price|fractal_at
  PARITY_CENTER|idx|start|end|zg|zd
  PARITY_EVIDENCE|pivot_bar|direction|reason|has_gap|reverse_confirm_bar|e1_start|e1_end|e1_high|e1_low|...
  PARITY_SUMMARY|preset|start_break|start|end|events|centers|winners[|stroke_rule|stroke_endpoint|stroke_gap|gap_threshold|segment_method]
"""
from __future__ import annotations

import argparse
import csv
import ctypes
import math
import re
import struct
import sys
import tempfile
from datetime import date
from decimal import Decimal, InvalidOperation
from itertools import groupby
from pathlib import Path
from typing import NamedTuple

from check_pine import PRODUCTION, ROOT, check, validate

sys.path.insert(0, str(ROOT))
from scripts import czsc_export

FIXTURE = ROOT / "tests" / "fixtures" / "directed-early-signals-sse.txt"
DEFAULT_HARNESS = ROOT / "build" / "chan-main-parity-sse.pine"
DEFAULT_DLL = ROOT / "build" / ("CZSC64.dll" if struct.calcsize("P") == 8 else "CZSC.dll")
ROW_COUNT = 2038
CHUNK_ROWS = 64
START_MARKER = "// === [PARITY_ENTRY_START] ==="
END_MARKER = "// === [PARITY_ENTRY_END] ==="
SEAM = re.compile(rf"^{re.escape(START_MARKER)}\r?\n.*?^{re.escape(END_MARKER)}(?=\r?$)",
                  re.MULTILINE | re.DOTALL)
POLICIES = ("Keep", "Revise", "Stroke")
STROKE_RULES = ("strict", "new", "czsc", "4k", "fractal")
STROKE_ENDPOINTS = ("extreme", "second", "bounded")
STROKE_GAPS = ("none", "asbar", "large")
SEGMENT_METHODS = ("heuristic", "feature", "featureMerged")
LOG_RECORD = re.compile(r"\bPARITY_([A-Z_]+)\|([^\r\n]*)")
SSE_EPOCH = date(1970, 1, 1)
PRICE_TOL = Decimal("0.015")


class Event(NamedTuple):
    bar: int
    revoked: int
    origin: int
    code: int
    stop: Decimal


class Winner(NamedTuple):
    bar: int
    buy: int
    sell: int
    buy_stop: Decimal | None
    sell_stop: Decimal | None
    active_buy: int
    active_sell: int


class Center(NamedTuple):
    idx: int
    start: int
    end: int
    zg: Decimal
    zd: Decimal


class Stroke(NamedTuple):
    idx: int
    bar: int
    kind: int
    price: Decimal
    fractal_at: int


class Segment(NamedTuple):
    idx: int
    bar: int
    kind: int
    price: Decimal
    fractal_at: int


class Evidence(NamedTuple):
    pivot_bar: int
    direction: int
    reason: int
    has_gap: int
    reverse_confirm_bar: int
    e1_start: int
    e1_end: int
    e1_high: Decimal
    e1_low: Decimal
    e2_start: int
    e2_end: int
    e2_high: Decimal
    e2_low: Decimal
    e3_start: int
    e3_end: int
    e3_high: Decimal
    e3_low: Decimal


class Snapshot(NamedTuple):
    bar: int
    stroke_pivots: int
    segment_pivots: int
    centers: int
    last_center_start: int
    last_center_end: int
    zg: Decimal | None
    zd: Decimal | None


class Coverage(NamedTuple):
    # A fixture-only export announces its subset before the first replay record.
    source: str


class ReplayOptions(NamedTuple):
    stroke_rule: str
    stroke_endpoint: str
    stroke_gap: str
    gap_threshold: Decimal
    segment_method: str

    def log_fields(self):
        return (*self[:3], format(self.gap_threshold, "f"), self.segment_method)


DEFAULT_OPTIONS = ReplayOptions("strict", "extreme", "none", Decimal("0.02"), "feature")


class Summary(NamedTuple):
    preset: int
    start_break: str
    start: int
    end: int
    events: int
    centers: int
    winners: int
    options: ReplayOptions = DEFAULT_OPTIONS


def price(text):
    try:
        value = Decimal(text)
    except InvalidOperation:
        raise ValueError(f"invalid price {text!r}") from None
    if not value.is_finite():
        raise ValueError(f"nonfinite price {text!r}")
    return value


def optional_price(text):
    return None if text.lower() == "na" else price(text)


SCHEMAS = {
    "EVENT": (Event, (int, int, int, int, price)),
    "WINNER": (Winner, (int, int, int, optional_price, optional_price, int, int)),
    "SNAP": (Snapshot, (int, int, int, int, int, int, optional_price, optional_price)),
    "STROKE": (Stroke, (int, int, int, price, int)),
    "SEGMENT": (Segment, (int, int, int, price, int)),
    "CENTER": (Center, (int, int, int, price, price)),
    "EVIDENCE": (Evidence, (int,) * 5 + (int, int, price, price) * 3),
    "COVERAGE": (Coverage, (str,)),
    "SUMMARY": (Summary, (int, str, int, int, int, int, int)),
}
TAGS = {record: tag for tag, (record, _) in SCHEMAS.items()}


def sse_series():
    bars = czsc_export.load_sse_builtin(ROOT)
    if len(bars) != ROW_COUNT:
        raise ValueError(f"expected {ROW_COUNT} SSE rows, found {len(bars)}")
    return bars


def fixture_rows(bars):
    for h, l, c, v, day in zip(bars.high, bars.low, bars.close, bars.volume, bars.dates):
        timestamp = (date.fromisoformat(day) - SSE_EPOCH).days * 86_400_000
        yield h, l, c, v, timestamp


def encode_chunks(rows):
    """Small string literals, decoded one chunk at a time on confirmed bars."""
    return [";".join(",".join(map(str, row)) for row in rows[i:i + CHUNK_ROWS])
            for i in range(0, len(rows), CHUNK_ROWS)]


def replay_range(value):
    try:
        start, end = map(int, value.split(":"))
    except ValueError:
        raise argparse.ArgumentTypeError("expected START:END with zero-based indices") from None
    if not 0 <= start < end <= ROW_COUNT:
        raise argparse.ArgumentTypeError(f"expected 0 <= START < END <= {ROW_COUNT}")
    return start, end


def harness_entry(bars, preset, start_break, span, options):
    start, end = span
    chunks = ",\n".join(f'    "{chunk}"' for chunk in encode_chunks(list(fixture_rows(bars))[:end]))
    segment, directed = str(preset == 1).lower(), str(preset == 2).lower()
    rule, endpoint, gap, threshold, method = options.log_fields()
    summary_options = "" if options == DEFAULT_OPTIONS else "|" + "|".join(options.log_fields())
    return f'''{START_MARKER}
// SSE fixture indices are independent of the chart. Replay the prefix for warmup.
const int PARITY_START = {start}
const int PARITY_END = {end}
const int PARITY_CHUNK_ROWS = {CHUNK_ROWS}
var array<string> parityChunks = array.from(
{chunks}
)
var array<string> parityRows = array.new<string>()
var Engine e = newEngine({segment}, {directed}, {directed}, "{start_break}", "{rule}", "{endpoint}", "{gap}", {threshold}, "{method}")
var int parityIndex = 0
var int parityEventCount = 0
var int parityWinnerCount = 0

parityPrice(float value) =>
    na(value) ? "na" : str.tostring(value, "#.########")

parityPivot(string tag, int idx, Pivot p) =>
    log.info(tag + str.tostring(idx) + "|" + str.tostring(p.index) + "|" + str.tostring(p.kind) + "|" +
        parityPrice(p.price()) + "|" + str.tostring(p.fractalAt))

// Match the v23 czsc_eigen_fx reason enum and empty FeatureSpan defaults.
parityReason(BreakReason reason) =>
    switch reason
        BreakReason.noGap => 1
        BreakReason.gapConfirm => 2
        BreakReason.keep => 3
        BreakReason.revise => 4
        BreakReason.singleStroke => 5
        BreakReason.heuristic => 6
        => 0

paritySpan(FeatureSpan span) =>
    na(span) ? "-1|-1|0|0" : str.tostring(span.startBar) + "|" + str.tostring(span.endBar) + "|" + parityPrice(span.h) + "|" + parityPrice(span.l)

if barstate.isconfirmed and parityIndex < PARITY_END
    int offset = parityIndex % PARITY_CHUNK_ROWS
    if offset == 0
        parityRows := str.split(parityChunks.get(int(parityIndex / PARITY_CHUNK_ROWS)), ";")
    array<string> row = str.split(parityRows.get(offset), ",")
    float h = str.tonumber(row.get(0))
    float l = str.tonumber(row.get(1))
    float c = str.tonumber(row.get(2))
    float v = str.tonumber(row.get(3))
    int fixtureTime = int(str.tonumber(row.get(4)))
    bool stepped = e.step(parityIndex, fixtureTime, h, l, c, v)
    bool audited = e.audit()
    if not stepped or not audited
        log.error("PARITY_ERROR|invariant|{{0}}|{{1}}", str.tostring(parityIndex), e.invariantError)
        runtime.error(e.invariantError)
    if parityIndex >= PARITY_START
        for ev in e.barEvents
            int revoked = ev.revoked ? 1 : 0
            log.info("PARITY_EVENT|{{0}}|{{1}}|{{2}}|{{3}}|{{4}}",
                str.tostring(ev.bar), str.tostring(revoked), str.tostring(ev.signal.originIndex),
                str.tostring(ev.signal.code), parityPrice(ev.signal.stop))
            parityEventCount += 1
        if e.barEvents.size() > 0 or e.displayedBuy != 0 or e.displayedSell != 0 or e.activeBuy != 0 or e.activeSell != 0
            log.info("PARITY_WINNER|{{0}}|{{1}}|{{2}}|{{3}}|{{4}}|{{5}}|{{6}}",
                str.tostring(parityIndex), str.tostring(e.displayedBuy), str.tostring(e.displayedSell),
                parityPrice(e.buyStop), parityPrice(e.sellStop), str.tostring(e.activeBuy), str.tostring(e.activeSell))
            parityWinnerCount += 1
        Center lastCenter = e.centers.size() == 0 ? na : e.centers.last()
        log.info("PARITY_SNAP|{{0}}|{{1}}|{{2}}|{{3}}|{{4}}|{{5}}|{{6}}|{{7}}",
            str.tostring(parityIndex), str.tostring(e.strokes.size()), str.tostring(e.segments.size()), str.tostring(e.centers.size()),
            na(lastCenter) ? "-1" : str.tostring(lastCenter.start), na(lastCenter) ? "-1" : str.tostring(lastCenter.endBar),
            na(lastCenter) ? "na" : parityPrice(lastCenter.zg), na(lastCenter) ? "na" : parityPrice(lastCenter.zd))
    parityIndex += 1
    if parityIndex == PARITY_END
        array<Pivot> pivots = e.opt.segmentLevel ? e.segments : e.strokes
        for [idx, p] in e.strokes
            parityPivot("PARITY_STROKE|", idx, p)
        for [idx, p] in e.segments
            parityPivot("PARITY_SEGMENT|", idx, p)
        for [idx, z] in e.centers
            // Match the C++ fixture's initial three-component end.
            int initialEnd = pivots.get(z.firstPivot + 3).index
            log.info("PARITY_CENTER|{{0}}|{{1}}|{{2}}|{{3}}|{{4}}",
                str.tostring(idx), str.tostring(z.start), str.tostring(initialEnd), parityPrice(z.zg), parityPrice(z.zd))
        for ev in e.evidences
            log.info("PARITY_EVIDENCE|{{0}}|{{1}}|{{2}}|{{3}}|{{4}}|{{5}}|{{6}}|{{7}}",
                str.tostring(ev.pivotBar), str.tostring(ev.direction), str.tostring(parityReason(ev.reason)),
                ev.reason == BreakReason.gapConfirm ? "1" : "0", str.tostring(ev.reverseConfirmBar),
                paritySpan(ev.e1), paritySpan(ev.e2), paritySpan(ev.e3))
        log.info("PARITY_SUMMARY|{preset}|{start_break}|{start}|{end}|{{0}}|{{1}}|{{2}}{summary_options}",
            str.tostring(parityEventCount), str.tostring(e.centers.size()), str.tostring(parityWinnerCount))

if barstate.islastconfirmedhistory and last_bar_index + 1 < PARITY_END
    log.error("PARITY_ERROR|chart needs at least {end} bars")
{END_MARKER}'''


def generate_harness(path, preset, start_break, span, options=DEFAULT_OPTIONS):
    if path.resolve() == PRODUCTION or path.exists() and path.samefile(PRODUCTION):
        raise ValueError("harness output must be separate from the production Pine file")
    source = PRODUCTION.read_bytes().decode("utf-8")
    if source.count(START_MARKER) != 1 or source.count(END_MARKER) != 1:
        raise ValueError(f"{PRODUCTION}: expected one parity entry seam")
    match = SEAM.search(source)
    if match is None:
        raise ValueError(f"{PRODUCTION}: parity entry markers must be ordered on separate lines")
    entry = harness_entry(sse_series(), preset, start_break, span, options)
    if match[0].startswith(START_MARKER + "\r\n"):
        entry = entry.replace("\n", "\r\n")
    result = source[:match.start()] + entry + source[match.end():]
    errors = validate(result, path)
    if errors:
        raise ValueError("\n".join(errors))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(result.encode("utf-8"))


def read_directed_fixture(path=FIXTURE):
    events, centers = [], []
    for line_no, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip():
            continue
        try:
            tag, *fields = line.split()
            if tag == "center":
                start, end, _direction, zg, zd = fields
                centers.append(Center(len(centers), int(start), int(end), price(zg), price(zd)))
            elif tag == "event":
                bar, origin, code, revoked, stop = fields
                # GoldenDirectedEarlySignalsSse writes signal.index + 1. The event bar is zero-based.
                events.append(Event(int(bar), int(revoked), int(origin) - 1, int(code), price(stop)))
            else:
                raise ValueError(f"unknown fixture row {tag!r}")
        except ValueError as exc:
            raise ValueError(f"{path}:{line_no}: {exc}") from exc
    return events, centers


def dll_price(value):
    return price(f"{value:.8f}")


def evidence_record(row):
    spans = []
    for prefix in ("e1", "e2", "e3"):
        spans.extend((getattr(row, prefix + "StartBar"), getattr(row, prefix + "EndBar"),
                      dll_price(getattr(row, prefix + "High")), dll_price(getattr(row, prefix + "Low"))))
    return Evidence(row.pivotBar, row.direction, row.reason, row.hasGap, row.reverseConfirmBar, *spans)


def dll_oracle(path, preset, start_break, span, options):
    lib = czsc_export.CzscLib(path)
    cfg = lib.default_config()
    cfg.strokeRule = STROKE_RULES.index(options.stroke_rule)
    cfg.strokeEndpoint = STROKE_ENDPOINTS.index(options.stroke_endpoint)
    # Match newEngine's effective gap policy for fractal strokes.
    cfg.strokeGap = STROKE_GAPS.index("none" if options.stroke_rule == "fractal" else options.stroke_gap)
    cfg.gapThreshold = float(options.gap_threshold)
    cfg.segmentMethod = SEGMENT_METHODS.index(options.segment_method)
    cfg.centerStrokeFormation = int(preset == 2)
    cfg.signalsPublication = int(preset == 2)
    cfg.segmentStartBreak = POLICIES.index(start_break)
    start, end = span
    level = int(preset == 1)
    flags = (czsc_export.CZSC_OUTPUT_STROKE | czsc_export.CZSC_OUTPUT_SEGMENT
             | czsc_export.CZSC_OUTPUT_EVENTS | czsc_export.CZSC_OUTPUT_DEBUG)
    api = lib.lib
    session = api.czsc_session_create(ctypes.byref(cfg), flags)
    if not session:
        raise RuntimeError(f"czsc_session_create failed: {lib.last_error()}")
    snapshots = []
    try:
        for bar, (h, l, c, v, _) in enumerate(fixture_rows(sse_series().slice(end))):
            if api.czsc_session_push_closed_bar(session, h, l, c, v) != 0:
                raise RuntimeError(f"czsc_session_push_closed_bar({bar}) failed: {lib.last_error()}")
            if bar < start:
                continue
            # The session owns this snapshot until the next push. Copy values now.
            handle = api.czsc_session_snapshot(session)
            if not handle:
                raise RuntimeError(f"czsc_session_snapshot({bar}) failed: {lib.last_error()}")
            strokes = lib.read_table(api.czsc_level_pivots, handle, 0)
            segments = lib.read_table(api.czsc_level_pivots, handle, 1)
            centers = lib.read_table(api.czsc_level_centers, handle, level)
            pivots = segments if level else strokes
            last = centers[-1] if centers else None
            # czsc_center.end follows the display projection, while SNAP uses the extended end.
            last_center = (last.start, pivots[last.lastPivot].extremeIndex,
                           dll_price(last.zg), dll_price(last.zd)) if last else (-1, -1, None, None)
            snapshots.append(Snapshot(bar, len(strokes), len(segments), len(centers), *last_center))

        signals = lib.read_table(api.czsc_level_signals, handle, level)
        events = []
        for row in lib.read_table(api.czsc_level_events, handle, level):
            sig = signals[row.signal]
            code = sig.type if sig.type > 0 else 10 - sig.type  # C ABI -1/-2/-3 → TDX 11/12/13
            events.append(Event(row.bar, int(row.op == -1), sig.index, code, dll_price(sig.stop)))
        final = []
        for record, endpoints in ((Stroke, strokes), (Segment, segments)):
            final.extend(record(i, p.extremeIndex, p.kind, dll_price(p.price), p.fractalAt)
                         for i, p in enumerate(endpoints))
        final.extend(Center(i, z.start, pivots[z.firstPivot + 3].extremeIndex, dll_price(z.zg), dll_price(z.zd))
                     for i, z in enumerate(centers))
        final.extend(evidence_record(row) for row in lib.read_table(api.czsc_debug_eigen_fx, handle))
        return events, snapshots, final
    finally:
        api.czsc_session_free(session)


def oracle_records(preset, start_break, span, dll_path=DEFAULT_DLL, *, options=DEFAULT_OPTIONS):
    start, end = span
    records = []
    if dll_path is not None and dll_path.is_file():
        events, snapshots, final = dll_oracle(dll_path, preset, start_break, span, options)
        center_count = snapshots[-1].centers
    elif (preset, start_break, options) == (2, "Keep", DEFAULT_OPTIONS):
        events, fixture_centers = read_directed_fixture()
        snapshots = []
        final = fixture_centers if end == ROW_COUNT else []
        center_count = len(final) if end == ROW_COUNT else -1
        records.append(Coverage("fixture"))
    else:
        raise ValueError(f"preset {preset} / {start_break} / {'/'.join(options.log_fields())} "
                         f"requires a v23 DLL at {DEFAULT_DLL} "
                         "or an exported oracle via --oracle for compare")

    # Mirrors the TDX event projections: last on ties, three bars,
    # and revoke by (origin, code). Drive this with the independent C++ events.
    by_bar = {bar: list(group) for bar, group in groupby(events, key=lambda event: event.bar)}
    recent = {}
    event_count = winner_count = 0
    priorities = {1: 30, 2: 10, 3: 20}
    for bar in range(end):
        current = by_bar.get(bar, [])
        winner = max((event for event in reversed(current) if not event.revoked),
                     key=lambda event: priorities[event.code % 10], default=None)
        if winner:
            recent[winner.origin, winner.code] = winner
        for event in current:
            if event.revoked:
                recent.pop((event.origin, event.code), None)
        recent = {key: event for key, event in recent.items() if bar - event.bar < 3}
        active_buy = max((ev for ev in recent.values() if ev.code < 10), key=lambda ev: ev.bar, default=None)
        active_sell = max((ev for ev in recent.values() if ev.code > 10), key=lambda ev: ev.bar, default=None)
        if bar < start:
            continue
        records.extend(current)
        event_count += len(current)
        if current or active_buy or active_sell:
            buy = winner if winner and winner.code < 10 else None
            sell = winner if winner and winner.code > 10 else None
            records.append(Winner(bar, buy.code if buy else 0, sell.code if sell else 0,
                                  buy.stop if buy else None, sell.stop if sell else None,
                                  active_buy.code if active_buy else 0, active_sell.code if active_sell else 0))
            winner_count += 1
        if snapshots:
            records.append(snapshots[bar - start])
    records.extend(final)
    records.append(Summary(preset, start_break, start, end, event_count, center_count, winner_count, options))
    return records


def format_record(record):
    fields = record
    if isinstance(record, Summary):
        fields = record[:-1]
        if record.options != DEFAULT_OPTIONS:
            fields += record.options.log_fields()
    return f"PARITY_{TAGS[type(record)]}|" + "|".join("na" if field is None else str(field) for field in fields)


def read_log(path):
    records = []
    with path.open(encoding="utf-8-sig", newline="") as stream:
        # Plain messages and timestamp-prefixed copy/paste each yield one column.
        # CSV exports can put the message in a quoted column after a timestamp and level.
        rows = csv.reader(stream)
        for row in rows:
            for cell in row:
                match = LOG_RECORD.search(cell)
                if not match:
                    continue
                tag, payload = match.groups()
                if tag == "ERROR":
                    raise ValueError(f"{path}:{rows.line_num}: TradingView runtime failure: {payload}")
                try:
                    record, converters = SCHEMAS[tag]
                    fields = [field.strip() for field in payload.split("|")]
                    options = ()
                    if record is Summary and len(fields) == len(converters) + len(DEFAULT_OPTIONS):
                        fields, extra = fields[:len(converters)], fields[len(converters):]
                        rule, endpoint, gap, threshold, method = extra
                        options = (ReplayOptions(rule, endpoint, gap, price(threshold), method),)
                    if len(fields) != len(converters):
                        raise ValueError(f"expected {len(converters)} fields, found {len(fields)}")
                    records.append(record(*(convert(field) for convert, field in zip(converters, fields)), *options))
                except (KeyError, ValueError) as exc:
                    raise ValueError(f"{path}:{rows.line_num}: malformed PARITY_{tag}: {exc}") from exc
    if not records or not isinstance(records[-1], Summary) or any(isinstance(r, Summary) for r in records[:-1]):
        raise ValueError(f"{path}: expected one final PARITY_SUMMARY (replay incomplete or log filtered)")
    return records


def describe_difference(index, field, expected, actual, oracle, tv):
    lines = [f"FAIL first mismatch at record {index + 1}, {field}: expected {expected!r}, got {actual!r}"]
    for label, records in (("oracle", oracle), ("TradingView", tv)):
        lines.append(f"  {label}:")
        for i in range(max(0, index - 1), min(len(records) + 1, index + 2)):
            text = format_record(records[i]) if i < len(records) else "<end of log>"
            lines.append(f"    {'>' if i == index else ' '} {i + 1}: {text}")
    return "\n".join(lines)


def compare_records(oracle, tv, tol):
    for i, (expected, actual) in enumerate(zip(oracle, tv)):
        if type(expected) is not type(actual):
            return describe_difference(i, "record type", TAGS[type(expected)], TAGS[type(actual)], oracle, tv)
        for field, a, b in zip(expected._fields, expected, actual):
            match = abs(a - b) <= tol if isinstance(a, Decimal) and isinstance(b, Decimal) else a == b
            if not match:
                return describe_difference(i, field, a, b, oracle, tv)
    if len(oracle) != len(tv):
        return describe_difference(min(len(oracle), len(tv)), "record count", len(oracle), len(tv), oracle, tv)
    return None


def validate_full_oracle(records):
    summary = records[-1]
    if not 0 <= summary.start < summary.end <= ROW_COUNT:
        raise ValueError("invalid SSE range in oracle summary")
    snapshots = [record for record in records if isinstance(record, Snapshot)]
    if [record.bar for record in snapshots] != list(range(summary.start, summary.end)):
        raise ValueError("full oracle must contain one ordered PARITY_SNAP per replay bar; regenerate it")
    last = snapshots[-1]
    expected_counts = {
        Stroke: last.stroke_pivots,
        Segment: last.segment_pivots,
        Center: last.centers,
        Evidence: max(0, last.segment_pivots - 1),
    }
    for kind, expected in expected_counts.items():
        count = sum(isinstance(record, kind) for record in records)
        if count != expected:
            raise ValueError(f"full oracle has {count} PARITY_{TAGS[kind]} rows, expected {expected}")


def compare_log(path, oracle_path, preset, tol, dll_path=DEFAULT_DLL, *, start_break=None, options=DEFAULT_OPTIONS):
    tv = read_log(path)
    summary = tv[-1]
    if summary.preset != preset:
        raise ValueError(f"{path}: summary preset {summary.preset} differs from --preset {preset}")
    if summary.preset not in (0, 1, 2) or summary.start_break not in POLICIES:
        raise ValueError(f"{path}: invalid preset or start-break policy in summary")
    if start_break is not None and summary.start_break != start_break:
        raise ValueError(f"{path}: summary policy {summary.start_break} differs from --start-break {start_break}")
    if summary.options != options:
        raise ValueError(f"{path}: summary settings {'/'.join(summary.options.log_fields())} "
                         f"differ from requested settings {'/'.join(options.log_fields())}")
    if not 0 <= summary.start < summary.end <= ROW_COUNT:
        raise ValueError(f"{path}: invalid SSE range in summary")
    if any(isinstance(record, Coverage) for record in tv):
        raise ValueError(f"{path}: PARITY_COVERAGE is for exported fixture oracles only")
    if oracle_path:
        oracle = read_log(oracle_path)
    else:
        oracle = oracle_records(summary.preset, summary.start_break, (summary.start, summary.end),
                                dll_path, options=options)
    fixture_only = oracle[0] == Coverage("fixture")
    if fixture_only:
        expected = oracle[-1]
        if (expected.preset, expected.start_break, expected.options) != (2, "Keep", DEFAULT_OPTIONS):
            raise ValueError("fixture coverage requires preset 2 / Keep / classic algorithms")
        checked = (Event, Winner, Summary)
        if expected.end == ROW_COUNT:
            checked += (Center,)
        tv = [record for record in tv if isinstance(record, checked)]
        if expected.end < ROW_COUNT:
            tv[-1] = summary._replace(centers=-1)
        oracle = oracle[1:]
    else:
        validate_full_oracle(oracle)
    mismatch = compare_records(oracle, tv, tol)
    if mismatch:
        return 1, mismatch
    counts = f"{summary.events} events, {summary.winners} winner rows"
    if not fixture_only or summary.end == ROW_COUNT:
        counts += f", {summary.centers} centers"
    if fixture_only:
        missing = "stroke endpoints, segment endpoints, evidence, snapshots"
        if summary.end < ROW_COUNT:
            missing += ", final centers"
        coverage = f" [fixture subset; unchecked: {missing}]"
    else:
        counts += ", " + ", ".join(
            f"{sum(isinstance(r, kind) for r in oracle)} {label}"
            for kind, label in ((Stroke, "stroke endpoints"), (Segment, "segment endpoints"),
                                (Evidence, "evidence rows"), (Snapshot, "snapshots")))
        coverage = ""
    profile = "" if options == DEFAULT_OPTIONS else f", {'/'.join(options.log_fields())}"
    return 0, (f"PASS {counts} (preset {summary.preset}, {summary.start_break}{profile}, "
               f"SSE {summary.start}:{summary.end}, price tolerance {tol}){coverage}")


def self_test():
    rows = list(fixture_rows(sse_series()))
    assert len(rows) == ROW_COUNT and all(math.isfinite(v) for row in rows for v in row)
    chunks = encode_chunks(rows)
    decoded = [tuple(map(float, row.split(","))) for chunk in chunks for row in chunk.split(";")]
    assert len(chunks) == 32 and decoded == rows
    events, centers = read_directed_fixture()
    assert (len(centers), len(events)) == (16, 68)
    assert events[:2] == [Event(294, 0, 293, 3, Decimal("3153.21")),
                          Event(309, 1, 293, 3, Decimal("3153.21"))]
    span = (0, ROW_COUNT)
    subset = oracle_records(2, "Keep", span, dll_path=None)
    assert subset[0] == Coverage("fixture")
    canonical = subset[1:]
    assert canonical[1] == Winner(294, 3, 0, Decimal("3153.21"), None, 3, 0)
    assert canonical[2] == Winner(295, 0, 0, None, None, 3, 0)
    assert canonical[3] == Winner(296, 0, 0, None, None, 3, 0)
    assert canonical[5] == Winner(309, 0, 0, None, None, 0, 0)
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "harness.pine"
        generate_harness(path, 2, "Keep", span)
        assert not check(path)
        source = path.read_bytes().decode("utf-8")
        production = PRODUCTION.read_bytes().decode("utf-8")
        assert SEAM.sub("", source) == SEAM.sub("", production)
        embedded = re.search(r"parityChunks = array.from\(\r?\n(.*?)\r?\n\)", source, re.DOTALL)[1]
        assert re.findall(r'"([^"]+)"', embedded) == chunks
        assert 'newEngine(false, true, true, "Keep", "strict", "extreme", "none", 0.02, "feature")' in source
        assert "e.step(parityIndex, fixtureTime, h, l, c, v)" in source and "e.audit()" in source
        generate_harness(path, 1, "Revise", (290, 310))
        assert not check(path)
        ranged = path.read_text(encoding="utf-8")
        assert 'newEngine(true, false, false, "Revise", "strict", "extreme", "none", 0.02, "feature")' in ranged
        assert "PARITY_START = 290" in ranged and "PARITY_END = 310" in ranged
        for tag in ("STROKE", "SEGMENT", "EVIDENCE", "SNAP"):
            assert f"PARITY_{tag}|" in ranged
        assert "for ev in e.evidences" in ranged and "paritySpan(ev.e3)" in ranged

        log = Path(tmp) / "tv.csv"
        expected = Path(tmp) / "oracle.txt"

        def write_oracle(records):
            expected.write_text("\n".join(map(format_record, records)) + "\n", encoding="utf-8")

        def write_csv(records):
            with log.open("w", encoding="utf-8", newline="") as stream:
                writer = csv.writer(stream, quoting=csv.QUOTE_ALL)
                writer.writerow(("Time", "Level", "Message"))
                for record in records:
                    writer.writerow(("2026-01-01T00:00:00.000Z", "info", format_record(record)))

        write_csv(canonical)
        passed = compare_log(log, None, 2, PRICE_TOL, dll_path=None)
        assert passed[0] == 0 and "68 events" in passed[1] and "16 centers" in passed[1], passed
        assert "fixture subset" in passed[1]
        write_oracle(subset)
        assert compare_log(log, expected, 2, PRICE_TOL) == passed

        first = canonical[0]
        assert first == events[0]
        modified = [first._replace(origin=292), *canonical[1:]]
        write_csv(modified)
        failed = compare_log(log, expected, 2, PRICE_TOL)
        assert failed[0] == 1 and "first mismatch at record 1, origin" in failed[1], failed
        assert all(marker in failed[1] for marker in ("oracle", "TradingView", "PARITY_EVENT|294|0|293|3"))
        winner_diff = [canonical[0], canonical[1]._replace(buy=2), *canonical[2:]]
        assert "first mismatch at record 2, buy" in compare_records(canonical, winner_diff, PRICE_TOL)
        assert compare_records(canonical, [first._replace(stop=first.stop + PRICE_TOL), *canonical[1:]],
                               PRICE_TOL) is None
        assert "stop" in compare_records(canonical,
                                         [first._replace(stop=first.stop + Decimal("0.016")), *canonical[1:]],
                                         PRICE_TOL)

        if not DEFAULT_DLL.is_file():
            raise ValueError(f"Pine parity self-test requires a v23 DLL at {DEFAULT_DLL}")
        full_keep = oracle_records(2, "Keep", span)
        validate_full_oracle(full_keep)
        for kind, expected_rows in ((Event, events), (Center, centers)):
            mismatch = compare_records(expected_rows, [r for r in full_keep if isinstance(r, kind)], PRICE_TOL)
            assert mismatch is None, mismatch
        keep = oracle_records(2, "Keep", (290, 310))
        snapshots = {r.bar: r for r in keep if isinstance(r, Snapshot)}
        assert list(snapshots) == list(range(290, 310))
        assert snapshots[294].last_center_end == 280 and snapshots[309].last_center_end == 308
        assert compare_records(events[:2], [r for r in keep if isinstance(r, Event)], PRICE_TOL) is None
        write_csv(keep)
        assert compare_log(log, None, 2, PRICE_TOL)[0] == 0
        subset_prefix = compare_log(log, None, 2, PRICE_TOL, dll_path=None)
        assert subset_prefix[0] == 0 and "unchecked:" in subset_prefix[1] and "final centers" in subset_prefix[1]

        revised = oracle_records(2, "Revise", (1970, ROW_COUNT))
        # Restoring evidenceBack preserves the feature span for pivot 1310.
        restored_bar = 1310
        write_oracle(revised)
        write_csv(revised)
        structural_pass = compare_log(log, expected, 2, PRICE_TOL)
        assert structural_pass[0] == 0, structural_pass
        i, evidence = next((i, r) for i, r in enumerate(revised)
                           if isinstance(r, Evidence) and r.pivot_bar == restored_bar)
        # A stale Revise row has no feature span even when its segment endpoint was restored.
        assert evidence.e1_start >= 0
        modified = revised.copy()
        modified[i] = evidence._replace(e1_start=-1)
        write_csv(modified)
        evidence_failure = compare_log(log, expected, 2, PRICE_TOL)
        assert evidence_failure[0] == 1 and f"first mismatch at record {i + 1}, e1_start" in evidence_failure[1]
        assert "PARITY_EVIDENCE|" in evidence_failure[1], evidence_failure

        pine_defaults = DEFAULT_OPTIONS._replace(stroke_rule="new", stroke_endpoint="bounded")
        generate_harness(path, 2, "Revise", span, pine_defaults)
        assert not check(path)
        source = path.read_text(encoding="utf-8")
        assert 'newEngine(false, true, true, "Revise", "new", "bounded", "none", 0.02, "feature")' in source
        assert "BreakReason.heuristic => 6" in source
        assert "PARITY_SUMMARY|2|Revise|0|2038|{0}|{1}|{2}|new|bounded|none|0.02|feature" in source
        default_replay = oracle_records(2, "Revise", span, options=pine_defaults)
        for kind, count in ((Stroke, 150), (Segment, 13), (Center, 13), (Event, 56), (Evidence, 12)):
            actual = sum(isinstance(r, kind) for r in default_replay)
            assert actual == count, f"Pine default has {actual} PARITY_{TAGS[kind]} rows, expected {count}"
        write_oracle(default_replay)
        write_csv(default_replay)
        default_pass = compare_log(log, None, 2, PRICE_TOL, start_break="Revise", options=pine_defaults)
        assert default_pass[0] == 0, default_pass[1]
        assert compare_log(log, expected, 2, PRICE_TOL, options=pine_defaults) == default_pass
        try:
            compare_log(log, expected, 2, PRICE_TOL)
        except ValueError as exc:
            assert "summary settings" in str(exc)
        else:
            raise AssertionError("accepted a Pine default log with classic settings")

        heuristic = DEFAULT_OPTIONS._replace(segment_method="heuristic")
        heuristic_replay = oracle_records(2, "Keep", span, options=heuristic)
        reasons = {r.reason for r in heuristic_replay if isinstance(r, Evidence)}
        assert 6 in reasons, reasons
        write_oracle(heuristic_replay)
        write_csv(heuristic_replay)
        assert compare_log(log, expected, 2, PRICE_TOL, options=heuristic)[0] == 0

        log.write_text("[2026-01-01T00:00:00.000Z]: PARITY_ERROR|invariant|309|bad state\n", encoding="utf-8")
        try:
            read_log(log)
        except ValueError as exc:
            assert "runtime failure" in str(exc)
        else:
            raise AssertionError("accepted a Pine invariant failure")
    print(f"Pine parity self-test PASS ({len(rows)} SSE rows, {len(chunks)} chunks, "
          f"{len(centers)} centers, {len(events)} events)")
    print(f"  fixture comparison: {passed[1]}")
    print("  classic preset 2 / Keep (C++ DLL v23): full fixture matches, stop 3153.21 at bars 294 and 309")
    print(f"  event mutation: {failed[1].splitlines()[0]}")
    print(f"  structural comparison (C++ DLL v23): {structural_pass[1]}")
    print(f"  Revise evidence mutation: {evidence_failure[1].splitlines()[0]}")
    print(f"  Pine default (C++ DLL v23, harness static check PASS): {default_pass[1]}")
    print("  Heuristic evidence (C++ DLL v23): reason 6")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--self-test", action="store_true")
    commands = parser.add_subparsers(dest="command")
    generate = commands.add_parser("generate-harness", help="replace the entry seam with an SSE replay")
    export = commands.add_parser("export-oracle", help="write canonical C++ oracle records")
    for command in (generate, export):
        command.add_argument("--preset", type=int, choices=(0, 1, 2), default=2)
        command.add_argument("--start-break", choices=POLICIES, default="Keep")
        command.add_argument("--range", type=replay_range, default=(0, ROW_COUNT),
                             help="emit per-bar records in [START, END), replay [0, END)")
    generate.add_argument("--out", type=Path, default=DEFAULT_HARNESS)
    export.add_argument("--out", type=Path, help="defaults to stdout")
    compare = commands.add_parser("compare", help="compare TradingView Pine Logs with an oracle")
    compare.add_argument("tv_log", type=Path)
    compare.add_argument("--oracle", type=Path)
    compare.add_argument("--preset", type=int, choices=(0, 1, 2), default=2, help="require this preset (default: 2)")
    compare.add_argument("--start-break", choices=POLICIES, help="require this policy (default: read the log)")
    compare.add_argument("--price-tol", type=price, default=PRICE_TOL)
    for command in (generate, export, compare):
        command.add_argument("--stroke-rule", choices=STROKE_RULES, default=DEFAULT_OPTIONS.stroke_rule)
        command.add_argument("--stroke-endpoint", choices=STROKE_ENDPOINTS, default=DEFAULT_OPTIONS.stroke_endpoint)
        command.add_argument("--stroke-gap", choices=STROKE_GAPS, default=DEFAULT_OPTIONS.stroke_gap)
        command.add_argument("--gap-threshold", type=price, default=DEFAULT_OPTIONS.gap_threshold)
        command.add_argument("--segment-method", choices=SEGMENT_METHODS, default=DEFAULT_OPTIONS.segment_method)
    args = parser.parse_args()
    try:
        if args.self_test:
            self_test()
            return 0
        if args.command is None:
            parser.error("choose a subcommand or --self-test")
        options = ReplayOptions(args.stroke_rule, args.stroke_endpoint, args.stroke_gap,
                                args.gap_threshold, args.segment_method)
        if not 0 < ctypes.c_float(float(options.gap_threshold)).value < 1:
            parser.error("--gap-threshold must be strictly between 0 and 1 in DLL precision")
        if args.command == "generate-harness":
            generate_harness(args.out, args.preset, args.start_break, args.range, options)
            start, end = args.range
            profile = "" if options == DEFAULT_OPTIONS else f", {'/'.join(options.log_fields())}"
            print(f"generated {args.out} (preset {args.preset}, {args.start_break}{profile}, SSE {start}:{end})")
            print("Pine v6 static validation PASS")
        elif args.command == "export-oracle":
            records = oracle_records(args.preset, args.start_break, args.range, options=options)
            output = "\n".join(map(format_record, records)) + "\n"
            if args.out:
                args.out.write_text(output, encoding="utf-8")
            else:
                sys.stdout.write(output)
        elif args.command == "compare":
            if args.price_tol < 0:
                parser.error("--price-tol must be nonnegative")
            code, message = compare_log(args.tv_log, args.oracle, args.preset, args.price_tol,
                                        start_break=args.start_break, options=options)
            print(message)
            return code
    except (AssertionError, RuntimeError, OSError, ValueError, csv.Error) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
