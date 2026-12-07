#!/usr/bin/env python3
"""Static Pine v6 checks for the repository's indicators (standard library only)."""
from __future__ import annotations

import argparse
import ast
import re
import sys
from bisect import bisect_right
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PRODUCTION = ROOT / "pine" / "chan-main.pine"

IDENT = re.compile(r"[A-Za-z_]\w*\Z")
NUMBER = re.compile(r"(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?\Z")
LEX = re.compile(
    r"(?P<string>\"\"\"[\s\S]*?\"\"\"|'''[\s\S]*?'''"
    r"|\"(?:\\[^\n]|[^\"\\\n])*\"|'(?:\\[^\n]|[^'\\\n])*')"
    r"|(?P<comment>//[^\n]*)|(?P<quote>[\"'])"
    r"|(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?"
    r"|#[0-9a-fA-F]{8}\b|#[0-9a-fA-F]{6}\b"
    r"|[A-Za-z_]\w*|=>|:=|[+*/%<>!=\-]=|\S"
)
CLOSE = {"(": ")", "[": "]", "{": "}", "<": ">"}
COLLECTIONS = {"array", "matrix", "map"}
QUALIFIERS = {"const", "input", "simple", "series", "var", "varip"}
# TradingView's plot-count rules include one slot for alertcondition().
# Color arguments can be positional, so keep their argument indices here.
PLOTS = {
    "plot": (1, {"color": 2}),
    "plotshape": (1, {"color": 4, "textcolor": 7}),
    "plotchar": (1, {"color": 4, "textcolor": 7}),
    "plotcandle": (4, {"color": 5, "wickcolor": 6, "bordercolor": 9}),
    "plotbar": (4, {"color": 5}),
    "plotarrow": (1, {"colorup": 2, "colordown": 3}),
    "bgcolor": (1, {}),
    "barcolor": (1, {}),
    "fill": (0, {"color": 2}),
    "alertcondition": (1, {}),
}
LIMITS = {"max_lines_count": "line", "max_boxes_count": "box", "max_labels_count": "label"}
# A drawing layer either receives its cap or bounds its allocation in a helper.
# The feature layer's cap is applied while building its list of spans.
DRAWING_LAYERS = {
    "drawPath": ("line", 3, ("drawPath", "resizeLines", 1)),
    "drawVirtualTail": ("line", 2, ("drawVirtualTail", "resizeLines", 1)),
    "drawCenters": ("box", 2, ("drawCenters", "resizeBoxes", 1)),
    "drawMerged": ("box", 2, ("drawMerged", "resizeBoxes", 1)),
    "drawFeatures": ("box", 2, ("featureRuns", "runs", ">=")),
    "drawFractals": ("label", 2, ("drawFractals", "drawCodes", 3)),
    "drawEigen": ("label", 2, ("drawEigen", "drawCodes", 3)),
    "drawUnfinalized": ("label", 3, ("drawUnfinalized", "resizeLabels", 1)),
    "drawUpgrades": ("label", 3, ("drawUpgrades", "selected", "<")),
}
CONST, INPUT, SIMPLE, SERIES = range(4)
PLOT_QUALIFIERS = {"const": CONST, "input": INPUT, "simple": SIMPLE, "series": SERIES}
NUMERIC = {"int", "float"}
BUILTINS = dict.fromkeys(("open", "high", "low", "close", "volume", "hl2", "hlc3", "ohlc4"), "float")
BUILTINS.update(dict.fromkeys(("bar_index", "last_bar_index", "time", "time_close", "last_bar_time"), "int"))
COMPARISONS = {"==", "!=", "<", "<=", ">", ">="}
BOUNDARY = {",", "=", ":=", "+=", "-=", "*=", "/=", "%=", "=>", "?", ":", "if", "while", "switch", "in"}
LOGICAL = {"and", "or"}
EXPRESSION_OPERATOR = COMPARISONS | LOGICAL | {"+", "-", "*", "/", "%", "?", ":", "."}


@dataclass
class Token:
    value: str
    line: int
    items: list[Token] | None = None

    @property
    def symbol(self):
        return self.value if self.items is None else ""


@dataclass
class Statement:
    indent: int
    tokens: list[Token]
    opens_block: bool


def values(tokens):
    return [token.value for token in tokens]


def split(tokens, separator):
    """Split only at the current delimiter depth."""
    result = [[]]
    for token in tokens:
        if token.symbol == separator:
            result.append([])
        else:
            result[-1].append(token)
    return result


def opens_block(tokens):
    words = values(tokens)
    return (words[-1] == "=>" or words[0] in {"type", "enum", "if", "else", "while", "for", "switch"}
            or any(word in {"if", "switch"} and words[i - 1] in {"=", ":="}
                   for i, word in enumerate(words) if i))


