#!/usr/bin/env python3
"""ファームウェアのコーディングルール（firmware_codingrule.md）の自動チェック。

  python3 scripts/check_style.py src/app/banner_job.c
  python3 scripts/check_style.py --all          # 一括適用のとき（いまは多数出る）

見るもの:
  - タブ、行末の空白、80 桁を超える行（`style:allow-long-line` で例外にできる）
  - 1 行に 1 文（`if (x) return;`、`a = 1; b = 2;`）
  - 関数・制御文の開き括弧、`} else {`、`} while`
  - 演算の括弧（firmware_codingrule.md §5）:
      二項・三項・代入・単項の結果を括弧で囲む
      代入の右辺・return・case・初期化子は式全体をさらに 1 組囲む
      if/while/switch/for の条件、引数、添字、sizeof は構文の括弧を式全体に使う
      演算のない式、単項だけの式の二重の括弧は認めない
      #if とマクロの本体は対象外

見ないもの（レビューで見る）:
  - 命名、typedef の使い方、コメントの質、エラー処理の正しさ、並行処理の設計
  - アセンブリ、C++、third_party、生成物
  - マクロの本体と #if の条件（規約で対象外）

この検査器は C の式を独自に解析する。複雑な宣言・GNU 拡張・マクロの展開までは
扱わないので、解析できなかった式は黙って飛ばす（--verbose で表示）。確実に
見つけたいときは、対象を絞ってレビューと併用する。
"""
from __future__ import annotations

import argparse
import os
import re
import sys
import unicodedata
from dataclasses import dataclass, field
from typing import Iterable, Optional

# ---------------------------------------------------------------------------
# トークン
# ---------------------------------------------------------------------------

@dataclass
class Token:
    kind: str                  # id / num / str / char / op / punct
    text: str
    line: int
    col: int
    index: int = 0


ASSIGN_OPS = {
    '=', '+=', '-=', '*=', '/=', '%=', '<<=', '>>=', '&=', '^=', '|=',
}
UNARY_PREFIX = {'+', '-', '!', '~', '*', '&', '++', '--'}
BINARY_PREC = {
    '||': 1,
    '&&': 2,
    '|': 3,
    '^': 4,
    '&': 5,
    '==': 6, '!=': 6,
    '<': 7, '<=': 7, '>': 7, '>=': 7,
    '<<': 8, '>>': 8,
    '+': 9, '-': 9,
    '*': 10, '/': 10, '%': 10,
}
TYPE_START = {
    'const', 'volatile', 'restrict', '_Atomic', 'signed', 'unsigned',
    'short', 'long', 'int', 'char', 'float', 'double', 'void', '_Bool',
    'struct', 'union', 'enum', 'typeof', '__typeof__', '__typeof',
    '_Complex', '_Imaginary',
}
KNOWN_TYPES = {
    'size_t', 'ssize_t', 'ptrdiff_t', 'intptr_t', 'uintptr_t', 'bool',
    'va_list', 'FILE',
    'mrb_value', 'mrb_int', 'mrb_float', 'mrb_bool', 'mrb_sym',
    'sgx_value_t', 'sgx_addr_t',
}
DECL_START = TYPE_START | {
    'static', 'extern', 'inline', 'register', 'auto', 'typedef',
    '_Static_assert', '_Alignas', '_Thread_local',
}
FUNC_LIKE_EXCLUDE = {
    'if', 'for', 'while', 'switch', 'sizeof', '_Alignof', '_Static_assert',
    'typeof', '__typeof__', '__typeof', 'defined', 'return',
    '__attribute__', '__declspec', 'asm', '__asm__', '__asm',
}
BAD_TYPE_TOKENS = {
    '+', '-', '=', '?', ':', ';', '{', '}', '/', '%', '!', '~', '&&', '||',
    '==', '!=', '<=', '>=', '<<', '>>', '+=', '-=', '*=', '/=', '%=', '<<=',
    '>>=', '&=', '^=', '|=', '^', '|', '.', '->',
}
MULTI_OPS = [
    '>>=', '<<=', '...', '->', '++', '--', '&&', '||', '<=', '>=', '==', '!=',
    '+=', '-=', '*=', '/=', '%=', '&=', '|=', '^=', '<<', '>>', '##',
]
NUM_RE = re.compile(
    r'(?:0[xX][0-9a-fA-F]+|0[bB][01]+|'
    r'(?:\d+\.\d*|\.\d+|\d+)(?:[eE][+-]?\d+)?)(?:[uUlLfF]*|'
    r'[uUlL]*[fF])?'
)


