import os
import time
from dataclasses import dataclass

from mpi4py import MPI

IOC_FEED_PATH = "ioc/dataset/iocs.txt"
DATA_SOURCES_PATH = "ioc/dataset/sources.txt"


@dataclass
class IOCPattern:
    type: str
    value: str
    description: str
    severity: str


@dataclass
class ScanResult:
    data_source: str
    matched_ioc: IOCPattern
    context: str
    timestamp: int


class IOCScanner:
    def __init__(self):
        self.known_iocs = []

    def load_iocs(self, feed_path: str):
        self.known_iocs = []

        with open(feed_path, encoding="utf-8") as feed:
            for line in feed:
                line = line.strip()
                if not line or line.startswith("#"):
                    continue

                parts = [part.strip() for part in line.split(";")]
                if len(parts) != 4:
                    continue

                self.known_iocs.append(IOCPattern(parts[0], parts[1], parts[2], parts[3]))

    def scan_data_chunk(self, data_source: str, data_chunk: str) -> list:
        findings = []

        for ioc in self.known_iocs:
            if ioc.type in ("string", "domain") and ioc.value in data_chunk:
                findings.append(ScanResult(
                    data_source=data_source,
                    matched_ioc=ioc,
                    context="Found in data chunk",
                    timestamp=int(time.time()),
                ))

        return findings

    def scan_file(self, file_path: str) -> list:
        findings = []

        try:
            file = open(file_path, encoding="utf-8", errors="ignore")
        except OSError:
            findings.append(ScanResult(
                data_source=file_path,
                matched_ioc=IOCPattern("error", "", "Cannot open file", "LOW"),
                context="File access error",
                timestamp=int(time.time()),
            ))
            return findings

        with file:
            line_number = 0
            for line in file:
                line_number += 1
                line = line.rstrip("\n").rstrip("\r")
                findings.extend(self.scan_data_chunk(f"{file_path}:{line_number}", line))

        return findings


def load_data_sources(sources_path: str) -> list:
    sources = []

    with open(sources_path, encoding="utf-8") as file:
        for line in file:
            line = line.strip()
            if line and not line.startswith("#"):
                sources.append(line)

    return sources


def generate_ioc_report(results: list):
    severity_stats = {}
    findings_by_source = {}

    for result in results:
        severity_stats[result.matched_ioc.severity] = severity_stats.get(result.matched_ioc.severity, 0) + 1
        findings_by_source.setdefault(result.data_source, []).append(result)

    print("\n ОТЧЕТ ПО ПОИСКУ IoC")
    print("==========================================")
    print(f"Всего найдено совпадений: {len(results)}")

    print("\n СТАТИСТИКА ПО УРОВНЮ:")
    for severity in sorted(severity_stats):
        print(f"  {severity}: {severity_stats[severity]}")

    print("\n ОБНАРУЖЕННЫЕ УГРОЗЫ:")
    for source in sorted(findings_by_source):
        findings = findings_by_source[source]
        if findings:
            print(f"\nИсточник: {source}")
            for finding in findings:
                print(f"  [{finding.matched_ioc.severity}] {finding.matched_ioc.description}")
                print(f"     Тип: {finding.matched_ioc.type}, Значение: {finding.matched_ioc.value}")
                print(f"     Контекст: {finding.context}")


def distribute_data_sources(data_sources: list, size: int) -> list:
    return [data_sources[rank::size] for rank in range(size)]


def main():
    comm = MPI.COMM_WORLD
    rank = comm.Get_rank()
    size = comm.Get_size()

    if rank == 0:
        print(f"🔍 Запуск поиска индикаторов компрометации ({size} процессов)...")

        if os.path.exists(IOC_FEED_PATH) and os.path.exists(DATA_SOURCES_PATH):
            dataset_ready = True
            data_sources = load_data_sources(DATA_SOURCES_PATH)
        else:
            dataset_ready = False
            data_sources = []
            print("Датасет не найден. Сначала запустите: python3 ioc/generate_dataset.py")
    else:
        dataset_ready = None
        data_sources = None

    dataset_ready = comm.bcast(dataset_ready, root=0)
    if not dataset_ready:
        return

    scanner = IOCScanner()
    scanner.load_iocs(IOC_FEED_PATH)

    start_time = MPI.Wtime()

    chunks = comm.scatter(distribute_data_sources(data_sources, size) if rank == 0 else None, root=0)

    if rank == 0:
        print(f"Источников данных для сканирования: {len(data_sources)}")

    local_findings = []
    for source in chunks:
        local_findings.extend(scanner.scan_file(source))

    gathered = comm.gather(local_findings, root=0)

    duration_ms = (MPI.Wtime() - start_time) * 1000

    if rank == 0:
        all_findings = [finding for chunk in gathered for finding in chunk]
        print(f"Время выполнения: {duration_ms:.0f} мс")
        generate_ioc_report(all_findings)


if __name__ == "__main__":
    main()
