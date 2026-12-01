import argparse
import csv
import io
import sys
import zipfile
from contextlib import ExitStack

parser = argparse.ArgumentParser()
parser.add_argument("source")
args = parser.parse_args()
with ExitStack() as stack:
    if zipfile.is_zipfile(args.source):
        archive = stack.enter_context(zipfile.ZipFile(args.source))
        names = [n for n in archive.namelist() if n.lower().endswith(".csv")]
        if len(names) != 1:
            parser.error("в архиве должен быть один CSV")
        stream = stack.enter_context(io.TextIOWrapper(archive.open(names[0]),
                                                     encoding="utf-8-sig", newline=""))
    else:
        stream = stack.enter_context(open(args.source, encoding="utf-8-sig", newline=""))
    reader = csv.DictReader(stream, strict=True)
    if not {"cvss", "cwe_code"}.issubset(reader.fieldnames or []):
        parser.error("нужны столбцы cvss и cwe_code")
    rows = 0
    for row in reader:
        if None in row or None in row.values():
            raise ValueError(f"Неверное число полей CSV, строка {reader.line_num}")
        score, codes = (row[k].strip() for k in ("cvss", "cwe_code"))
        print(" ".join(score.split()), " ".join(codes.split()), sep="\t")
        rows += 1
    print(f"Подготовлено записей: {rows}", file=sys.stderr)