def tokenize(text: str) -> list[Token]:
    """コメント・文字列・文字リテラル・プリプロセッサ行を避けてトークンにする。"""
    out: list[Token] = []
    i, n = 0, len(text)
    line, col = 1, 1
    line_start = True          # 行の先頭（空白だけ）にいるか

    def emit(kind: str, s: str, ln: int, cl: int) -> None:
        out.append(Token(kind, s, ln, cl, len(out)))

    while i < n:
        ch = text[i]

        if ch == '\n':
            i += 1
            line += 1
            col = 1
            line_start = True
            continue
        if ch in ' \t\r':
            i += 1
            col += 1
            continue

        # プリプロセッサ行（継続行も含む）
        if ch == '#' and line_start:
            while i < n:
                if text[i] == '\\' and i + 1 < n and text[i + 1] == '\n':
                    i += 2
                    line += 1
                    col = 1
                    continue
                if text[i] == '\n':
                    i += 1
                    line += 1
                    col = 1
                    line_start = True
                    break
                i += 1
                col += 1
            continue

        line_start = False

        # 行コメント
        if ch == '/' and i + 1 < n and text[i + 1] == '/':
            i += 2
            col += 2
            while i < n and text[i] != '\n':
                i += 1
                col += 1
            continue

        # ブロックコメント
        if ch == '/' and i + 1 < n and text[i + 1] == '*':
            i += 2
            col += 2
            while i < n:
                if text[i] == '*' and i + 1 < n and text[i + 1] == '/':
                    i += 2
                    col += 2
                    break
                if text[i] == '\n':
                    i += 1
                    line += 1
                    col = 1
                else:
                    i += 1
                    col += 1
            continue

        # 文字列
        if ch == '"':
            ln, cl = line, col
            j = i
            i += 1
            col += 1
            while i < n:
                if text[i] == '\\' and i + 1 < n:
                    if text[i + 1] == '\n':
                        i += 2
                        line += 1
                        col = 1
                    else:
                        i += 2
                        col += 2
                    continue
                if text[i] == '"':
                    i += 1
                    col += 1
                    break
                if text[i] == '\n':
                    # 壊れた文字列。行をまたがない
                    break
                i += 1
                col += 1
            emit('str', text[j:i], ln, cl)
            continue

        # 文字リテラル
        if ch == "'":
            ln, cl = line, col
            j = i
            i += 1
            col += 1
            while i < n:
                if text[i] == '\\' and i + 1 < n:
                    i += 2
                    col += 2
                    continue
                if text[i] == "'":
                    i += 1
                    col += 1
                    break
                if text[i] == '\n':
                    break
                i += 1
                col += 1
            emit('char', text[j:i], ln, cl)
            continue

        # 識別子
        if ch.isalpha() or ch == '_' or ch == '$':
            j = i
            i += 1
            col += 1
            while i < n and (text[i].isalnum() or text[i] in '_$'):
                i += 1
                col += 1
            emit('id', text[j:i], line, col - (i - j))
            continue

        # 数値
        m = NUM_RE.match(text, i)
        if m and (ch.isdigit() or (ch == '.' and i + 1 < n and text[i + 1].isdigit())):
            s = m.group(0)
            emit('num', s, line, col)
            i += len(s)
            col += len(s)
            continue

        # 複数文字の演算子
        for op in MULTI_OPS:
            if text.startswith(op, i):
                emit('op', op, line, col)
                i += len(op)
                col += len(op)
                break
        else:
            kind = 'punct' if ch in '(){}[];,.:?' else 'op'
            emit(kind, ch, line, col)
            i += 1
            col += 1

    return out


def display_width(s: str) -> int:
    """端末の桁数（全角は 2 桁）で数える。"""
    return sum(2 if unicodedata.east_asian_width(ch) in 'WF' else 1 for ch in s)


def build_matches(tokens: list[Token]) -> dict[int, int]:
    """括弧の対応を返す。対応しない括弧は入らない。"""
    match: dict[int, int] = {}
    stacks: dict[str, list[int]] = {'(': [], '[': [], '{': []}
    pairs = {')': '(', ']': '[', '}': '{'}
    for t in tokens:
        if t.text in stacks:
            stacks[t.text].append(t.index)
        elif t.text in pairs:
            st = stacks[pairs[t.text]]
            if st:
                j = st.pop()
                match[j] = t.index
                match[t.index] = j
    return match


# ---------------------------------------------------------------------------
# 式の解析
# ---------------------------------------------------------------------------

class ParseError(Exception):
    pass


@dataclass
class Node:
    kind: str
    token: Token
    children: list['Node'] = field(default_factory=list)
    op: str = ''
    value: str = ''
    direct_parens: int = 0
    postfix: bool = False
    syntax_paren: bool = False
    start_i: int = -1
    end_i: int = -1

    @property
    def line(self) -> int:
        return self.token.line

    @property
    def col(self) -> int:
        return self.token.col


