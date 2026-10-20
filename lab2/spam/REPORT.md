# Микроотчет по второй лабораторной работе, задание 1

## Изменения по сравннию с оригиналом

В `classify()` исправлена директива и используется цикл по индексам:

```cpp
#pragma omp parallel for reduction(+:spamLogProb, hamLogProb)
for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto& token = tokens[i];
    //исходный расчёт вклада слова
}
```

`parallel for` распределяет слова между потоками. `reduction` создаёт частные
накопители обеих сумм, затем складывает их с исходными значениями. Если указать только `spamLogProb`, то одновременная запись в `hamLogProb` создаёт гонку данных. После цикла действует неявный барьер, поэтому сравнение сумм выполняется после его завершения.

## Сборка и запуск

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
OMP_NUM_THREADS=4 ./build/spam_filter spam_generated.csv spam.csv
OMP_NUM_THREADS=4 ./build/spam_filter spam_generated.csv no_spam.csv
```

Без CMake:

```bash
mkdir -p bin
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -fopenmp main.cpp spam_filter.cpp -o bin/spam_filter
OMP_NUM_THREADS=4 ./bin/spam_filter spam_generated.csv spam.csv
```