def statements(source, error):
    """Tokenize strings/comments first, then group delimiters and wrapped lines."""
    offsets = [0] + [match.end() for match in re.finditer("\n", source)]
    versions = []
    result = []
    groups = []
    line_tokens = []
    previous_line = 0
    indent = 0

    def finish():
        if not line_tokens:
            return
        if indent % 4:
            previous = result[-1] if result else None
            if previous and indent > previous.indent and (
                    previous.tokens[-1].symbol in EXPRESSION_OPERATOR | {"=", ":=", "not", ","}
                    or line_tokens[0].symbol in EXPRESSION_OPERATOR):
                previous.tokens.extend(line_tokens)
                previous.opens_block = opens_block(previous.tokens)
                return
            error(line_tokens[0].line, "local blocks require 4-space indentation")
        result.append(Statement(indent, line_tokens.copy(), opens_block(line_tokens)))

    for match in LEX.finditer(source):
        line = bisect_right(offsets, match.start())
        value = match[0]
        if match.lastgroup == "comment":
            if re.fullmatch(r"//@version\s*=.*", value) and not source[offsets[line - 1]:match.start()].strip():
                versions.append((line, value.strip()))
            continue
        if match.lastgroup == "quote":
            error(line, "unterminated string literal")
        if line != previous_line and not groups:
            finish()
            line_tokens.clear()
            prefix = source[offsets[line - 1]:match.start()]
            whitespace = re.match(r"[ \t]*", prefix)[0]
            if "\t" in whitespace:
                error(line, "local blocks require 4-space indentation, without tabs")
            indent = len(whitespace.expandtabs(4))
        # A multiline string is one token even when the next token starts on its closing line.
        previous_line = bisect_right(offsets, match.end() - 1)
        siblings = groups[-1].items if groups else line_tokens
        generic = (value == "<" and siblings
                   and (siblings[-1].value in COLLECTIONS
                        or len(siblings) >= 3 and values(siblings[-3:]) in
                        [[name, ".", "new"] for name in COLLECTIONS]))
        if value in {"(", "[", "{"} or generic:
            token = Token(value, line, [])
            siblings.append(token)
            groups.append(token)
        elif value in {")", "]", "}"} or value == ">" and groups and groups[-1].value == "<":
            if not groups or CLOSE[groups[-1].value] != value:
                error(line, f"unmatched delimiter {value}")
            else:
                groups.pop()
        else:
            siblings.append(Token(value, line))
    for group in groups:
        error(group.line, f"unclosed delimiter {group.value}")
    finish()
    return versions, result


def type_name(tokens):
    return "".join(token.value + type_name(token.items) + CLOSE[token.value]
                   if token.items is not None else token.value for token in tokens)


def declaration(tokens):
    """Read a typed declaration or parameter head. Return (name, type)."""
    words = values(tokens)
    while words and words[0] in QUALIFIERS:
        words = words[1:]
        tokens = tokens[1:]
    if not words or not IDENT.fullmatch(words[0]):
        return None
    head = 2 if len(tokens) > 1 and tokens[1].items is not None and words[1] in {"<", "["} else 1
    if len(tokens) != head + 1 or not IDENT.fullmatch(words[-1]):
        return None
    kind = type_name(tokens[:head])
    if kind.endswith("[]"):
        kind = f"array<{kind[:-2]}>"
    return words[-1], kind


@dataclass
class Signature:
    params: list[tuple[str, str | None, bool]]
    method: bool

    def accepts(self, args, dotted):
        params = self.params[1:] if dotted else self.params
        names = [name for name, _, _ in params]
        used = set()
        named = False
        for i, arg in enumerate(args):
            if len(arg) >= 2 and arg[1].symbol == "=":
                named = True
                name = arg[0].value
            elif arg and not named and i < len(names):
                name = names[i]
            else:
                return False
            if name not in names or name in used:
                return False
            used.add(name)
        return all(default or name in used for name, _, default in params)


def signature(tokens):
    method = tokens[0].value == "method"
    start = int(method)
    if (len(tokens) < start + 3 or not IDENT.fullmatch(tokens[start].value)
            or tokens[start + 1].value != "(" or tokens[start + 2].symbol != "=>"
            or tokens[start].value in {"if", "while", "for", "switch"}):
        return None
    params = []
    for arg in arguments(tokens[start + 1]):
        parts = split(arg, "=")
        if not parts[0]:
            continue
        name, kind = declaration(parts[0]) or (parts[0][-1].value, None)
        params.append((name, kind, len(parts) > 1))
    return tokens[start].value, Signature(params, method)