class Parser:
    def __init__(self, tokens: list[Token], start: int, end: int):
        self.tokens = tokens
        self.i = start
        self.end = end

    def make(self, kind: str, token: Token, children=None, **kw) -> 'Node':
        n = Node(kind, token, children or [], **kw)
        n.end_i = self.i - 1
        return n

    def peek(self, k: int = 0) -> Optional[Token]:
        j = self.i + k
        return self.tokens[j] if j < self.end else None

    def text(self, k: int = 0) -> str:
        t = self.peek(k)
        return t.text if t else ''

    def next(self) -> Token:
        t = self.peek()
        if t is None:
            raise ParseError('式が途中で終わった')
        self.i += 1
        return t

    def expect(self, s: str) -> Token:
        t = self.next()
        if t.text != s:
            raise ParseError(f'{s} があるはずが {t.text}')
        return t

    def at_end(self) -> bool:
        return self.i >= self.end

    # --- 式 ---

    def parse_full(self) -> Node:
        node = self.parse_expression()
        if self.i != self.end:
            raise ParseError(f'式の後に {self.text()} が残った')
        return node

    def parse_expression(self) -> Node:
        return self.parse_comma()

    def parse_comma(self) -> Node:
        node = self.parse_assignment()
        while self.text() == ',':
            op = self.next()
            right = self.parse_assignment()
            node = self.make('comma', op, [node, right], op=',')
        return node

    def parse_assignment(self) -> Node:
        left = self.parse_ternary()
        if self.text() in ASSIGN_OPS:
            op = self.next()
            right = self.parse_assignment()
            return self.make('assign', op, [left, right], op=op.text)
        return left

    def parse_ternary(self) -> Node:
        cond = self.parse_binary(1)
        if self.text() == '?':
            op = self.next()
            true = self.parse_expression()
            self.expect(':')
            false = self.parse_assignment()
            return self.make('ternary', op, [cond, true, false], op='?:')
        return cond

    def parse_binary(self, min_prec: int) -> Node:
        left = self.parse_cast()
        while True:
            t = self.peek()
            if t is None:
                break
            prec = BINARY_PREC.get(t.text)
            if prec is None or prec < min_prec:
                break
            op = self.next()
            right = self.parse_binary(prec + 1)
            left = self.make('binary', op, [left, right], op=op.text)
        return left

    def parse_cast(self) -> Node:
        if self.text() == '(' and self.is_cast_ahead():
            start = self.peek()
            assert start is not None
            type_text = self.consume_type_paren()
            if self.text() == '{':
                init = self.parse_initializer()
                return self.make('compound', start, [init], value=type_text)
            operand = self.parse_cast()
            return self.make('cast', start, [operand], value=type_text)
        return self.parse_unary()

    def parse_unary(self) -> Node:
        t = self.peek()
        if t is None:
            raise ParseError('式がない')
        if t.text in UNARY_PREFIX:
            op = self.next()
            operand = self.parse_cast()
            # -1、-ENOMEM のような符号付きの定数はリテラルとして扱う
            if op.text in ('+', '-') and (
                operand.kind == 'num'
                or (operand.kind == 'id' and operand.value.isupper())
            ):
                return self.make('literal', op, [operand], op=op.text)
            return self.make('unary', op, [operand], op=op.text)
        if t.text in ('sizeof', '_Alignof'):
            return self.parse_sizeof()
        return self.parse_postfix()

    def parse_sizeof(self) -> Node:
        kw = self.next()
        if self.text() == '(':
            save = self.i
            try:
                type_text = self.consume_type_paren()
                if self.text() != '{':
                    return self.make('sizeof', kw, [], value=type_text, syntax_paren=True)
            except ParseError:
                pass
            self.i = save
            self.expect('(')
            operand = self.parse_expression()
            self.expect(')')
            return self.make('sizeof', kw, [operand], syntax_paren=True)
        operand = self.parse_unary()
        return self.make('sizeof', kw, [operand], syntax_paren=False)

    def parse_postfix(self) -> Node:
        node = self.parse_primary()
        while True:
            t = self.peek()
            if t is None:
                break
            if t.text == '(':
                open_tok = self.next()
                args: list[Node] = []
                if self.text() != ')':
                    while True:
                        args.append(self.parse_assignment())
                        if self.text() == ',':
                            self.next()
                            continue
                        break
                self.expect(')')
                node = self.make('call', open_tok, [node] + args, op='call')
            elif t.text == '[':
                open_tok = self.next()
                idx = self.parse_expression()
                self.expect(']')
                node = self.make('subscript', open_tok, [node, idx], op='[]')
            elif t.text in ('.', '->'):
                op = self.next()
                name = self.next()
                if name.kind != 'id':
                    raise ParseError('メンバー名がない')
                node = self.make('member', op, [node], op=op.text, value=name.text)
            elif t.text in ('++', '--'):
                op = self.next()
                node = self.make('unary', op, [node], op=op.text, postfix=True)
            else:
                break
        return node

    def parse_primary(self) -> Node:
        t = self.peek()
        if t is None:
            raise ParseError('式がない')
        if t.text == '(':
            open_tok = self.next()
            expr = self.parse_expression()
            self.expect(')')
            expr.direct_parens += 1
            return self.make('paren', open_tok, [expr], syntax_paren=True)
        if t.kind in ('id', 'num', 'str', 'char'):
            self.next()
            return self.make(t.kind, t, value=t.text)
        raise ParseError(f'式に使えない {t.text}')

    def parse_initializer(self) -> Node:
        if self.text() != '{':
            return self.parse_assignment()
        open_tok = self.next()
        elems: list[Node] = []
        while self.text() != '}' and not self.at_end():
            if self.text() == '.':
                dot = self.next()
                name = self.next()
                if name.kind != 'id':
                    raise ParseError('指定子の名前がない')
                self.expect('=')
                value = self.parse_initializer()
                elems.append(self.make('designator', dot, [value], value='.' + name.text))
            elif self.text() == '[':
                br = self.next()
                idx = self.parse_expression()
                self.expect(']')
                self.expect('=')
                value = self.parse_initializer()
                elems.append(self.make('designator', br, [idx, value], value='[]'))
            else:
                elems.append(self.parse_initializer())
            if self.text() == ',':
                self.next()
                continue
            break
        self.expect('}')
        return self.make('initlist', open_tok, elems)

    # --- 型（キャスト・sizeof 用）---

    def looks_like_type_start(self, t: Optional[Token]) -> bool:
        if t is None or t.kind != 'id':
            return False
        return (
            t.text in TYPE_START
            or t.text in KNOWN_TYPES
            or t.text.endswith('_t')
        )

    def consume_type_paren(self) -> str:
        """'(' から対応する ')' までを型として読む。"""
        self.expect('(')
        if not self.looks_like_type_start(self.peek()):
            raise ParseError('型ではない')
        depth = 1
        parts: list[str] = []
        while not self.at_end():
            t = self.next()
            if t.text == '(':
                depth += 1
            elif t.text == ')':
                depth -= 1
                if depth == 0:
                    return ''.join(parts)
            elif t.text in BAD_TYPE_TOKENS:
                raise ParseError(f'型に使えない {t.text}')
            parts.append(t.text)
        raise ParseError('型の括弧が閉じていない')

    def starts_expression(self, t: Optional[Token]) -> bool:
        if t is None:
            return False
        if t.kind in ('id', 'num', 'str', 'char'):
            return True
        return t.text in {
            '(', '{', 'sizeof', '_Alignof', '+', '-', '!', '~', '*', '&',
            '++', '--',
        }

    def is_cast_ahead(self) -> bool:
        """'(' の所で、キャスト（型）の先読みをする。"""
        save = self.i
        try:
            self.consume_type_paren()
            ok = self.starts_expression(self.peek())
        except ParseError:
            ok = False
        self.i = save
        return ok


