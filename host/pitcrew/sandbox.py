"""
Static sandbox for model-written controller bodies.

The body must be a straight-line subset of C:
  - declarations of float/int locals, assignments, arithmetic, comparisons, if/else, ?:, return
  - reads of s->x, s->xd, s->th, s->thd; reads/writes of mem[0]..mem[7] (constant index only)
  - calls only to a short list of pure math functions
Rejected: loops, goto, pointers/addresses, preprocessor, strings, any other identifier or call.

No loops means the worst-case execution time is bounded by the code length, which is the
property a 1 kHz control loop needs. This check is the first gate; QNX process isolation, the
300 us budget and the ghost lap are the next ones.

check() reports up to three violations at once, so the model gets useful feedback.
"""
import re
import textwrap

MAX_CHARS = 3000
MAX_LINES = 60
MAX_REPORTED = 3

ALLOWED_CALLS = {"fabsf", "sinf", "cosf", "tanhf", "sqrtf", "fminf", "fmaxf", "copysignf", "clampf"}
ALLOWED_NAMES = {"s", "dt", "mem", "F_MAX"} | ALLOWED_CALLS
STATE_FIELDS = {"x", "xd", "th", "thd"}
KEYWORDS_OK = {"float", "int", "const", "if", "else", "return"}
KEYWORDS_BAD = {
    "for", "while", "do", "goto", "asm", "__asm__", "static", "extern", "volatile", "register",
    "struct", "union", "enum", "typedef", "sizeof", "switch", "case", "break", "continue",
    "void", "char", "double", "long", "short", "unsigned", "signed", "auto", "inline",
}
BAD_CHARS = {"#": "preprocessor directive", '"': "string literal", "'": "character literal",
             "&": "address/bitwise operator", "|": "bitwise operator", "^": "bitwise operator",
             "~": "bitwise operator"}
ASSIGN_OPS = ("=", "+=", "-=", "*=", "/=")

TOKEN = re.compile(r"""
    (?P<ws>\s+)
  | (?P<comment>//[^\n]*|/\*.*?\*/)
  | (?P<pp>\#[^\n]*)
  | (?P<str>"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*')
  | (?P<num>(?:\d+\.\d*|\.\d+|\d+)(?:[eE][+-]?\d+)?[fF]?)
  | (?P<id>[A-Za-z_]\w*)
  | (?P<op>->|<=|>=|==|!=|&&|\|\||\+=|-=|\*=|/=|[-+*/%<>=!?:;,(){}\[\]])
  | (?P<bad>.)
""", re.VERBOSE | re.DOTALL)


class SandboxError(Exception):
    pass


def tokenize(src):
    out = []
    for m in TOKEN.finditer(src):
        kind = m.lastgroup
        if kind in ("ws", "comment"):
            continue
        out.append((kind, m.group(), m.start()))
    return out


def line_of(src, pos):
    return src.count("\n", 0, pos) + 1


def _tok(toks, i):
    return toks[i][1] if 0 <= i < len(toks) else ""


def _collect_declared(toks):
    """Names introduced by 'float a = ..., b;' or 'int n;' (not pointers)."""
    declared = set()
    for i, (kind, val, _) in enumerate(toks):
        if val not in ("float", "int"):
            continue
        j, depth = i + 1, 0
        while j < len(toks) and not (toks[j][1] == ";" and depth == 0):
            t = toks[j][1]
            depth += t == "("
            depth -= t == ")"
            if depth == 0 and toks[j][0] == "id" and _tok(toks, j - 1) in ("float", "int", "const", ","):
                declared.add(t)
            j += 1
    return declared