def arguments(group):
    return split(group.items, ",") if group.items else []


def argument(args, name, position):
    for arg in args:
        if values(arg[:2]) == [name, "="]:
            return arg[2:]
    if position < len(args) and (len(args[position]) < 2 or args[position][1].symbol != "="):
        return args[position]
    return []


def element_type(kind):
    if kind and "<" in kind and kind.split("<", 1)[0] in COLLECTIONS:
        return kind[kind.index("<") + 1:-1].split(",")[-1]
    return None


def postfix_start(tokens, end):
    """Find the start of the receiver immediately before end."""
    last = tokens[end - 1]
    start = end - 1
    if last.items is not None and start:
        before = tokens[start - 1]
        if last.value == "(" and before.items is not None and before.value == "<":
            start -= 1
            before = tokens[start - 1]
        if last.value in {"(", "["} and (
                (IDENT.fullmatch(before.value) and before.value not in BOUNDARY | {"not", "and", "or"})
                or before.items is not None):
            start = postfix_start(tokens, start)
    if start >= 2 and tokens[start - 1].symbol == ".":
        start = postfix_start(tokens, start - 1)
    return start


class Checker:
    def __init__(self, source, path, production):
        self.source = source
        self.path = path
        self.production = production
        self.errors = []
        self.versions, self.statements = statements(source, self.error)
        self.types = {}
        self.signatures = {}
        self.scopes = [{}]
        self.constants = {}
        self.routine_bodies = {}
        self.qualifiers = {}
        self.reassigned = {
            token.value for stmt in self.statements
            for token, following in zip(stmt.tokens, stmt.tokens[1:])
            if following.symbol in {":=", "+=", "-=", "*=", "/=", "%="}
        }
        self.plots = []
        self.indicators = []
        self.drawing_calls = []

    def error(self, line, message):
        self.errors.append((line, message))

    def collect_definitions(self):
        current_type = None
        routine_body = None
        for stmt in self.statements:
            tokens = stmt.tokens
            words = values(tokens)
            if stmt.indent == 0:
                routine_body = None
                current_type = words[1] if len(words) == 2 and words[0] == "type" else None
                if current_type:
                    self.types[current_type] = {}
                routine = signature(tokens)
                if routine:
                    name, sig = routine
                    routine_body = self.routine_bodies.setdefault(name, [])
                    routine_body.append(tokens[4 if sig.method else 3:])
                    self.signatures.setdefault(name, []).append(sig)
                    if sig.method and (not sig.params or not sig.params[0][1]):
                        self.error(tokens[0].line, f"method {name} requires an explicitly typed receiver")
                left = split(tokens, "=")[0]
                decl = declaration(left)
                if words[0] == "const" and len(left) < len(tokens):
                    if decl and decl[1] == "int":
                        self.constants[decl[0]] = tokens[len(left) + 1:]
                    elif len(left) == 2 and IDENT.fullmatch(words[1]):
                        self.constants[words[1]] = tokens[len(left) + 1:]
            elif current_type and stmt.indent == 4:
                field = declaration(split(tokens, "=")[0])
                if field:
                    self.types[current_type][field[0]] = field[1]
            elif routine_body is not None:
                routine_body.append(tokens)

    def qualifier(self, tokens):
        """Infer qualifiers for ordinary Pine expressions, allowing for unknown series."""
        qualifiers = [CONST]
        for i, token in enumerate(tokens):
            word = token.value
            if token.items is not None:
                if word == "[":
                    return SERIES
                qualifiers.append(self.qualifier(token.items))
            elif IDENT.fullmatch(word):
                if word in {"and", "or", "not", "true", "false", "na"}:
                    continue
                if i and tokens[i - 1].symbol == ".":
                    continue
                following = tokens[i + 1].symbol if i + 1 < len(tokens) else ""
                if following == "=":
                    continue
                member = tokens[i + 2].value if following == "." and i + 2 < len(tokens) else ""
                if member and word in {"color", "math", "str"}:
                    qualifiers.append(SERIES if member == "from_gradient" else CONST)
                elif word == "input":
                    # The default and options are constants. The result is input-qualified.
                    qualifiers.append(INPUT)
                elif word in {"syminfo", "timeframe", "chart"}:
                    qualifiers.append(SIMPLE)
                elif word not in {"int", "float", "bool", "string", "color"}:
                    qualifiers.append(self.qualifiers.get(word, SERIES))
        return max(qualifiers)

    def plot_slots(self, name, args):
        base, colors = PLOTS[name]
        # plot() also charges input and simple colors. fill() charges series only.
        threshold = SERIES if name == "fill" else INPUT
        return base + sum(self.qualifier(argument(args, field, position)) >= threshold
                          for field, position in colors.items())

    def lookup(self, name):
        for scope in reversed(self.scopes):
            if name in scope:
                return scope[name]
        return BUILTINS.get(name)

    def kind(self, tokens):
        if not tokens:
            return None
        last = tokens[-1]
        words = values(tokens)
        if "?" in words:
            q = words.index("?")
            depth = 1
            for i in range(q + 1, len(tokens)):
                depth += int(words[i] == "?") - int(words[i] == ":")
                if not depth:
                    left, right = self.kind(tokens[q + 1:i]), self.kind(tokens[i + 1:])
                    return left if left == right else "float" if {left, right} == NUMERIC else None
            return None
        if any(word in COMPARISONS | {"and", "or"} and token.items is None
               for word, token in zip(words, tokens)) or words[0] == "not":
            return "bool"
        for operators in ({"+", "-"}, {"*", "/", "%"}):
            indices = [i for i, token in enumerate(tokens) if i and token.symbol in operators
                       and tokens[i - 1].symbol not in {"+", "-", "*", "/", "%"}]
            if indices:
                i = indices[-1]
                left, right = self.kind(tokens[:i]), self.kind(tokens[i + 1:])
                if left in NUMERIC and right in NUMERIC:
                    return "float" if "float" in (left, right) or words[i] == "/" else "int"
                return None
        if words[0] in {"+", "-"}:
            return self.kind(tokens[1:])
        if len(tokens) == 1:
            if last.value == "(":
                return self.kind(last.items)
            if NUMBER.fullmatch(last.value):
                return "int" if last.value.isdecimal() else "float"
            if last.value in {"true", "false"}:
                return "bool"
            if last.value.startswith(("'", '"')):
                return "string"
            return self.lookup(last.value)
        if last.value == "[":
            return self.kind(tokens[:-1])
        if words[-2] == ".":
            if words == ["barstate", ".", last.value]:
                return "bool"
            return self.types.get(self.kind(tokens[:-2]), {}).get(last.value)
        if last.value != "(":
            return None
        if len(tokens) == 2 and words[0] in {"bool", "int", "float", "na", "string"}:
            return "bool" if words[0] == "na" else words[0]
        if len(tokens) == 4 and words[1] == ".":
            if words[2] == "new" and words[0] in self.types:
                return words[0]
            if words[:2] == ["input", "."] and words[2] in {"bool", "int", "float", "string"}:
                return words[2]
        if len(tokens) == 5 and words[0] in COLLECTIONS and words[1:4] == [".", "new", "<"]:
            return words[0] + type_name(tokens[3:4])
        if len(tokens) >= 4 and words[-3] == ".":
            receiver = self.kind(tokens[:-3])
            item = element_type(receiver)
            if item and words[-2] in {"get", "first", "last", "shift", "pop", "remove"}:
                return item
            if item and words[-2] in {"size", "rows", "columns"}:
                return "int"
        return None

    def condition(self, tokens):
        if not tokens:
            return
        for operator in ("or", "and"):
            pieces = split(tokens, operator)
            if len(pieces) > 1 and "?" not in values(tokens):
                for piece in pieces:
                    self.condition(piece)
                return
        if len(tokens) == 1 and tokens[0].value == "(":
            self.condition(tokens[0].items)
        elif tokens[0].value == "not" and "?" not in values(tokens):
            self.condition(tokens[1:])
        elif self.kind(tokens) in NUMERIC:
            self.error(tokens[0].line, "numeric condition requires bool in Pine v6")

    def check_call(self, tokens, i, indent, in_routine):
        name, line = tokens[i].value, tokens[i].line
        args = arguments(tokens[i + 1])
        dotted = i >= 2 and tokens[i - 1].symbol == "."
        if not dotted:
            if name == "indicator":
                self.indicators.append((line, indent, args))
            elif name in {"strategy", "library"}:
                self.error(line, f"{name}() is incompatible with an indicator script")
            if name in PLOTS or name == "hline":
                if indent or in_routine:
                    self.error(line, f"{name}() must be in global scope")
                if name in PLOTS:
                    self.plots.append((line, self.plot_slots(name, args)))
            if name in DRAWING_LAYERS and not in_routine:
                self.drawing_calls.append((line, name, args))
            if name == "alertcondition" and args:
                test = next((arg[2:] for arg in args if values(arg[:2]) == ["condition", "="]), args[0])
                if len(split(test, "=")) == 1:
                    self.condition(test)
            if name in {"na", "nz", "fixnan"} and args:
                for arg in args:
                    parts = split(arg, "=")
                    # 'replacement' is subject to the same v6 type restriction as 'source'.
                    if self.kind(parts[-1]) == "bool":
                        self.error(arg[0].line, f"{name}() does not accept bool in Pine v6")
        signatures = self.signatures.get(name, [])
        if dotted:
            receiver = self.kind(tokens[postfix_start(tokens, i - 1):i - 1])
            other = [sig for sig in signatures if sig.method and sig.params]
            signatures = [sig for sig in other if sig.params[0][1] == receiver]
            if receiver in self.types and not signatures and name != "copy":
                self.error(line, f"method {name} has no receiver overload for {receiver}")
            elif receiver in NUMERIC | {"bool", "string"} and other and not signatures:
                self.error(line, f"method {name} has no receiver overload for {receiver}")
        elif signatures:
            names = {sig.params[0][0] for sig in signatures if sig.method and sig.params}
            receiver = next((arg[2:] for arg in args if len(arg) >= 3 and arg[1].symbol == "="
                             and arg[0].value in names), args[0] if args else [])
            kind = self.kind(receiver)
            compatible = [sig for sig in signatures if not sig.method or not sig.params or
                          not kind or sig.params[0][1] == kind]
            if not compatible:
                self.error(line, f"method {name} has no receiver overload for {kind}")
                return
            signatures = compatible
        if signatures and not any(sig.accepts(args, dotted) for sig in signatures):
            self.error(line, f"{name}() argument arity or names do not match its declaration")

    def check_expression(self, tokens, indent, in_routine=False):
        for i, token in enumerate(tokens):
            if token.items is not None:
                self.check_expression(token.items, indent, in_routine)
            if i + 1 >= len(tokens):
                continue
            following = tokens[i + 1].value
            if following == "(" and IDENT.fullmatch(token.value):
                self.check_call(tokens, i, indent, in_routine)
            if following == "[" and i >= 2 and tokens[i - 1].symbol == ".":
                base = self.kind(tokens[postfix_start(tokens, i - 1):i - 1])
                if token.value in self.types.get(base, {}):
                    self.error(token.line, "direct UDT field history indexing is invalid in Pine v6")
            if following == "?":
                start = i
                while start >= 0 and tokens[start].symbol not in BOUNDARY:
                    start -= 1
                self.condition(tokens[start + 1:i + 1])
            if token.symbol in LOGICAL:
                start, end = i - 1, i + 1
                while start >= 0 and tokens[start].symbol not in BOUNDARY | LOGICAL:
                    start -= 1
                while end < len(tokens) and tokens[end].symbol not in BOUNDARY | LOGICAL:
                    end += 1
                self.condition(tokens[start + 1:i])
                self.condition(tokens[i + 1:end])

    def check_statements(self):
        stack = []
        previous = None
        for stmt in self.statements:
            indent, tokens = stmt.indent, stmt.tokens
            line, words = tokens[0].line, values(tokens)
            while stack and indent <= stack[-1][0]:
                stack.pop()
                self.scopes.pop()
            if indent and (not stack or indent != stack[-1][0] + 4):
                self.error(line, "local blocks require exactly one 4-space indent per level")
            if previous and previous.opens_block and indent <= previous.indent:
                self.error(previous.tokens[0].line, "expected a 4-space indented block")
            if words[0] == "import" and self.production:
                self.error(line, "external import is forbidden in production")
            routine = signature(tokens)
            in_routine = bool(routine) or any(kind == "routine" for _, kind, _ in stack)
            if in_routine:
                for token in tokens:
                    if token.symbol in {"var", "varip"}:
                        self.error(token.line, f"hidden {token.value} persistence inside a function or method")
            for i, word in enumerate(words):
                if word in {"if", "while"}:
                    self.condition(tokens[i + 1:])
                    break
            if (stack and stack[-1][1] == "switch" and "=>" in words and words[0] != "=>"):
                self.condition(tokens[:words.index("=>")])
            if routine:
                _, sig = routine
                body = tokens[4 if sig.method else 3:]
                local = {param: kind for param, kind, _ in sig.params}
                self.scopes.append(local)
                self.check_expression(body, indent, in_routine)
                self.scopes.pop()
            else:
                local = {}
                self.check_expression(tokens, indent, in_routine)
                left = split(tokens, "=")[0]
                if words[0] == "for":
                    if "in" in words:
                        i = words.index("in")
                        target = tokens[1]
                        collection = self.kind(tokens[i + 1:])
                        item = element_type(collection)
                        if target.value == "[":
                            names = values(target.items)
                            if len(names) == 3:
                                key = (collection[4:].split(",", 1)[0]
                                       if collection and collection.startswith("map<") else "int")
                                local = {names[0]: key, names[2]: item}
                        else:
                            local = {target.value: item}
                    elif "=" in words and len(words) >= 3:
                        local = {words[1]: "int"}
                elif not stack or stack[-1][1] != "type":
                    decl = declaration(left)
                    lhs = [token.value for token in left if token.value not in QUALIFIERS]
                    name = decl[0] if decl else lhs[0] if len(lhs) == 1 and IDENT.fullmatch(lhs[0]) else None
                    if not indent and name and len(left) < len(tokens):
                        qualifier = max((PLOT_QUALIFIERS.get(word, CONST) for word in values(left)), default=CONST)
                        if name in self.reassigned:
                            qualifier = SERIES
                        self.qualifiers[name] = max(qualifier, self.qualifier(tokens[len(left) + 1:]))
                    if decl:
                        self.scopes[-1][decl[0]] = decl[1]
                    elif name and len(left) < len(tokens):
                        self.scopes[-1][name] = self.kind(tokens[len(left) + 1:])
            if stmt.opens_block:
                block = "routine" if routine else words[0]
                if "switch" in words and words[-1] == "switch":
                    block = "switch"
                elif block == "switch":
                    block = "switch value"
                stack.append((indent, block, line))
                self.scopes.append(local)
            previous = stmt
        if previous and previous.opens_block:
            self.error(previous.tokens[0].line, "expected a 4-space indented block")

    def integer_constant(self, tokens, seen=frozenset()):
        # Only literal integer arithmetic and this file's const int declarations.
        try:
            node = ast.parse("".join(type_name([token]) for token in tokens), mode="eval").body
        except (SyntaxError, ValueError):
            return None

        def evaluate(node):
            if isinstance(node, ast.Constant) and type(node.value) is int:
                return node.value
            if isinstance(node, ast.Name) and node.id in self.constants and node.id not in seen:
                return self.integer_constant(self.constants[node.id], seen | {node.id})
            if isinstance(node, ast.UnaryOp) and isinstance(node.op, (ast.UAdd, ast.USub)):
                value = evaluate(node.operand)
                return None if value is None else (-value if isinstance(node.op, ast.USub) else value)
            if isinstance(node, ast.BinOp):
                a, b = evaluate(node.left), evaluate(node.right)
                if a is None or b is None:
                    return None
                if isinstance(node.op, ast.Add):
                    return a + b
                if isinstance(node.op, ast.Sub):
                    return a - b
                if isinstance(node.op, ast.Mult):
                    return a * b
                if isinstance(node.op, ast.Mod) and b:
                    return a % b
            return None

        return evaluate(node)

    def upper_bound(self, tokens, bindings=None):
        if bindings and len(tokens) == 1 and tokens[0].value in bindings:
            return bindings[tokens[0].value]
        constant = self.integer_constant(tokens)
        if constant is not None:
            return constant
        conditional = split(tokens, "?")
        if len(conditional) == 2:
            branches = split(conditional[1], ":")
            if len(branches) == 2:
                bounds = [self.upper_bound(branch, bindings) for branch in branches]
                return max(bounds) if None not in bounds else None
        if len(tokens) == 4 and values(tokens[:2]) == ["math", "."] and tokens[3].value == "(":
            operation = tokens[2].value
            bounds = [self.upper_bound(arg, bindings) for arg in arguments(tokens[3])]
            if operation == "min":
                return min((bound for bound in bounds if bound is not None), default=None)
            if operation == "max" and bounds and None not in bounds:
                return max(bounds)
        return None

    def drawing_cap(self, source, args):
        routine, site, position = source
        bindings = None
        if routine == "drawPath":
            bindings = {"budget": self.upper_bound(argument(args, "budget", 4))}
        body = self.routine_bodies.get(routine, [])
        for tokens in body:
            words = values(tokens)
            if isinstance(position, int) and words[:2] == [site, "("]:
                params = arguments(tokens[1])
                bound = argument(params, "budget" if site == "drawCodes" else "count", position)
                if values(bound) == ["count"]:
                    bound = next((stmt[3:] for stmt in body if values(stmt[:3]) == ["int", "count", "="]), [])
                return self.upper_bound(bound, bindings)
            if isinstance(position, str):
                for i in range(len(words) - 4):
                    if words[i:i + 5] == [site, ".", "size", "(", position]:
                        return self.upper_bound(tokens[i + 5:])
        return None

    def check_drawing_pools(self, limits):
        pools = {kind: {} for kind in LIMITS.values()}
        for line, name, args in self.drawing_calls:
            kind, receiver, source = DRAWING_LAYERS[name]
            ids = argument(args, "ids", receiver)
            cap = self.drawing_cap(source, args)
            if len(ids) != 1 or not IDENT.fullmatch(ids[0].value) or cap is None or cap < 0:
                self.error(line, f"cannot resolve {kind} pool cap for {name}()")
                continue
            # A repeated resize of the same pool can reach its largest call-site cap.
            pool = ids[0].value
            pools[kind][pool] = max(pools[kind].get(pool, (0, 0)), (cap, line))
        for limit, kind in LIMITS.items():
            if not pools[kind]:
                continue
            total = sum(cap for cap, _ in pools[kind].values())
            allowed = min(500, limits.get(limit, 50))
            if total > allowed:
                line = max(line for _, line in pools[kind].values())
                self.error(line, f"{kind} pool caps sum to {total}, above {limit}={allowed}")

    def check_limits(self):
        if len(self.indicators) != 1:
            line = self.indicators[1][0] if len(self.indicators) > 1 else 1
            self.error(line, f"expected exactly one indicator declaration, found {len(self.indicators)}")
        limits = {}
        for line, indent, args in self.indicators:
            named = {arg[0].value: arg[2:] for arg in args if len(arg) >= 2 and arg[1].symbol == "="}
            if indent or values(named.get("overlay", [])) != ["true"]:
                self.error(line, "indicator must be global with overlay=true")
            for name in LIMITS:
                if name in named:
                    value = self.integer_constant(named[name])
                    if value is None or not 1 <= value <= 500:
                        self.error(line, f"{name} must be an integer constant from 1 to 500")
                    else:
                        limits[name] = value
        total = sum(slots for _, slots in self.plots)
        if total > 64:
            used = 0
            for line, slots in self.plots:
                used += slots
                if used > 64:
                    self.error(line, f"static plot/alert budget exceeds 64 ({total} plot counts)")
                    break
        self.check_drawing_pools(limits)

    def run(self):
        if len(self.versions) != 1 or not re.fullmatch(r"//@version\s*=\s*6", self.versions[0][1]):
            self.error(self.versions[0][0] if self.versions else 1, "expected exactly one //@version=6 directive")
        self.collect_definitions()
        self.check_statements()
        self.check_limits()
        return [f"{self.path}:{line}: {message}" for line, message in sorted(set(self.errors))]