# ---------------------------------------------------------------------------
# 検査
# ---------------------------------------------------------------------------

@dataclass
class Issue:
    path: str
    line: int
    col: int
    rule: str
    message: str

    def key(self) -> tuple:
        return (self.path, self.line, self.col, self.rule)



def set_spans(n: 'Node') -> None:
    for c in n.children:
        set_spans(c)
    if n.kind in ('binary', 'assign', 'ternary', 'comma', 'call', 'subscript', 'member'):
        n.start_i = n.children[0].start_i
    elif n.kind == 'unary':
        n.start_i = n.children[0].start_i if n.postfix else n.token.index
    else:
        n.start_i = n.token.index


class Checker:
    def __init__(self, path: str, text: str, max_line: int, verbose: bool):
        self.path = path
        self.text = text
        self.lines = text.splitlines()
        self.max_line = max_line
        self.verbose = verbose
        self.tokens = tokenize(text)
        self.match = build_matches(self.tokens)
        self.issues: list[Issue] = []
        self.issue_keys: set[tuple] = set()
        self.covered: set[int] = set()
        self.notes: list[str] = []
        self.fixes: list[tuple[Node, str]] = []

    # --- 記録 ---

    def add(self, line: int, col: int, rule: str, message: str) -> None:
        issue = Issue(self.path, line, col, rule, message)
        k = issue.key()
        if k in self.issue_keys:
            return
        self.issue_keys.add(k)
        self.issues.append(issue)

    def note(self, msg: str) -> None:
        if self.verbose:
            self.notes.append(msg)

    def parse_expr(self, start: int, end: int, ctx: str) -> Optional[Node]:
        if start >= end:
            return None
        p = Parser(self.tokens, start, end)
        try:
            node = p.parse_full()
        except ParseError as e:
            self.note(f'{self.tokens[start].line}: 式を読めなかった ({e})')
            return None
        set_spans(node)
        self.check_root(node, ctx)
        for i in range(start, end):
            self.covered.add(i)
        return node

    def parse_init(self, start: int, end: int, ctx: str) -> Optional[Node]:
        if start >= end:
            return None
        p = Parser(self.tokens, start, end)
        try:
            node = p.parse_initializer()
            if p.i != p.end:
                raise ParseError(f'初期化子の後に {p.text()} が残った')
        except ParseError as e:
            self.note(f'{self.tokens[start].line}: 初期化子を読めなかった ({e})')
            return None
        set_spans(node)
        self.check_root(node, ctx)
        for i in range(start, end):
            self.covered.add(i)
        return node

    # --- 木の検査 ---

    def check_root(self, node: Node, ctx: str) -> None:
        self.check_node(node)
        self.check_root_context(node, ctx)

    def check_node(self, node: Node) -> None:
        if node.kind in ('binary', 'ternary', 'assign', 'unary'):
            if node.direct_parens == 0:
                self.add(
                    node.line, node.col, 'paren.op',
                    '演算結果を括弧で囲む（§5.3）'
                    + (f': `{node.op}`' if node.op else ''),
                )
                self.fixes.append((node, 'op'))

        if node.kind == 'assign':
            self.check_node(node.children[0])
            self.check_root(node.children[1], 'whole')
        elif node.kind == 'call':
            self.check_node(node.children[0])
            for arg in node.children[1:]:
                self.check_root(arg, 'arg')
        elif node.kind == 'subscript':
            self.check_node(node.children[0])
            self.check_root(node.children[1], 'index')
        elif node.kind == 'cast':
            self.check_root(node.children[0], 'cast')
        elif node.kind == 'sizeof':
            if node.children:
                self.check_sizeof_operand(node.children[0])
        elif node.kind == 'initlist':
            for elem in node.children:
                self.check_root(elem, 'whole')
        elif node.kind == 'compound':
            for elem in node.children:
                self.check_node(elem)
        elif node.kind == 'designator':
            if node.value == '[]':
                self.check_root(node.children[0], 'index')
                self.check_root(node.children[1], 'whole')
            else:
                self.check_root(node.children[0], 'whole')
        else:
            for child in node.children:
                self.check_node(child)

    def check_sizeof_operand(self, node: Node) -> None:
        # sizeof(*p) は sizeof の括弧を単項の括弧として使える（§5.7）。
        if node.kind == 'unary' and node.direct_parens == 0:
            for child in node.children:
                self.check_node(child)
            return
        self.check_root(node, 'sizeof')

    def check_root_context(self, node: Node, ctx: str) -> None:
        layers = 0
        inner = node
        while inner.kind == 'paren':
            layers += 1
            inner = inner.children[0]

        if inner.kind in ('binary', 'ternary', 'assign'):
            if inner.direct_parens == 0:
                return
            if ctx == 'whole':
                if layers < 2:
                    self.add(
                        inner.line, inner.col, 'paren.whole',
                        '式全体をさらに 1 組囲む（§5.4）: 代入の右辺・return・case・初期化子',
                    )
                    self.fixes.append((inner, 'whole'))
            elif ctx in ('syntax', 'arg', 'index', 'expr'):
                if layers != 1:
                    self.add(
                        inner.line, inner.col, 'paren.extra',
                        'この場所では式全体の括弧を重ねない（§5.4）',
                    )
            elif ctx == 'sizeof':
                if layers < 1:
                    self.add(
                        inner.line, inner.col, 'paren.op',
                        'sizeof のオペランドの演算を括弧で囲む（§5.7）',
                    )
            elif ctx == 'cast':
                if layers < 1:
                    self.add(
                        inner.line, inner.col, 'paren.op',
                        'キャストのオペランドの演算を括弧で囲む（§5.7）',
                    )

        elif inner.kind == 'unary':
            if inner.direct_parens == 0:
                return
            if ctx == 'whole':
                if layers != 1:
                    self.add(
                        inner.line, inner.col, 'paren.extra',
                        '単項演算子だけの式を二重に囲まない（§5.4）',
                    )
            elif ctx in ('syntax', 'arg', 'index', 'expr'):
                if layers != 1:
                    self.add(
                        inner.line, inner.col, 'paren.extra',
                        '単項演算子だけの式を二重に囲まない（§5.4）',
                    )
            elif ctx == 'sizeof':
                if layers != 0:
                    self.add(
                        inner.line, inner.col, 'paren.extra',
                        'sizeof の単項演算子は sizeof の括弧で囲む（§5.7）',
                    )
            elif ctx == 'cast':
                if layers != 1:
                    self.add(
                        inner.line, inner.col, 'paren.extra',
                        '単項演算子を二重に囲まない（§5.7）',
                    )

        elif inner.kind in ('id', 'num', 'str', 'char', 'literal'):
            if layers != 0:
                self.add(
                    inner.line, inner.col, 'paren.none',
                    '演算のない式に括弧を付けない（§5.4）',
                )

    # --- 行の検査 ---

    def check_lines(self) -> None:
        for idx, line in enumerate(self.lines, 1):
            if '\t' in line:
                self.add(idx, line.index('\t') + 1, 'style.tab',
                         'タブを使わない（§3.1）')
            if line != line.rstrip(' \t\r'):
                self.add(idx, len(line.rstrip(' \t\r')) + 1, 'style.trailing',
                         '行末に空白を残さない（§3.4）')
            allow_long = (
                'style:allow-long-line' in line
                or (idx >= 2 and 'style:allow-long-line' in self.lines[idx - 2])
            )
            if (display_width(line) > self.max_line
                    and not allow_long
                    and 'http://' not in line
                    and 'https://' not in line):
                self.add(idx, self.max_line + 1, 'style.long',
                         f'1 行は {self.max_line} 桁を目標にする（§3.2）')

    # --- 括弧・制御文の検査 ---

    def check_control_and_statements(self) -> None:
        toks = self.tokens
        # 制御文の条件を読む
        for i, t in enumerate(toks):
            if t.text in ('if', 'while', 'switch'):
                open_i = i + 1
                if open_i >= len(toks) or toks[open_i].text != '(':
                    continue
                close_i = self.match.get(open_i)
                if close_i is None:
                    continue
                self.parse_expr(open_i + 1, close_i, 'syntax')
                for j in range(open_i, close_i + 1):
                    self.covered.add(j)

            elif t.text == 'for':
                open_i = i + 1
                if open_i >= len(toks) or toks[open_i].text != '(':
                    continue
                close_i = self.match.get(open_i)
                if close_i is None:
                    continue
                parts = self.split_top_level(open_i + 1, close_i, ';')
                for a, b in parts:
                    if a >= b:
                        continue
                    if self.is_for_decl(a, b):
                        eq = self.find_top_level(a, b, {'='}, stop_at_close=True)
                        if eq is not None:
                            self.parse_rhs(eq, b, 'syntax')
                        for j in range(a, b):
                            self.covered.add(j)
                        continue
                    node = self.parse_expr(a, b, 'syntax')
                    if node is None:
                        # 宣言の初期化子（int i = 0 など）を拾う
                        for eq in self.find_all_top_level(a, b, ASSIGN_OPS):
                            self.parse_rhs(eq, b, 'syntax')
                for j in range(open_i, close_i + 1):
                    self.covered.add(j)

            elif t.text == 'return':
                end_i = self.find_top_level(i + 1, len(toks), {';'}, stop_at_close=True)
                if end_i is not None:
                    self.parse_expr(i + 1, end_i, 'whole')
                    # 終わりの ; は covered にしない（同じ行の次の文を見つけるため）
                    for j in range(i, end_i):
                        self.covered.add(j)

            elif t.text == 'case':
                end_i = self.find_top_level(i + 1, len(toks), {':'}, stop_at_close=True)
                if end_i is not None:
                    self.parse_expr(i + 1, end_i, 'whole')
                    for j in range(i, end_i + 1):
                        self.covered.add(j)

            elif t.text == '_Static_assert':
                open_i = i + 1
                if open_i >= len(toks) or toks[open_i].text != '(':
                    continue
                close_i = self.match.get(open_i)
                if close_i is None:
                    continue
                comma = self.find_top_level(open_i + 1, close_i, {','}, stop_at_close=True)
                end_i = comma if comma is not None else close_i
                self.parse_expr(open_i + 1, end_i, 'syntax')
                for j in range(open_i, close_i + 1):
                    self.covered.add(j)

        # 代入の右辺
        for i, t in enumerate(toks):
            if t.text in ASSIGN_OPS and i not in self.covered:
                rhs_start = i + 1
                if rhs_start >= len(toks):
                    continue
                if toks[rhs_start].text == '{':
                    close_i = self.match.get(rhs_start)
                    if close_i is not None:
                        self.parse_init(rhs_start, close_i + 1, 'whole')
                        for j in range(rhs_start, close_i + 1):
                            self.covered.add(j)
                    continue
                end_i = self.find_expr_end(rhs_start)
                self.parse_expr(rhs_start, end_i, 'whole')
                for j in range(rhs_start, end_i):
                    self.covered.add(j)

        # 単独の関数呼び出しの引数（文の頭に制限しない。宣言は読めなければ飛ばす）
        for i, t in enumerate(toks):
            if t.kind != 'id' or t.text in FUNC_LIKE_EXCLUDE:
                continue
            if i + 1 >= len(toks) or toks[i + 1].text != '(':
                continue
            if i in self.covered:
                continue
            close_i = self.match.get(i + 1)
            if close_i is None:
                continue
            if self.is_decl_statement(i) or self.looks_like_decl_call(i, close_i):
                continue
            args = self.split_top_level(i + 2, close_i, ',')
            ok = True
            for a, b in args:
                if a >= b:
                    continue
                if self.parse_expr(a, b, 'arg') is None:
                    ok = False
            if ok:
                for j in range(i, close_i + 1):
                    self.covered.add(j)

        # 単独の配列の添字（宣言の [N] は前の型で見分ける）
        for i, t in enumerate(toks):
            if t.text != '[' or i in self.covered:
                continue
            close_i = self.match.get(i)
            if close_i is None:
                continue
            # int a[N + 1] / foo_t a[N + 1] / struct foo a[N + 1] は宣言なので飛ばす
            if self.is_decl_statement(i):
                continue
            self.parse_expr(i + 1, close_i, 'index')
            for j in range(i, close_i + 1):
                self.covered.add(j)

        # 1 行 1 文（制御文の本体が同じ行）
        for i, t in enumerate(toks):
            if t.text not in ('if', 'for', 'while', 'switch', 'do', 'else'):
                continue
            if t.text == 'while' and self.is_braced_do_while(i):
                continue
            if t.text == 'else':
                nxt = toks[i + 1] if i + 1 < len(toks) else None
                if nxt and nxt.text == 'if':
                    continue
                if nxt and nxt.line == t.line and nxt.text not in ('{', ';'):
                    self.add(t.line, t.col, 'style.one_line',
                             '1 行に 1 文だけ書く（§3.3）')
                continue
            if t.text == 'do':
                nxt = toks[i + 1] if i + 1 < len(toks) else None
                if nxt and nxt.line == t.line and nxt.text not in ('{', ';'):
                    self.add(t.line, t.col, 'style.one_line',
                             '1 行に 1 文だけ書く（§3.3）')
                continue
            open_i = i + 1
            if open_i >= len(toks) or toks[open_i].text != '(':
                continue
            close_i = self.match.get(open_i)
            if close_i is None:
                continue
            nxt = toks[close_i + 1] if close_i + 1 < len(toks) else None
            if nxt and nxt.line == toks[close_i].line and nxt.text not in ('{', ';'):
                self.add(t.line, t.col, 'style.one_line',
                         '1 行に 1 文だけ書く（§3.3）')

        # 1 行に複数の文（for の ; は covered で飛ばす）
        for i, t in enumerate(toks):
            if t.text != ';' or i in self.covered:
                continue
            nxt = toks[i + 1] if i + 1 < len(toks) else None
            if nxt and nxt.line == t.line and nxt.text not in ('}', ';'):
                self.add(t.line, t.col, 'style.multi_stmt',
                         '1 行に 1 文だけ書く（§3.3）')

        # 中括弧の位置
        for i, t in enumerate(toks):
            if t.text == '{':
                prev = toks[i - 1] if i > 0 else None
                if prev and prev.text in (')', 'else', 'do') and prev.line != t.line:
                    self.add(t.line, t.col, 'style.brace',
                             '開き括弧は同じ行に置く（§3.5）')
            elif t.text == 'else':
                prev = toks[i - 1] if i > 0 else None
                if prev and prev.text == '}' and prev.line != t.line:
                    # for / while の本体を閉じる } の後ろの else は、if の } ではない
                    # （2026-12-01。sh_cmds.c の if (lng) for (...) { } else など）
                    open_i = self.match.get(prev.index)
                    if open_i and open_i > 0 and self.tokens[open_i - 1].text == ')':
                        q = self.match.get(open_i - 1)
                        if (q is not None and q > 0
                                and self.tokens[q - 1].text in ('for', 'while')):
                            continue
                    # #if / #endif をまたぐ else は 1 行にできない（2026-12-01）
                    if any(self.lines[k - 1].lstrip().startswith('#')
                           for k in range(prev.line + 1, t.line)):
                        continue
                    self.add(t.line, t.col, 'style.else',
                             '`} else {` は同じ行に置く（§3.5）')
            elif t.text == 'while':
                prev = toks[i - 1] if i > 0 else None
                if prev and prev.text == '}' and prev.line != t.line:
                    open_i = self.match.get(i - 1)
                    if open_i is not None and open_i > 0 and toks[open_i - 1].text == 'do':
                        self.add(t.line, t.col, 'style.while',
                                 '`} while` は同じ行に置く（§3.5）')

    # --- 位置の補助 ---

    def is_braced_do_while(self, i: int) -> bool:
        """while が do { ... } while の while か。"""
        if i <= 0 or self.tokens[i - 1].text != '}':
            return False
        open_i = self.match.get(i - 1)
        return (open_i is not None and open_i > 0
                and self.tokens[open_i - 1].text == 'do')

    def statement_start(self, i: int) -> int:
        """i のトークンが属する文の先頭を返す（後ろ向きに ; { } : を探す）。"""
        toks = self.tokens
        j = i - 1
        depth = 0
        while j >= 0:
            s = toks[j].text
            if s in (')', ']'):
                depth += 1
            elif s == '}':
                if depth == 0:
                    return j + 1
                depth -= 1
            elif s in ('(', '['):
                if depth > 0:
                    depth -= 1
            elif s == '{':
                if depth == 0:
                    return j + 1
                depth -= 1
            elif depth == 0 and s in (';', ':'):
                return j + 1
            j -= 1
        return 0

    def is_decl_statement(self, i: int) -> bool:
        """i のトークンが宣言・制御文・ラベルの側にあるか。"""
        start = self.statement_start(i)
        if start >= len(self.tokens):
            return False
        first = self.tokens[start]
        if first.text in DECL_START:
            return True
        if first.text in KNOWN_TYPES:
            return True
        if first.kind == 'id' and first.text.endswith('_t'):
            return True
        if first.text in ('__attribute__', '__declspec', 'asm', '__asm__', '__asm'):
            return True
        return False

    def looks_like_decl_call(self, name_i: int, close_i: int) -> bool:
        """関数の宣言・定義・関数ポインタの typedef を、呼び出しと間違えない。"""
        toks = self.tokens
        prev = toks[name_i - 1] if name_i > 0 else None
        if prev is not None:
            if (prev.text in DECL_START or prev.text in ('*', '&')
                    or prev.text in KNOWN_TYPES
                    or (prev.kind == 'id' and prev.text.endswith('_t'))):
                return True
        for a, b in self.split_top_level(name_i + 2, close_i, ','):
            if a >= b:
                continue
            first = toks[a]
            second = toks[a + 1] if a + 1 < b else None
            is_type = (
                first.text in TYPE_START
                or first.text in KNOWN_TYPES
                or (first.kind == 'id' and first.text.endswith('_t'))
            )
            if is_type and second is not None and (
                second.kind == 'id' or second.text in ('*', 'const', 'volatile')
            ):
                return True
        return False

    def split_top_level(self, start: int, end: int, sep: str) -> list[tuple[int, int]]:
        out = []
        depth = 0
        part = start
        for i in range(start, end):
            s = self.tokens[i].text
            if s in ('(', '[', '{'):
                depth += 1
            elif s in (')', ']', '}'):
                depth -= 1
            elif s == sep and depth == 0:
                out.append((part, i))
                part = i + 1
        out.append((part, end))
        return out

    def find_top_level(self, start: int, end: int, wanted: set[str],
                       stop_at_close: bool = False) -> Optional[int]:
        depth = 0
        for i in range(start, min(end, len(self.tokens))):
            s = self.tokens[i].text
            if s in ('(', '[', '{'):
                depth += 1
            elif s in (')', ']', '}'):
                if depth == 0 and stop_at_close:
                    return None
                depth -= 1
            elif depth == 0 and s in wanted:
                return i
        return None

    def find_all_top_level(self, start: int, end: int,
                           wanted: set[str]) -> list[int]:
        out: list[int] = []
        depth = 0
        for i in range(start, min(end, len(self.tokens))):
            s = self.tokens[i].text
            if s in ('(', '[', '{'):
                depth += 1
            elif s in (')', ']', '}'):
                depth -= 1
            elif depth == 0 and s in wanted:
                out.append(i)
        return out

    def find_expr_end(self, start: int) -> int:
        depth = 0
        for i in range(start, len(self.tokens)):
            s = self.tokens[i].text
            if s in ('(', '[', '{'):
                depth += 1
            elif s in (')', ']', '}'):
                if depth == 0:
                    return i
                depth -= 1
            elif depth == 0 and s in (';', ','):
                return i
        return len(self.tokens)

    def is_for_decl(self, a: int, b: int) -> bool:
        """for の初期化の節が宣言か（`for (Node *a = args; ...)`）。

        宣言の左側は式ではないので、括弧の規則の対象にしない。型で始まる
        節（`void (**f)(void)`・`size_t i`・`Node *a`・`my_t *p`）を宣言と
        見る。`i = 0` のような代入式は宣言と見ない。
        """
        eq = self.find_top_level(a, b, {'='}, stop_at_close=True)
        if eq is None:
            return False
        left = self.tokens[a:eq]
        if not left:
            return False
        first = left[0]
        if (first.text in TYPE_START or first.text in KNOWN_TYPES
                or (first.kind == 'id' and first.text.endswith('_t'))):
            return True
        if (len(left) >= 2 and first.kind == 'id'
                and first.text[:1].isupper()
                and (left[1].text == '*' or left[1].kind == 'id')):
            return True
        return False

    def parse_rhs(self, eq_i: int, end: int, ctx: str) -> None:
        start = eq_i + 1
        if start >= end:
            return
        if self.tokens[start].text == '{':
            close_i = self.match.get(start)
            if close_i is not None and close_i < end:
                self.parse_init(start, close_i + 1, ctx)
                for j in range(start, close_i + 1):
                    self.covered.add(j)
            return
        e = self.find_expr_end(start)
        if e > end:
            e = end
        self.parse_expr(start, e, ctx)
        for j in range(start, e):
            self.covered.add(j)

    # --- 実行 ---

    def run(self) -> list[Issue]:
        self.check_lines()
        self.check_control_and_statements()
        self.issues.sort(key=lambda x: (x.line, x.col, x.rule))
        return self.issues


