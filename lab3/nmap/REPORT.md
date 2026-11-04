# Лабораторная работа № 3. Задание № 1 - сканирование nmap с MPI

В исходной версии адреса сканировались последовательно, теперь процесс с рангом 0 читает `targets.txt`, разбивает подсети на IPv4-адреса, а диапазоны портов — на блоки до 128 портов. Рабочие процессы запускают `nmap` и возвращают результат. Когда рабочий процесс освобождается, диспетчер выдаёт ему следующее задание.

При назначении задания диспетчер предпочитает рабочий процесс, подключённый к сети цели, либо тот, который уже сканировал адрес из той же `/24`. Лимит `--max-rate` задаётся отдельно для каждого рабочего процесса: он начинается со 100, снижается после ошибки или медленного сканирования и повышается после быстрого успешного сканирования.

При ошибке или таймауте `nmap` задание выполняется до трёх раз, по возможности на другом рабочем процессе. Для восстановления после потери самого MPI-процесса предусмотрен отдельный режим ULFM.

## Сборка


```bash
MPI_MASTER=$(sudo docker ps -q -f name=openmp_stack_master | head -n 1)

sudo docker exec "$MPI_MASTER" sh -c \
  'cd /root/project/nmap && mkdir -p bin &&
   mpicxx -std=c++17 -O2 -Wall -Wextra -Wpedantic \
   -DOMPI_SKIP_MPICXX=1 nmap.cpp -o bin/mpi_nmap'
```

## Запуск на Docker-стенде

После сборки программа и файл целей скопированы в рабочие контейнеры:

```bash
for container in $(sudo docker ps -q -f name=openmp_stack_worker); do
    sudo docker exec "$container" mkdir -p /root/project/nmap &&
    sudo docker cp ./project/nmap/. "$container":/root/project/nmap/ || break
done
```

Запущены пять MPI-процессов: один диспетчер и четыре рабочих. Последний аргумент `120` — таймаут одного запуска `nmap` в секундах.

```bash
sudo docker exec "$MPI_MASTER" mpiexec \
  --hostfile /root/project/hostfile \
  -np 5 --map-by node --use-hwthread-cpus --allow-run-as-root \
  --mca pml ob1 --mca btl self,tcp \
  --mca btl_tcp_if_include 10.0.1.0/24 \
  --mca oob_tcp_if_include 10.0.1.0/24 \
  /root/project/nmap/bin/mpi_nmap /root/project/nmap/targets.txt 120
```

## Результат запуска

Из четырёх рабочих процессов задания получили два:

- Ранг 1 проверил `127.0.0.1:22–23` за 36,346 с. Порт `22/tcp` открыт, `23/tcp` закрыт.
- Ранг 2 проверил `127.0.0.1:8000–8001` за 0,313392 с. Оба порта закрыты.

Адрес `127.0.0.1` относится к контейнеру, в котором выполнялось задание. Оба задания завершились с первой попытки при таймауте 120 с:

```text
Completed=2 Failed=0 Time=36.3466 s
```

```text
Completed=2 Failed=0 Time=36.3557 s
```