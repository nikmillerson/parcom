#!/usr/bin/env python3
"""Hadoop Streaming: TechniqueID TAB observation serialized as JSON."""
import argparse
import io
import json
import re
import sys
from collections import Counter
from datetime import datetime, timezone
from decimal import Decimal, InvalidOperation
from functools import lru_cache

from prepare import csv_records

TACTICS = {
    "Reconnaissance": "TA0043", "ResourceDevelopment": "TA0042",
    "InitialAccess": "TA0001", "Execution": "TA0002", "Persistence": "TA0003",
    "PrivilegeEscalation": "TA0004", "DefenseEvasion": "TA0005", "Stealth": "TA0005",
    "CredentialAccess": "TA0006", "Discovery": "TA0007", "LateralMovement": "TA0008",
    "Collection": "TA0009", "Exfiltration": "TA0010", "CommandAndControl": "TA0011",
    "Impact": "TA0040", "DefenseImpairment": "TA0112",
}
TACTIC_IDS = set(TACTICS.values())
TACTIC_NAMES = {k.lower(): v for k, v in TACTICS.items()}
TECHNIQUE = re.compile(r"T[0-9]{4}(?:\.[0-9]{3})?")
GROUP = re.compile(r"G[0-9]{4}")
GRADES = {"truepositive": "TP", "falsepositive": "FP", "benignpositive": "BP"}
WEEKDAYS = ("Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun")


def tokens(value):
    return [s.strip() for s in re.split(r"[;,|]", value) if s.strip()]


def extract_tactics(value):
    found = set()
    for item in tokens(value):
        if item.upper() in TACTIC_IDS:
            found.add(item.upper())
        else:
            tactic = TACTIC_NAMES.get(re.sub(r"[\s_-]", "", item.lower()))
            if tactic:
                found.add(tactic)
    return sorted(found)


@lru_cache(maxsize=4096)
def calendar_fields(value):
    if not value:
        return None, None
    try:
        if value.endswith("Z"):
            value = value[:-1] + "+00:00"
        stamp = datetime.fromisoformat(value)
        if stamp.tzinfo is not None:
            stamp = stamp.astimezone(timezone.utc)
        return stamp.date().isoformat()[:7], WEEKDAYS[stamp.weekday()]
    except (ValueError, OverflowError):
        return None, None


def map_records(records, output):
    counters = Counter()
    for record in records:
        ids = set()
        for item in tokens(record["techniques"]):
            code = item.upper()
            if TECHNIQUE.fullmatch(code):
                ids.add(code)
            else:
                counters["InvalidTechniqueTokens"] += 1
        if not ids:
            counters["RowsWithoutValidTechnique"] += 1
            continue
        tactics = extract_tactics(record.get("tactics", "")) or extract_tactics(record.get("category", ""))
        month, weekday = calendar_fields(record.get("timestamp", ""))
        grade = GRADES.get(record.get("grade", "").casefold(), "Unknown")
        score = None
        if record.get("risk"):
            try:
                value = Decimal(record["risk"])
                if not value.is_finite() or not 0 <= value <= 100:
                    raise ValueError
                score = str(value)
            except (InvalidOperation, ValueError):
                counters["InvalidRiskScores"] += 1
                score = None
        groups = sorted({v.upper() for v in tokens(record.get("groups", "")) if GROUP.fullmatch(v.upper())})
        counters["RowsWithTechnique"] += 1
        if not tactics:
            counters["UnknownTacticRows"] += 1
        if not month:
            counters["MissingOrInvalidTimeRows"] += 1
        payload = json.dumps([tactics, month, weekday, grade, score, groups], separators=(",", ":"))
        for technique in sorted(ids):
            output.write(technique + "\t" + payload + "\n")
        counters["TechniqueObservations"] += len(ids)
    for key, value in sorted(counters.items()):
        print("reporter:counter:MITRE,%s,%d" % (key, value), file=sys.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--jsonl", action="store_true", help="вход Hadoop после prepare.py")
    args = parser.parse_args()
    if args.jsonl:
        map_records((json.loads(line) for line in sys.stdin), sys.stdout)
    else:
        with io.TextIOWrapper(sys.stdin.buffer, encoding="utf-8-sig", newline="") as stream:
            map_records(csv_records(stream), sys.stdout)