# ---------------------------------------------------------------------------
# ファイルの選択
# ---------------------------------------------------------------------------

DEFAULT_DIRS = ['src', 'apps', 'sdk/sgx']
SKIP_DIRS = {
    '.git', 'third_party', 'build', 'build-t021', 'build14', 'build_analyze',
    'build_dbg', 'build_diag', 'build_gcc14', 'build_host_arc',
    'build_host_ruby', 'build_micropython', 'build_mrb', 'build_mrb_o2',
    'build_mrbc', 'build_mruby', 'build_noaud', 'build_nofb', 'GERBER',
    'docs', 'images', 'resources', 'samples',
}


def is_source(path: str) -> bool:
    return path.endswith(('.c', '.h'))


def iter_files(paths: Iterable[str]) -> Iterable[str]:
    seen = set()
    for p in paths:
        if os.path.isfile(p):
            if is_source(p) and p not in seen:
                seen.add(p)
                yield p
            continue
        if not os.path.isdir(p):
            continue
        for root, dirs, files in os.walk(p):
            dirs[:] = [d for d in dirs if d not in SKIP_DIRS]
            # src/basic/build/gen のような生成物
            if '/build/' in root.replace(os.sep, '/') or '/gen/' in root.replace(os.sep, '/'):
                dirs[:] = []
                continue
            for f in files:
                if not is_source(f):
                    continue
                q = os.path.join(root, f)
                if q not in seen:
                    seen.add(q)
                    yield q


