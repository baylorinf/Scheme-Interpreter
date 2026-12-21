"""Black-box checks for the first Reader milestone; no OJ submission."""
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
CASES = [
    ("signed decimal and int limits",
     "0 +23 -17 -2147483648 2147483647", "0\n23\n-17\n-2147483648\n2147483647\n"),
    ("multiple datums", "42\n-1 99\n", "42\n-1\n99\n"),
    ("symbols and signs", "+ - alpha.beta foo@1 ...", "+\n-\nalpha.beta\nfoo@1\n...\n"),
    ("boolean literals", "#t #f", "#t\n#f\n"),
    ("nested list", "()(a (b c) d)", "()\n(a (b c) d)\n"),
    ("dotted tail", "(a b . c) (a . (b c))", "(a b . c)\n(a b c)\n"),
    ("quote expansion", "'x '(a (1 2)) ''x", "(quote x)\n(quote (a (1 2)))\n(quote (quote x))\n"),
    ("comments and EOF", "; ignore\n(a ; wait\n b) ; no newline", "(a b)\n"),
    ("Reader does not evaluate", "(+ 2 3)", "(+ 2 3)\n"),
    ("empty stream", "", "ERROR\n"),
    ("unterminated list", "(a (b c)", "ERROR\n"),
    ("stray close", ")", "ERROR\n"),
    ("quote without datum", "'", "ERROR\n"),
    ("bad dotted tails", "(a . b c)", "ERROR\n"),
    ("dot without head", "(. a)", "ERROR\n"),
    ("dot without cdr", "(a .)", "ERROR\n"),
    ("overflow", "2147483648", "ERROR\n"),
    ("underflow", "-2147483649", "ERROR\n"),
    ("trailing junk", "12abc", "ERROR\n"),
    ("keeps earlier output on a bad datum", "42\n#tbad\n1", "42\nERROR\n"),
]
exe = (Path(sys.argv[1]) if len(sys.argv) > 1 else
       ROOT / ("code.exe" if sys.platform == "win32" else "code")).resolve()

for label, body, expected in CASES:
    run = subprocess.run([str(exe)], input="READER\n" + body,
                         capture_output=True, timeout=5, text=True, encoding="utf-8")
    if (run.returncode, run.stdout, run.stderr) != (0, expected, ""):
        raise SystemExit(
            f"{label}: wanted exit=0, out={expected!r}, err=''; "
            f"got exit={run.returncode}, out={run.stdout!r}, err={run.stderr!r}")
print(f"Minimal Reader: {len(CASES)}/{len(CASES)} passed")
