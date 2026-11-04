# Лабораторная работа № 3. Задание № 3 — поиск IoC с MPI

В исходной версии файлы проверялись последовательно. В новой версии процесс с рангом 0 загружает индикаторы из TXT, рассылает их через `MPI_Bcast` и выдаёт блоки файлов рабочим процессам. Как только worker возвращает результат, он получает следующий блок, при запуске с одним процессом поиск выполняется последовательно.

По умолчанию файл делится на блоки по 1 МиБ, поэтому чтобы не потерять совпадение на границе, worker дочитывает справа до `L − 1` байт, где `L` - это длина самого длинного индикатора. Совпадение засчитывается только в том блоке, где оно началось.

Индикаторы ищутся как текстовые подстроки, в том числе IP-адреса и хеши. Некорректные записи базы, симлинки и специальные файлы пропускаются с предупреждением, ошибки чтения учитываются отдельно. Результаты записываются в отчёт, сообщения о ходе проверки — в журнал.

## Сборка

В контейнере master, из каталога `ioc`:

```bash
mkdir -p bin
mpicxx -std=c++17 -O2 -DOMPI_SKIP_MPICXX=1 ioc.cpp -o bin/mpi_ioc
```

## Запуск на Docker-стенде

После сборки в master-контейнере программа и датасет были скопированы в рабочие контейнеры. Команды выполнены из каталога `~/parallel-programming/parallel_docker_mpi`.

```bash
for container in $(sudo docker ps -q -f name=openmp_stack_worker); do
    sudo docker exec "$container" mkdir -p /root/project/ioc &&
    sudo docker cp ./project/ioc/. "$container":/root/project/ioc/ || break
done
```

`mpiexec` запущен из master-контейнера. Узлы заданы в `hostfile`, а `--map-by node` распределяет процессы по узлам. В запуске участвовали пять MPI-процессов: один диспетчер и четыре рабочих.

```bash
MPI_MASTER=$(sudo docker ps -q -f name=openmp_stack_master | head -n 1)

sudo docker exec "$MPI_MASTER" mpiexec \
  --hostfile /root/project/hostfile \
  -np 5 --map-by node --use-hwthread-cpus --allow-run-as-root \
  --mca pml ob1 --mca btl self,tcp \
  --mca btl_tcp_if_include 10.0.1.0/24 \
  --mca oob_tcp_if_include 10.0.1.0/24 \
  --wdir /root/project/ioc \
  /root/project/ioc/bin/mpi_ioc \
  dataset/sources.txt dataset/iocs.txt \
  --log-level INFO --report ioc_report.txt
```

## Результат запуска

На Docker-стенде запущено 5 MPI-процессов: один диспетчер и четыре рабочих. Проверены 15 файлов по 8 индикаторам. Рабочие процессы обработали 4, 4, 4 и 3 блока соответственно.

Найдено **27 совпадений**, результаты сохранены в `ioc_report.txt`.