def main() -> int:
    ap = argparse.ArgumentParser(
        description='ファームウェアのコーディングルールを機械的に検査する。'
    )
    ap.add_argument('paths', nargs='*', help='ファイルまたはディレクトリ')
    ap.add_argument('--all', action='store_true',
                    help='src/・apps/・sdk/sgx/ をまとめて検査する（一括適用のとき）')
    ap.add_argument('--max-line', type=int, default=80,
                    help='1 行の上限（既定 80）')
    ap.add_argument('--quiet', action='store_true', help='まとめだけ出す')
    ap.add_argument('--verbose', action='store_true', help='解析できなかった式も出す')
    a = ap.parse_args()

    if not a.paths and not a.all:
        ap.print_usage(sys.stderr)
        print('ファイルか --all を指定してください（既存コードはまだ規約に合っていません）',
              file=sys.stderr)
        return 2

    paths = list(a.paths)
    if a.all:
        if paths:
            print('--all とファイルの指定は同時に使えません', file=sys.stderr)
            return 2
        paths = DEFAULT_DIRS

    files = list(iter_files(paths))
    if not files:
        print('対象の .c / .h が見つかりません', file=sys.stderr)
        return 2

    all_issues: list[Issue] = []
    notes = 0
    for path in files:
        try:
            with open(path, encoding='utf-8', errors='replace') as f:
                text = f.read()
        except OSError as e:
            print(f'{path}: 読めない: {e}', file=sys.stderr)
            return 2
        chk = Checker(path, text, a.max_line, a.verbose)
        issues = chk.run()
        notes += len(chk.notes)
        all_issues.extend(issues)
        if not a.quiet:
            for issue in issues:
                print(f'{issue.path}:{issue.line}:{issue.col}: '
                      f'{issue.rule}: {issue.message}')
            if a.verbose:
                for n in chk.notes:
                    print(f'{path}: note: {n}')

    if not a.quiet:
        print()
    print(f'{len(files)} ファイル、{len(all_issues)} 件')
    if a.verbose and notes:
        print(f'（読めなかった式: {notes} 件）')
    return 1 if all_issues else 0


if __name__ == '__main__':
    sys.exit(main())
