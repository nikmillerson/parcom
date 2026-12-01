#!/usr/bin/env python3
"""Build global rankings from all reducer partitions."""
import argparse
import csv
import json
import sys
from decimal import Decimal
from fractions import Fraction
from pathlib import Path


def percent(part, total):
    return "%.4f" % (100 * part / total) if total else ""


def prior_month(month):
    year, number = map(int, month.split("-"))
    return "%04d-%02d" % ((year, number-1) if number > 1 else (year-1, 12))


def write_table(folder, name, fields, rows):
    with (folder / (name + ".csv")).open("w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(fields.split())
        w.writerows(rows)


def write_reports(lines, folder):
    stats = {}
    for line in lines:
        technique, value = line.rstrip("\n").split("\t", 1)
        if technique in stats:
            raise ValueError("Техника получена от двух разделов: " + technique)
        stats[technique] = json.loads(value)
    order = sorted(stats, key=lambda t: (-stats[t]["count"], t))
    total = sum(s["count"] for s in stats.values())
    summary, risk_rows = [], []
    sorts = {"TruePositiveSharePct": [], "MeanRiskScore": []}
    for rank, t in enumerate(order, 1):
        s = stats[t]
        g = s["grades"]
        tp, fp, bp = (g.get(v, 0) for v in ("TP", "FP", "BP"))
        graded = tp + fp + bp
        rate = percent(tp, graded)
        mean = format(Decimal(s["score_mean"]), ".4f") if s["score_n"] else ""
        summary.append((rank, t, s["count"], percent(s["count"], total), tp, fp, bp,
                        g.get("Unknown", 0), graded, rate, int(tp > 0) if graded else "",
                        s["score_n"], mean, s["score_max"], s["months"].get("Unknown", 0)))
        if graded:
            sorts["TruePositiveSharePct"].append((-Fraction(tp, graded), -graded, t, rate))
        if s["score_n"]:
            sorts["MeanRiskScore"].append((-Decimal(s["score_mean"]), -s["score_n"], t, mean))
    for metric, entries in sorts.items():
        for rank, (_, neg_support, t, value) in enumerate(sorted(entries), 1):
            risk_rows.append((metric, rank, t, value, -neg_support, stats[t]["count"]))
    write_table(folder, "techniques",
                "rank technique_id records share_pct tp fp bp ungraded graded tp_pct max_tp_flag "
                "score_n score_mean score_max undated", summary)
    write_table(folder, "risk", "metric rank technique_id value support records", risk_rows)
    for key, field in (("tactics", "tactic_id"), ("weekdays", "weekday"), ("groups", "group_id")):
        write_table(folder, key, "technique_id %s records within_technique_pct" % field,
                    ((t, label, n, percent(n, stats[t]["count"])) for t in order
                     for label, n in sorted(stats[t][key].items())))
    months = {m for s in stats.values() for m in s["months"] if m != "Unknown"}
    dates = sorted(months)
    def trend_rows():
        for t in order:
            counts = stats[t]["months"]
            for m in dates:
                n = counts.get(m, 0)
                prev = prior_month(m)
                change = n-counts.get(prev, 0) if prev in months else ""
                yield t, m, n, change
    write_table(folder, "months", "technique_id month_utc records delta_prev_month", trend_rows())
    print("TechniqueObservations=%d UniqueTechniques=%d" % (total, len(order)))
    for row in summary[:10]:
        print("%2d  %-10s  %d  (%s%%)" % (row[0], row[1], row[2], row[3]))
    for metric, rank, t, value, support, _ in risk_rows:
        if rank == 1:
            print("%s: %s = %s (n=%d)" % (metric, t, value, support))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("folder", type=Path)
    args = parser.parse_args()
    write_reports(sys.stdin, args.folder)
