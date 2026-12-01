#!/usr/bin/env python3
"""One aggregate per sorted TechniqueID. Works with any number of reducers."""
from collections import Counter
from decimal import Decimal
from itertools import groupby
from operator import itemgetter
import json
import sys


def reduce_records(lines, output):
    pairs = (line.rstrip("\n").split("\t", 1) for line in lines)
    for technique, rows in groupby(pairs, key=itemgetter(0)):
        count = score_n = 0
        score_sum = Decimal(0)
        score_max = None
        grades, tactics, months, weekdays, groups = (Counter() for _ in range(5))
        for _, payload in rows:
            tactic_ids, month, weekday, grade, score, group_ids = json.loads(payload)
            count += 1
            grades[grade] += 1
            tactics.update(tactic_ids or ["Unknown"])
            groups.update(group_ids)
            months[month or "Unknown"] += 1
            weekdays[weekday or "Unknown"] += 1
            if score is not None:
                score = Decimal(score)
                score_n += 1
                score_sum += score
                score_max = score if score_max is None else max(score_max, score)
        aggregate = dict(count=count, grades=grades, tactics=tactics, months=months,
                         weekdays=weekdays, groups=groups, score_n=score_n,
                         score_mean=str(score_sum / score_n) if score_n else None,
                         score_max=str(score_max) if score_n else None)
        print(technique, json.dumps(aggregate, sort_keys=True, separators=(",", ":")), sep="\t", file=output)


if __name__ == "__main__":
    reduce_records(sys.stdin, sys.stdout)
