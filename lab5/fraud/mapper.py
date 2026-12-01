#!/usr/bin/env python3
import argparse
import csv
import sys
from bisect import bisect_left
from collections import defaultdict
from decimal import Decimal, InvalidOperation

TYPES = {"PAYMENT", "DEBIT", "CASH_IN", "TRANSFER", "CASH_OUT"}
RISK_TYPES = {"TRANSFER", "CASH_OUT"}


def money(text):
    amount = Decimal(text)
    if not amount.is_finite() or amount < 0:
        raise ValueError("Некорректная сумма")
    cents = amount * 100
    if cents != cents.to_integral_value():
        raise ValueError("В сумме больше двух знаков после точки")
    return int(cents)


def accounts(path):
    with open(path, encoding="utf-8") as file:
        return {line.strip() for line in file if line.strip() and not line.lstrip().startswith("#")}


def transactions(require_label):
    bad = 0
    for row in csv.reader(sys.stdin):
        if row and row[0].lstrip("\ufeff") == "step":
            continue
        try:
            step, kind, raw_amount, sender, raw_balance, _, recipient, _, _ = row[:9]
            hour = int(step)
            amount, balance = money(raw_amount), money(raw_balance)
            label = row[9] if len(row) > 9 else ""
            if (len(row) > 11 or hour < 1 or kind not in TYPES or not sender or not recipient
                    or (require_label and label not in {"0", "1"})):
                raise ValueError("Некорректная запись")
        except (ValueError, InvalidOperation):
            bad += 1
            continue
        yield hour, kind, amount, balance, sender, recipient, label

    if bad:
        print(f"reporter:counter:Fraud,InvalidRows,{bad}", file=sys.stderr)


def daily_amounts():
    totals = defaultdict(lambda: [0, 0])
    for hour, kind, amount, *_ in transactions(require_label=False):
        if kind in RISK_TYPES:
            pair = totals[kind, (hour - 1) // 24 + 1]
            pair[0] += 1
            pair[1] += amount
    for (kind, day), (count, total) in totals.items():
        print(kind, day, count, total, sep="\t")


def history_limits(path):
    by_type = defaultdict(lambda: defaultdict(lambda: [0, 0]))
    with open(path, encoding="utf-8") as file:
        for line in file:
            kind, day, count, total = line.split()
            pair = by_type[kind][int(day)]
            pair[0] += int(count)
            pair[1] += int(total)

    limits = {}
    for kind, daily in by_type.items():
        days = sorted(daily)
        minimums = [0]
        count = total = 0
        for day in days:
            day_count, day_total = daily[day]
            count += day_count
            total += day_total
            minimums.append((3 * total + count - 1) // count)
        limits[kind] = days, minimums
    return limits


def decision(kind, day, amount, balance, sender, recipient, threshold, limits, blacklist, whitelist):
    if sender in blacklist or recipient in blacklist:
        return "BLOCK"
    if sender in whitelist or recipient in whitelist:
        return "ALLOW"
    if kind not in RISK_TYPES or amount == 0:
        return "ALLOW"
    if amount == balance:
        return "REVIEW"
    if kind in limits:
        days, minimums = limits[kind]
        threshold = max(threshold, minimums[bisect_left(days, day)])
    return "REVIEW" if amount >= threshold else "ALLOW"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--threshold", default="2000000")
    parser.add_argument("--blacklist", default="blacklist.txt")
    parser.add_argument("--whitelist", default="whitelist.txt")
    parser.add_argument("--history", help="Дневные суммы из режима --daily-amounts")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--daily-amounts", action="store_true")
    mode.add_argument("--decisions", action="store_true", help="Вывести решение по каждой операции")
    args = parser.parse_args()
    if args.daily_amounts:
        daily_amounts()
        return
    try:
        threshold = money(args.threshold)
    except (ValueError, InvalidOperation):
        parser.error("Порог должен быть неотрицательной суммой с точностью до сотых")
    blacklist, whitelist = accounts(args.blacklist), accounts(args.whitelist)
    limits = history_limits(args.history) if args.history else {}

    for hour, kind, amount, balance, sender, recipient, label in transactions(not args.decisions):
        day = (hour - 1) // 24 + 1
        action = decision(kind, day, amount, balance, sender, recipient, threshold, limits, blacklist, whitelist)
        if args.decisions:
            print(hour, kind, sender, recipient, f"{amount // 100}.{amount % 100:02}", action, sep="\t")
            continue
        fraud = int(label)
        alarm = action != "ALLOW"
        values = (1, int(action == "BLOCK"), int(action == "REVIEW"), fraud,
                  int(alarm and not fraud), int(not alarm and fraud), amount, amount * fraud)
        print(f"{day}:{kind}", *values, sep="\t")


if __name__ == "__main__":
    main()
