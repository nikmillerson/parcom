import argparse
from pathlib import Path

KNOWN_IOCS = [
    ("hash", "malware_hash_12345", "Known ransomware signature", "CRITICAL"),
    ("domain", "evil-domain.com", "C&C server domain", "HIGH"),
    ("ip", "192.168.77.100", "Malicious IP address", "HIGH"),
    ("string", "ransomware", "Ransomware signature string", "MEDIUM"),
    ("hash", "trojan_hash_67890", "Trojan horse signature", "HIGH"),
    ("domain", "suspicious-site.org", "Phishing domain", "MEDIUM"),
    ("ip", "10.0.99.200", "Botnet C&C server", "CRITICAL"),
    ("string", "backdoor", "Backdoor signature", "HIGH"),
]

TEST_FILES = {
    "log_files/auth.log":
        "User login: admin\n"
        "Failed login attempt from 192.168.77.100\n"
        "User logout: admin\n",
    "log_files/system.log":
        "System started\n"
        "Process malware_hash_12345 detected\n"
        "System updated\n",
    "log_files/network.log":
        "Connection to evil-domain.com established\n"
        "DNS query suspicious-site.org\n"
        "Blocked traffic from 10.0.99.200\n",
    "config_files/system.conf":
        "hostname=evil-domain.com\n"
        "port=8080\n"
        "user=backdoor_user\n",
    "config_files/network.conf":
        "proxy=evil-domain.com\n"
        "allowlist=suspicious-site.org\n"
        "timeout=30\n",
    "memory_dumps/process1.mem":
        "PROCESS: svchost\n"
        "MODULE: ransomware_payload.dll\n"
        "HASH: malware_hash_12345\n",
    "memory_dumps/process2.mem":
        "PROCESS: explorer\n"
        "STRING: backdoor detected in memory\n"
        "HASH: trojan_hash_67890\n",
    "network_captures/capture1.pcap":
        "GET http://evil-domain.com/payload HTTP/1.1\n"
        "Host: evil-domain.com\n"
        "SRC: 192.168.77.100\n",
    "network_captures/capture2.pcap":
        "POST http://10.0.99.200/gate.php\n"
        "User-Agent: backdoor-client\n",
    "registry_dumps/user.reg":
        "[HKEY_CURRENT_USER\\Run]\n"
        "\"Update\"=\"C:\\Temp\\ransomware.exe\"\n",
    "registry_dumps/system.reg":
        "[HKEY_LOCAL_MACHINE\\Services]\n"
        "\"BackdoorSvc\"=\"backdoor service\"\n",
    "temp_files/temp1.tmp":
        "tmp cache: ransomware note encrypted\n",
    "temp_files/temp2.tmp":
        "hash=malware_hash_12345\n"
        "hash=trojan_hash_67890\n",
    "browser_history/history.dat":
        "visit: http://evil-domain.com/login\n"
        "visit: http://suspicious-site.org/free\n",
    "email_archive/emails.mbox":
        "From: noreply@suspicious-site.org\n"
        "Subject: Your account\n"
        "Body: run ransomware decryptor\n",
}



def main():
    parser = argparse.ArgumentParser(description="Создать учебный набор IoC")
    parser.add_argument("--output", type=Path, default=Path(__file__).resolve().parent / "dataset")
    parser.add_argument("--copies", type=int, default=1)
    parser.add_argument("--repeat", type=int, default=1)
    args = parser.parse_args()
    if not 1 <= args.copies <= 10000 or not 1 <= args.repeat <= 100000:
        parser.error("copies: 1..10000, repeat: 1..100000")
    root = args.output.resolve(); root.mkdir(parents=True, exist_ok=True)
    sources = []
    matches = 0
    for copy in range(args.copies):
        for name, content in TEST_FILES.items():
            relative = Path("data") / str(copy) / name
            target = root / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open("w", encoding="utf-8") as file:
                for _ in range(args.repeat): file.write(content)
            sources.append(relative.as_posix())
            matches += sum(content.count(ioc[1]) for ioc in KNOWN_IOCS) * args.repeat
    (root / "iocs.txt").write_text("".join(";".join(ioc) + "\n" for ioc in KNOWN_IOCS), encoding="utf-8")
    (root / "sources.txt").write_text("\n".join(sources) + "\n", encoding="utf-8")
    print(f"Dataset: {root}")
    print(f"Files={len(sources)} IoCs={len(KNOWN_IOCS)} ExpectedMatches={matches}")
    print("Пути в sources.txt заданы относительно самого sources.txt.")


if __name__ == "__main__": main()
