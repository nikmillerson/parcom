#!/usr/bin/env python3
import subprocess


def scan_ip(ip):
    print(f"Сканирование {ip}...")

    result = {"ip": ip, "result": "", "success": False}

    try:
        proc = subprocess.run(
            ["nmap", "-sV", "-sC", "-T4", ip],
            capture_output=True,
            text=True,
            stderr=subprocess.DEVNULL,
        )
        result["result"] = proc.stdout
        result["success"] = proc.returncode == 0
    except FileNotFoundError:
        pass

    return result


def generate_ip_range(base_ip, start, end):
    return [f"{base_ip}.{i}" for i in range(start, end + 1)]


def main():
    print("=== Nmap Scanner ===")

    base_ip = "192.168.1"
    start_range = 1
    end_range = 10

    ip_range = generate_ip_range(base_ip, start_range, end_range)
    all_results = []

    print(f"Будет просканировано {len(ip_range)} IP-адресов")
    print(f"Диапазон: {base_ip}.{start_range} - {base_ip}.{end_range}")
    print("========================================\n")

    for ip in ip_range:
        all_results.append(scan_ip(ip))

    print("\n=== РЕЗУЛЬТАТЫ СКАНИРОВАНИЯ ===")

    successful_scans = 0
    for result in all_results:
        print(f"\nРезультаты для {result['ip']}:")
        if result["success"]:
            successful_scans += 1
            print(result["result"])
        else:
            print("Сканирование не удалось или хост недоступен")
        print("----------------------------------------")

    print("\nСТАТИСТИКА:")
    print(f"Успешных сканирований: {successful_scans} из {len(ip_range)}")


if __name__ == "__main__":
    main()