def validate(source, path, *, production=False):
    return Checker(source, path, production).run()


def check(path):
    try:
        return validate(path.read_text(encoding="utf-8-sig"), path, production=path.resolve() == PRODUCTION)
    except (OSError, UnicodeError) as exc:
        return [f"{path}:1: {exc}"]


def self_test():
    header = '//@version=6\nindicator("test // [ ]", overlay = true)\n'
    definitions = """type Sample
    bool flag
    float price
method touch(Sample this, int n = 1) =>
    this.price + n
f(int x, float y = 1.0) =>
    x + y
Sample obj = Sample.new(true, close)
int count = 2
bool flag = true
"""
    positive = definitions + """float p = (obj[1]).price
array<float> a = array.new<float>()
array<float> old = a[1]
matrix<float> m = matrix.new<float>(1, 1, p)
float stored = m.get(0, 0)
float y = f(
    1,
        // misleading: if 1
    y = 2.0
)
float z = count > 0 ?
  obj.touch(n=2) : 0
if bool(count)
    bool count = true
    if count
        a.push(p)
if flag and
   true
    a.push(p)
plot(a.get(0))
"""
    failures = {
        "if count\n    plot(1)\n": "numeric condition",
        "if 1\n    plot(1)\n": "numeric condition",
        "x = (count + 1) ? 1 : 0\n": "numeric condition",
        "if flag and count\n    plot(1)\n": "numeric condition",
        "if flag\n    plotshape(flag)\n": "plotshape() must be in global scope",
        "for i = 0 to 1\n    bgcolor(color.red)\n": "bgcolor() must be in global scope",
        'bad() => alertcondition(flag)\n': "alertcondition() must be in global scope",
        "bool combined = count and flag\n": "numeric condition",
        "while -2.5\n    break\n": "numeric condition",
        "alertcondition(condition=count)\n": "numeric condition",
        "x = na(flag)\n": "na() does not accept bool",
        "x = nz(source=(obj.flag))\n": "nz() does not accept bool",
        "x = fixnan(flag[1])\n": "fixnan() does not accept bool",
        "x = obj.price[1]\n": "direct UDT field history",
        "array<Sample> samples = array.new<Sample>()\nx = samples.get(0).price[1]\n": "UDT field history",
        "inner() =>\n    if flag\n        varip int x = 0\n    0\n": "hidden varip",
        "method bad(Sample this) =>\n    var int x = 0\n    x\n": "hidden var",
        "x = obj.touch(1, 2)\n": "argument arity",
        "x = obj.touch(bogus=1)\n": "argument arity",
        "x = count.touch()\n": "receiver overload",
        "x = f(y=1)\n": "argument arity",
        "x = f(1, x=2)\n": "argument arity",
        "if flag\n      x = 1\n": "4-space indent",
        "if flag\n    x = 1\n      y = 2\n": "4-space indent",
        "if flag\n\tx = 1\n": "without tabs",
        "plot(1\n": "unclosed delimiter",
        "import vendor/library/1\n": "external import",
    }
    assert not validate(header + positive, "positive.pine"), validate(header + positive, "positive.pine")
    for broken, diagnostic in failures.items():
        errors = validate(header + definitions + broken, "broken.pine", production=True)
        assert any(diagnostic in error for error in errors), (broken, errors)
    for source, diagnostic in (
        (header.replace("version=6", "version=5"), "//@version=6"),
        (header + 'indicator("duplicate", overlay=true)\n', "exactly one indicator"),
        (header + 'strategy("duplicate", overlay=true)\n', "incompatible with an indicator"),
        (header.replace("overlay = true", "overlay = false"), "overlay=true"),
        (header.replace("overlay = true", "overlay = true, max_boxes_count=501"), "max_boxes_count"),
    ):
        assert any(diagnostic in error for error in validate(source, "broken.pine")), source
    def plot_count(source):
        checker = Checker(source, "plot-budget.pine", production=False)
        checker.run()
        return sum(slots for _, slots in checker.plots)

    plots = header + """const color fixed = color.new(#123456, 40)
color dynamic = close > open ? fixed : na
base = plot(close, color=fixed)
other = plot(open, "open", dynamic)
plotshape(true, "", shape.circle, location.top, dynamic, 0, "", dynamic)
plotchar(true, "", "x", location.top, fixed, textcolor=dynamic)
plotbar(open, high, low, close, "", dynamic)
plotcandle(open, high, low, close, "", dynamic, dynamic, true, 100, dynamic)
bgcolor(dynamic)
fill(base, other, fixed)
fill(base, other, dynamic)
alertcondition(close > open)
"""
    assert not validate(plots, "plot-budget.pine")
    assert plot_count(plots) == 23

    production = PRODUCTION.read_text(encoding="utf-8-sig")
    candle = "plotcandle(open, high, low, close, color=tint, wickcolor=tint, bordercolor=tint)\n"
    extra = "\ncolor tint = close > open ? color.red : color.green\n" + candle * 7
    assert not validate(production + extra + "plot(close)\n" * 4, "at-limit.pine")
    production_failures = (
        (production + extra + candle, "67 plot counts"),
        (production.replace("STROKE_LINE_CAP = 320", "STROKE_LINE_CAP = 500"), "line pool caps sum to 661"),
        (production.replace("strokeLines, STROKE_LINE_CAP", "strokeLines, 500"), "line pool caps sum to 661"),
        (production.replace("math.min(budget, p.size()", "math.min(500, p.size()"), "line pool caps sum to 1001"),
        (production.replace("max_lines_count=500", "max_lines_count=480"), "line pool caps sum to 481"),
        (production.replace("max_boxes_count=500", "max_boxes_count=479"), "box pool caps sum to 480"),
        (production.replace("max_labels_count=500", "max_labels_count=439"), "label pool caps sum to 440"),
    )
    for source, diagnostic in production_failures:
        errors = validate(source, "broken-production.pine", production=True)
        assert any(diagnostic in error for error in errors), (diagnostic, errors)
    errors = check(PRODUCTION)
    assert not errors, "\n".join(errors)
    print(f"Pine checker self-test PASS ({len(failures) + 5 + len(production_failures)} negative cases and production)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("paths", nargs="*", type=Path)
    args = parser.parse_args()
    if args.self_test:
        try:
            self_test()
        except AssertionError as exc:
            print(f"Pine checker self-test FAIL: {exc}", file=sys.stderr)
            return 1
        if not args.paths:
            return 0
    paths = args.paths or sorted((ROOT / "pine").glob("*.pine"))
    if not paths:
        print(f"{ROOT / 'pine'}:1: no .pine files found", file=sys.stderr)
        return 1
    errors = [error for path in paths for error in check(path)]
    for error in errors:
        print(error, file=sys.stderr)
    print(f"checked {len(paths)} Pine v6 file(s), {len(errors)} error(s)")
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
