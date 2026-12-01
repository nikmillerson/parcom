#!/usr/bin/env python3
import sys
from collections import defaultdict
from html import escape


def add(table, key, counts):
    for i, number in enumerate(counts):
        table[key][i] += number


def money(cents):
    return f"{cents // 100:,}.{cents % 100:02d}".replace(",", " ")


def row(name, counts):
    total, block, review, fraud, fp, fn, amount, fraud_amount = counts
    cells = (total, total - block - review, review, block, fraud, fp, fn,
             money(amount), money(fraud_amount))
    print("<tr><th>" + escape(name) + "</th>" + "".join(f"<td>{v}</td>" for v in cells) + "</tr>")


def main():
    by_type = defaultdict(lambda: [0] * 8)
    by_day = defaultdict(lambda: [0] * 8)
    for line in sys.stdin:
        key, *fields = line.rstrip("\n").split("\t")
        day, kind = key.split(":")
        counts = [int(x) for x in fields]
        if len(counts) != 8:
            raise ValueError("Ожидается ключ и восемь чисел от reducer")
        # В каждой строке уже итог за один день для одного типа.
        # Из него собираем два среза: по видам операций и по дням.
        add(by_type, kind, counts)
        add(by_day, int(day), counts)

    print("""<!doctype html><html lang="ru"><meta charset="utf-8"><title>Проверка транзакций</title>
<style>
body{font:16px system-ui,sans-serif;color:#182b38;max-width:1200px;margin:2rem auto;padding:0 1rem}
table{border-collapse:collapse;margin:1rem 0}td,th{padding:.4rem .55rem;border-bottom:1px solid #ccd6dc}
td{text-align:right;white-space:nowrap}th,.trends td{text-align:left}thead{background:#e8f0f3}i{display:inline-block;height:.8rem}
.alarm{background:#ad5017}.fraud{background:#226884}
</style><h1>Проверка транзакций</h1><h2>Операции по типам</h2>
<p>Тревога — это проверка или блокировка. Ложная тревога — сигнал по обычной операции;
пропуск — разрешённая операция с меткой мошенничества.</p>
<table><thead><tr><th>Тип</th><th>Всего</th><th>Разрешено</th><th>На проверку</th>
<th>Блокировка</th><th>По метке</th><th>Ложные тревоги</th><th>Пропуски</th>
<th>Сумма всех операций</th><th>Сумма по метке</th></tr></thead><tbody>""")
    for kind, counts in sorted(by_type.items()):
        row(kind, counts)
    totals = [sum(column) for column in zip(*by_type.values())] if by_type else [0] * 8
    row("Итого", totals)
    print("""</tbody></table><h2>Как менялось число срабатываний</h2>
<p>В обеих колонках одинаковый масштаб: самая длинная полоска равна наибольшему дневному значению.</p>
<table class="trends"><thead><tr><th>День</th><th>Тревоги</th><th>По метке isFraud</th></tr></thead><tbody>""")
    maximum = max([1] + [max(c[1] + c[2], c[3]) for c in by_day.values()])
    for day, counts in sorted(by_day.items()):
        print(f"<tr><th>{day}</th>")
        for number, css in ((counts[1] + counts[2], "alarm"), (counts[3], "fraud")):
            print(f'<td><i class="{css}" style="width:{160 * number / maximum:.1f}px"></i> {number}</td>')
        print("</tr>")
    print("</tbody></table></html>")


if __name__ == "__main__":
    main()
