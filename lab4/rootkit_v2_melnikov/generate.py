"""Создаёт большой искусственный снимок для проверки распределения работы на GPU."""
import argparse
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("folder", type=Path)
    parser.add_argument("--processes", type=int, default=200_000)
    parser.add_argument("--services", type=int, default=1024)
    args = parser.parse_args()
    if not (1 <= args.processes <= 5_000_000 and 0 <= args.services <= 1_000_000):
        parser.error("нужно 1..5000000 процессов и 0..1000000 записей таблицы")
    args.folder.mkdir(parents=True, exist_ok=True)

    with (args.folder / "processes.tsv").open("w", encoding="utf-8") as f:
        f.write("4\t0\t1\tSystem\n")
        for i in range(1, args.processes):
            parent = 4 if i < 3 else 100 + i // 2
            name = "service.exe"
            if i % 1000 == 0:
                parent, name = 0, "sample_TDSS.exe"
            f.write(f"{100 + i}\t{parent}\t{i+1}\t{name}\n")
    with (args.folder / "ssdt.tsv").open("w", encoding="utf-8") as f:
        for i in range(args.services):
            expected = 0x10000000 + 16 * i
            observed = expected + 8 if i % 256 == 255 else expected
            f.write(f"{i}\t{expected:#x}\t{observed:#x}\n")
    print(f"Expected: Suspicious={(args.processes-1)//1000}, SSDT_changed={args.services//256}")


if __name__ == "__main__":
    main()
