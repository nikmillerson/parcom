#!/usr/bin/env python3
import sys
from itertools import groupby


def key(line):
    return line.split("\t", 1)[0]  # Например, 2:TRANSFER — переводы за второй день.


def main():
    # Hadoop уже поставил строки с одним ключом рядом. В памяти достаточно восьми сумм.
    for group, lines in groupby(sys.stdin, key):
        totals = [0] * 8
        for line in lines:
            _, *values = line.rstrip("\n").split("\t")
            if len(values) != len(totals):
                raise ValueError("Неверное число полей после ключа")
            for i, value in enumerate(values):
                totals[i] += int(value)
        print(group, *totals, sep="\t")


if __name__ == "__main__":
    main()
