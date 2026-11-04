#!/usr/bin/env python3
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET


def execute_command(command):
    try:
        proc = subprocess.run(command, shell=True, capture_output=True, text=True)
        result = proc.stdout
        if proc.returncode != 0:
            result += f"\nПредупреждение: команда завершилась с кодом {proc.returncode}"
        return result
    except OSError:
        return f"Ошибка: не удалось выполнить команду: {command}"


def parse_targets(filename):
    targets = []
    try:
        tree = ET.parse(filename)
    except (OSError, ET.ParseError) as e:
        print(f"Error: Could not parse file {filename}: {e}", file=sys.stderr)
        return targets

    for target in tree.getroot().findall("target"):
        url = target.findtext("url", "").strip()
        data = (target.findtext("data") or "").strip()
        if url:
            targets.append({"url": url, "data": data})
    return targets


def run_scan(filename, cookies, sqlmap_path="sqlmap"):
    targets = parse_targets(filename)

    print("Запуск SQLMap сканирования...")
    print(f"Количество URL для проверки: {len(targets)}")

    with open("sqlmap_report.txt", "w") as report:
        report.write("Отчет SQLMap Scanner\n")
        report.write(f"Сгенерирован: {time.strftime('%d.%m.%Y %H:%M:%S')}\n")
        report.write(f"Проверено URL: {len(targets)}\n")
        report.write("========================================\n\n")

        for i, target in enumerate(targets):
            command = (
                f"{sqlmap_path} -u \"{target['url']}\" --batch --level=1 --risk=1 "
                f"--cookie '{cookies}' --dbs"
            )
            if target["data"]:
                command += f" --data=\"{target['data']}\""

            print(f"\n [{i + 1}/{len(targets)}] Проверка: {target['url']}")
            print("--- Начало вывода ---")

            start = time.perf_counter()
            output = execute_command(command)
            duration = time.perf_counter() - start

            print(output)
            print("--- Конец вывода ---")
            print(f"Время выполнения: {duration:.0f} сек.\n")

            report.write(f"URL: {target['url']}\n")
            report.write(f"Время проверки: {duration:.0f} сек.\n")
            report.write(f"Результат:\n{output}\n")
            report.write("----------------------------------------\n\n")

    print("\n Проверка завершена!")
    print(" Отчет сохранен в: sqlmap_report.txt")


def main():
    url_array = [
        "http://localhost:4280/vulnerabilities/sqli/?id=4&Submit=Submit",
        "http://localhost:4280/vulnerabilities/sqli_blind/?id=3&Submit=Submit",
    ]

    print("========================================")
    print("      SQLMap Runner - Python Version")
    print("========================================\n")

    cookies = "security=low; PHPSESSID=d5dc67afd50ed8143c1b4810684e282c"

    print("Проверка доступности sqlmap...")
    test_output = execute_command("sqlmap --version")

    if not re.search(r"\d+\.\d+\.\d+", test_output):
        print("Ошибка: sqlmap не найден!", file=sys.stderr)
        print("Убедитесь, что sqlmap установлен и доступен в PATH", file=sys.stderr)
        print("Установка: pip install sqlmap", file=sys.stderr)
        return 1

    print(" SQLMap доступен\n")

    run_scan("scan_results.xml", cookies)

    return 0


if __name__ == "__main__":
    sys.exit(main())
