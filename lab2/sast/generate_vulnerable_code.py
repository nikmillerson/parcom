#!/usr/bin/env python3

import argparse
import random
from pathlib import Path

# Шаблоны уязвимых фрагментов кода, сгруппированные по типам
VULN_TEMPLATES = {
    "BUFFER_OVERFLOW": [
        '    strcpy(buffer, user_input);',
        '    strcat(buffer, user_input);',
        '    char small_buf[8]; strcpy(small_buf, user_input);',
        '    strcat(dst, src);',
    ],
    "MEMORY_LEAK": [
        '    char* data = malloc(100);',
        '    void* ptr = malloc(size * sizeof(int));',
        '    char* tmp = (char*)malloc(256);',
    ],
    "SENSITIVE_DATA_EXPOSURE": [
        '    char password[20] = "secret123";',
        '    char secret_key[50] = "private_key_123";',
        '    char* token = "ghp_AbCdEf123456";',
        '    const char* auth_header = "Basic YWRtaW46YWRtaW4=";',
        '    strcpy(password, user_input);',
    ],
    "COMMAND_INJECTION": [
        '    system("ls -la");',
        '    char cmd[256]; sprintf(cmd, "ping %s", host); system(cmd);',
        '    FILE* fp = popen(user_command, "r");',
        '    system(user_input);',
    ],
    "FORMAT_STRING": [
        '    printf(user_input);',
        '    sprintf(buffer, user_input);',
        '    printf(msg);',
    ],
}

VULN_COMMENTS = {
    "BUFFER_OVERFLOW": "// Опасное копирование без проверки границ",
    "MEMORY_LEAK": "// Память выделена, но не освобождена",
    "SENSITIVE_DATA_EXPOSURE": "// Чувствительные данные в коде",
    "COMMAND_INJECTION": "// Выполнение команды из пользовательского ввода",
    "FORMAT_STRING": "// Форматная строка из пользовательского ввода",
}

# Обычные (безопасные) строки для наполнения кода
BENIGN_LINES = [
    '    for (int i = 0; i < 10; i++) { counter += i; }',
    '    if (counter > 0) { counter--; } else { counter += 2; }',
    '    for (size_t i = 0; i < size && i < 32; i++) { counter += user_input[i]; }',
    '    memset(buffer, 0, sizeof(buffer));',
    '    counter += (int)strnlen(user_input, size);',
    '    while (counter > 100) { counter /= 2; }',
    '    hash = hash * 33 + (unsigned char)counter;',
    '    if (counter % 2 == 0) { counter += (int)size; }',
    '    counter += table[counter % 8];',
    '    puts("checkpoint");',
    '    switch (counter % 3) { case 0: counter++; break; case 1: counter += 2; break; default: break; }',
    '    for (int i = 0; i < 8; i++) { hash += (unsigned long)table[i]; }',
    '    if (memchr(user_input, 0, size) != NULL) { counter++; }',
    '    counter = counter < 0 ? -counter : counter;',
]

FUNCTION_TEMPLATE = """static int process_{fidx}_{k}(const char* user_input, size_t size) {{
    int counter = 0;
    unsigned long hash = 5381;
    char buffer[256];
    static const int table[8] = {{1, 2, 3, 5, 8, 13, 21, 34}};
    const char* msg = "status";
    const char* host = "example.com";
    const char* src = user_input;
    const char* user_command = user_input;
    char* dst = buffer;
{body}
    return counter + (int)(hash % 10);
}}
"""

FILE_TEMPLATE = """#include <stdio.h>
#include <string.h>
#include <stdlib.h>

{functions}
int main() {{
    char input[64];
    if (fgets(input, sizeof(input), stdin) == NULL) return 1;
    int total = 0;
{calls}
    printf("total: %d\\n", total);
    return 0;
}}
"""


def make_function_body(rng, num_vulns, num_benign):
    """Собирает тело функции: уязвимости вперемешку с обычным кодом."""
    lines = []
    vuln_types = list(VULN_TEMPLATES)

    for _ in range(num_vulns):
        vuln_type = rng.choice(vuln_types)
        lines.append(f"    {VULN_COMMENTS[vuln_type]}")
        lines.append(rng.choice(VULN_TEMPLATES[vuln_type]))

    for _ in range(num_benign):
        lines.append(rng.choice(BENIGN_LINES))

    rng.shuffle(lines)
    return "\n".join(lines)


def make_file(rng, file_idx, lines_target, vulns_target):
    """Собирает файл из множества функций до целевого размера.

    Возвращает (текст файла, строк, функций, уязвимостей).
    """
    # Сколько обычных строк держать на одну уязвимость,
    # чтобы попасть и в размер файла, и в число уязвимостей
    benign_per_vuln = max(3, lines_target // max(1, vulns_target) - 3)

    functions = []
    calls = []
    lines_count = 0
    vulns_count = 0
    k = 0

    while lines_count < lines_target:
        k += 1
        n_vulns = rng.randint(2, 5)
        n_benign = min(80, n_vulns * benign_per_vuln)
        body = make_function_body(rng, n_vulns, n_benign)
        functions.append(FUNCTION_TEMPLATE.format(fidx=file_idx, k=k, body=body))
        calls.append(f"    total += process_{file_idx}_{k}(input, sizeof(input));")
        lines_count += len(body.splitlines()) + 12  # тело + пролог/эпилог функции
        vulns_count += n_vulns

    content = FILE_TEMPLATE.format(
        functions="\n".join(functions), calls="\n".join(calls))
    return content, lines_count, k, vulns_count


def main():
    parser = argparse.ArgumentParser(
        description="Генерация больших файлов с уязвимым кодом для SAST анализатора")
    parser.add_argument("--files", type=int, default=3,
                        help="Количество генерируемых файлов (по умолчанию 3)")
    parser.add_argument("--lines-per-file", type=int, default=2000,
                        help="Целевой размер файла в строках (по умолчанию 2000)")
    parser.add_argument("--vulns-per-file", type=int, default=100,
                        help="Примерное число уязвимостей в каждом файле (по умолчанию 100)")
    parser.add_argument("-o", "--output-dir", default="vuln_samples",
                        help="Каталог для сгенерированных файлов (по умолчанию vuln_samples)")
    parser.add_argument("--seed", type=int, default=None,
                        help="Seed генератора случайных чисел для воспроизводимости")
    args = parser.parse_args()

    if args.files < 1:
        parser.error("--files должен быть >= 1")
    if args.lines_per_file < 50:
        parser.error("--lines-per-file должен быть >= 50")
    if args.vulns_per_file < 1:
        parser.error("--vulns-per-file должен быть >= 1")

    rng = random.Random(args.seed)
    out_dir = Path(args.output_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    total_lines = 0
    total_vulns = 0

    for i in range(1, args.files + 1):
        content, lines_count, funcs, vulns_count = make_file(
            rng, i, args.lines_per_file, args.vulns_per_file)
        path = out_dir / f"vulnerable_sample_{i}.c"
        path.write_text(content, encoding="utf-8")
        total_lines += lines_count
        total_vulns += vulns_count
        print(f"Сгенерирован {path}: {lines_count} строк, "
              f"{funcs} функций, ~{vulns_count} уязвимостей")

    print(f"\nВсего: {args.files} файлов, {total_lines} строк, "
          f"~{total_vulns} уязвимостей, каталог: {out_dir}")
    print(f"Анализ: ./build/sast {out_dir}")


if __name__ == "__main__":
    main()
