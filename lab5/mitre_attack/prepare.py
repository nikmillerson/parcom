#!/usr/bin/env python3
"""Convert GUIDE CSV records to single-line records for Hadoop TextInputFormat."""
import argparse
import csv
import io
import json
import sys
import zipfile
from contextlib import contextmanager
from pathlib import Path

COLUMNS = {
    "techniques": ("MitreTechniques", "TechniqueID"),
    "tactics": ("MitreTactics", "Tactic", "Tactics"),
    "category": ("Category",),
    "timestamp": ("Timestamp",),
    "grade": ("IncidentGrade",),
    "risk": ("RiskScore",),
    "groups": ("ThreatActorGroupId", "GroupID"),
}


@contextmanager
def open_csv(path):
    if path.suffix.lower() == ".zip":
        with zipfile.ZipFile(path) as archive:
            names = [i for i in archive.infolist() if not i.is_dir()
                     and i.filename.lower().endswith(".csv")
                     and not i.filename.startswith("__MACOSX/")]
            if len(names) != 1:
                raise ValueError("В ZIP должен быть один CSV. Для нескольких файлов выберите и распакуйте нужный CSV.")
            with archive.open(names[0]) as raw, io.TextIOWrapper(raw, encoding="utf-8-sig", newline="") as f:
                yield f
    else:
        with path.open(encoding="utf-8-sig", newline="") as f:
            yield f


def csv_records(source):
    reader = csv.reader(source, strict=True)
    header = [c.strip().casefold() for c in next(reader, [])]
    if len(set(header)) != len(header):
        raise ValueError("Повтор имени столбца CSV")
    indices = {}
    for field, aliases in COLUMNS.items():
        for alias in aliases:
            if alias.casefold() in header:
                indices[field] = header.index(alias.casefold())
                break
    if "techniques" not in indices:
        raise ValueError("Нет столбца MitreTechniques или TechniqueID")
    rows = emitted = 0
    for row in reader:
        if not row:
            continue
        rows += 1
        if len(row) != len(header):
            raise ValueError("Неверное число полей CSV у строки %d" % reader.line_num)
        if not row[indices["techniques"]].strip():
            continue
        record = {field: row[index].strip() for field, index in indices.items() if row[index].strip()}
        emitted += 1
        yield record
    print("CSV records=%d, sent=%d, empty_technique=%d" % (rows, emitted, rows-emitted), file=sys.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("csv_or_zip", type=Path)
    args = parser.parse_args()
    with open_csv(args.csv_or_zip) as source:
        for record in csv_records(source):
            print(json.dumps(record, ensure_ascii=False, separators=(",", ":")))