def violations(body):
    """All rule violations in the body, in source order."""
    if len(body) > MAX_CHARS:
        return [f"too long ({len(body)} chars, max {MAX_CHARS})"]
    if body.count("\n") + 1 > MAX_LINES:
        return [f"too many lines (max {MAX_LINES})"]
    toks = tokenize(body)
    declared = _collect_declared(toks)
    errs = []

    def bad(msg):
        if msg not in errs:
            errs.append(msg)

    depth = 0
    for i, (kind, val, pos) in enumerate(toks):
        ln = line_of(body, pos)
        prev, nxt = _tok(toks, i - 1), _tok(toks, i + 1)
        # a '}' that would close the function body lets code escape to file scope: refuse it
        if val == "{":
            depth += 1
        elif val == "}":
            depth -= 1
            if depth < 0:
                bad(f"line {ln}: '}}' closes the function body (code must stay inside ai_compute)")
                depth = 0
                continue
        if kind == "pp":
            bad(f"line {ln}: preprocessor directive not allowed")
            continue
        if kind == "str":
            bad(f"line {ln}: string or character literal not allowed")
            continue
        if kind == "bad":
            bad(f"line {ln}: {BAD_CHARS.get(val, f'character {val!r}')} not allowed")
            continue
        if kind == "op" and val == "->":
            if prev != "s" or nxt not in STATE_FIELDS:
                bad(f"line {ln}: only s->x, s->xd, s->th, s->thd may be read")
            elif _tok(toks, i + 2) in ASSIGN_OPS:
                bad(f"line {ln}: the sensor state is read-only")
            continue
        if kind == "op" and val == "[":
            idx = toks[i + 1] if i + 1 < len(toks) else None
            if prev != "mem" or idx is None or idx[0] != "num" or _tok(toks, i + 2) != "]":
                bad(f"line {ln}: only mem[<constant>] indexing is allowed")
            elif not re.fullmatch(r"[0-7]", idx[1]):
                bad(f"line {ln}: mem index must be 0..7")
            continue
        if kind != "id":
            continue
        if val in KEYWORDS_BAD:
            bad(f"line {ln}: '{val}' not allowed (no loops, types or storage classes)")
            continue
        if val in KEYWORDS_OK:
            if val in ("float", "int", "const") and nxt == "*":
                bad(f"line {ln}: pointer declarations not allowed")
            continue
        if prev == "->":
            continue                                   # field name, checked at '->'
        if nxt == "(" and val not in ALLOWED_CALLS:
            bad(f"line {ln}: call to '{val}' not allowed")
            continue
        if val == "mem" and nxt != "[":
            bad(f"line {ln}: 'mem' may only be indexed")
            continue
        if val == "s" and nxt != "->":
            bad(f"line {ln}: 's' may only be used as s->field")
            continue
        if val not in ALLOWED_NAMES and val not in declared:
            bad(f"line {ln}: unknown identifier '{val}'")

    if not any(t[1] == "return" for t in toks):
        bad("no return statement")
    if body.count("{") != body.count("}") or body.count("(") != body.count(")"):
        bad("unbalanced braces or parentheses")
    return errs


def check(body):
    """Return None if the body is acceptable, else raise SandboxError listing the violations."""
    errs = violations(body)
    if errs:
        more = f" (+{len(errs) - MAX_REPORTED} more)" if len(errs) > MAX_REPORTED else ""
        raise SandboxError("; ".join(errs[:MAX_REPORTED]) + more)
    return None


def extract_body(text):
    """Pull the function body out of a model answer (```c block, or a full function)."""
    m = re.search(r"```(?:c|C|cpp)?\s*\n(.*?)```", text, re.DOTALL)
    code = m.group(1) if m else text
    # if the model wrote a whole function, keep what is between the outermost braces
    fm = re.search(r"\bai_compute\s*\([^)]*\)\s*\{", code)
    if fm:
        depth, start = 0, fm.end()
        for k in range(fm.end() - 1, len(code)):
            if code[k] == "{":
                depth += 1
            elif code[k] == "}":
                depth -= 1
                if depth == 0:
                    code = code[start:k]
                    break
    code = textwrap.dedent(code.strip("\n").expandtabs(4))
    return textwrap.indent(code, "    ").rstrip()
