import argparse
from decimal import Decimal
from itertools import groupby
from operator import itemgetter
import sys

parser = argparse.ArgumentParser()
parser.add_argument("--top", type=int, default=25, help="0 означает вывести все CWE")
top = parser.parse_args().top
if top < 0:
    parser.error("top не может быть отрицательным")

pairs = (line.rstrip("\n").split("\t") for line in sys.stdin)
stats = []
for cwe, group in groupby(pairs, key=itemgetter(0)):
    count, total, maximum = 0, Decimal(0), Decimal(0)
    for _, value in group:
        score = Decimal(value)
        count += 1
        total += score
        maximum = max(maximum, score)
    stats.append((int(cwe[4:]), count, maximum, total / count))

stats.sort(key=lambda r: (-r[1], -r[2], r[0]))
if top:
    stats = stats[:top]
stats.sort(key=lambda r: (-r[2], -r[1], r[0]))
for code, count, maximum, mean in stats:
    print(f"CWE-{code}\t{count}\t{maximum:.1f}\t{mean:.2f}")
