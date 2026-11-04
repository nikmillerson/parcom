# Лабораторная работа № 3. Задание № 2 - проверка SQL-инъекций с MPI

В исходной версии `sqlmap` запускался для каждой цели последовательно. Теперь процесс с рангом 0 читает цели из `targets.xml` и выдаёт их свободным рабочим процессам. Каждый рабочий процесс запускает `sqlmap` для своей цели и возвращает результат диспетчеру. Во время проверки диспетчер примерно раз в секунду выводит прогресс: сколько целей обработано, сколько рабочих процессов занято и сколько целей признано уязвимыми.

Доступны три профиля: `quick` (`level=1`, `risk=1`), `deep` (`level=3`, `risk=2`) и `aggressive` (`level=5`, `risk=3`). При ошибке или таймауте `sqlmap` задание возвращается в очередь, всего допускается до трёх попыток. Для восстановления после потери MPI-процесса предусмотрен отдельный режим ULFM; в этом запуске он не проверялся.

## Сборка

```bash
MPI_MASTER=$(sudo docker ps -q -f name=openmp_stack_master | head -n 1)

sudo docker exec "$MPI_MASTER" sh -c \
  'cd /root/project/sqlmap && mkdir -p bin &&
   mpicxx -std=c++17 -O2 -DOMPI_SKIP_MPICXX=1 \
     $(pkg-config --cflags libxml-2.0) \
     sqli.cpp xml_parser.cpp -o bin/mpi_sqli \
     $(pkg-config --libs libxml-2.0)'
```

## Запуск на Docker-стенде

После сборки программа и `targets.xml` скопированы на воркеры. DVWA и MPI-контейнеры подключены к общей сети `mpi-dvwa-lab`, поэтому из контейнеров стенд доступен по адресу `http://dvwa`. В DVWA выбран уровень безопасности `Low`; данные сессии переданы через локальный `cookies.txt`, который не входит в репозиторий.

```bash
for container in $(sudo docker ps -q -f name=openmp_stack_worker); do
    sudo docker exec "$container" mkdir -p /root/project/sqlmap &&
    sudo docker cp ./project/sqlmap/. "$container":/root/project/sqlmap/ || break
done
```

Запущены пять MPI-процессов: один диспетчер и четыре рабочих. Для сканирования выбран профиль `quick` и таймаут 120 секунд на попытку.

```bash
sudo docker exec "$MPI_MASTER" mpiexec \
  --hostfile /root/project/hostfile \
  -np 5 --map-by node --use-hwthread-cpus --allow-run-as-root \
  --mca pml ob1 --mca btl self,tcp \
  --mca btl_tcp_if_include 10.0.1.0/24 \
  --mca oob_tcp_if_include 10.0.1.0/24 \
  --wdir /root/project/sqlmap \
  /root/project/sqlmap/bin/mpi_sqli \
  targets.xml quick 120 cookies.txt
```

## Результат запуска

Две цели проверялись параллельно. `sqlmap` подтвердил SQL-инъекцию в GET-параметре `id` на обеих страницах:

- `/vulnerabilities/sqli/` — задание завершилось со второй попытки после возврата в очередь.
- `/vulnerabilities/sqli_blind/` — задание завершилось с первой попытки.

Итоговый вывод:

```text
Completed=2 Failed=0 VulnerableTargets=2 Time=33.6 s
```

Подробности проверки сохранены в `sqlmap_report.txt`. `Failed=0` означает, что после повторов не осталось заданий, завершившихся ошибкой.