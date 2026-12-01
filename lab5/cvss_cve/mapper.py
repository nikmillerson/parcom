import argparse
import math
import re
import sys

parser = argparse.ArgumentParser()
parser.add_argument("--threshold", type=float, default=7.0)
threshold = parser.parse_args().threshold
if not 0 <= threshold <= 10:
    parser.error("threshold должен быть от 0 до 10")

code_pattern = re.compile(r"(?:CWE-)?([0-9]+)", re.I)
bad_score = no_code = 0
for line in sys.stdin:
    raw, _, field = line.rstrip("\n").partition("\t")
    try:
        score = float(raw)
    except ValueError:
        score = math.nan
    if not 0 <= score <= 10:
        bad_score += 1
        continue
    if score < threshold:
        continue
    codes = set()
    for token in re.split(r"[,;|\s]+", field):
        match = code_pattern.fullmatch(token)
        if match and int(match[1]) > 0:
            codes.add(int(match[1]))
    if not codes:
        no_code += 1
    for code in sorted(codes):
        print(f"CWE-{code}\t{score}")

for name, count in [("InvalidScore", bad_score), ("NoCWEAboveThreshold", no_code)]:
    if count:
        print(f"reporter:counter:CVSS,{name},{count}", file=sys.stderr)
