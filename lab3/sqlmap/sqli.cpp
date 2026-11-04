#include <mpi.h>
#ifdef USE_ULFM
#include <mpi-ext.h>
#endif
#include "xml_parser.h"
#include <sys/wait.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

// Rank 0 хранит очередь, один worker выполняет одну проверку sqlmap за раз
enum Tag { READY = 1, TASK, RESULT, STOP };
enum State { PENDING, RUNNING, DONE, FAILED };
enum Finding { UNKNOWN, NOT_FOUND, FOUND, DRY_RUN };
struct ScanResult { bool success = false; int finding = UNKNOWN; double seconds = 0; std::string output; };
struct Task { TargetInfo target; State state = PENDING; int attempts = 0; ScanResult result; };
struct Config { int level = 1, risk = 1, timeout = 300; bool dryRun = false; std::string cookie; };
struct MpiFailure { int code; };
void check(int code) { if (code != MPI_SUCCESS) throw MpiFailure{code}; }

void sendText(const std::string& text, int dest, int tag, MPI_Comm comm) {
    check(MPI_Send(text.data(), static_cast<int>(text.size()), MPI_CHAR, dest, tag, comm));
}
std::string receiveText(int source, int tag, MPI_Comm comm, MPI_Status& status) {
    check(MPI_Probe(source, tag, comm, &status));
    int count;
    check(MPI_Get_count(&status, MPI_CHAR, &count));
    if (count < 0 || count > 4*1024*1024) throw std::runtime_error("Некорректный размер MPI-сообщения");
    std::string text(count, '\0');
    check(MPI_Recv(text.data(), count, MPI_CHAR, status.MPI_SOURCE, status.MPI_TAG, comm, MPI_STATUS_IGNORE));
    return text;
}
std::string shellQuote(const std::string& value) {
    if (value.find('\0') != std::string::npos) throw std::runtime_error("Нулевой байт в аргументе");
    std::string result = "'";
    for (char c : value) result += c == '\'' ? "'\\''" : std::string(1, c);
    return result + "'";
}
Config readConfig(int argc, char** argv) {
    if (argc < 3 || argc > 6)
        throw std::runtime_error("Запуск: mpi_sqli targets.xml quick|deep|aggressive [секунды] [cookies.txt|-] [--dry-run]");
    Config config;
    std::string profile = argv[2];
    if (profile == "deep") { config.level = 3; config.risk = 2; }
    else if (profile == "aggressive") { config.level = 5; config.risk = 3; }
    else if (profile != "quick") throw std::runtime_error("Неизвестный профиль");
    if (argc >= 4) {
        std::string seconds = argv[3];
        if (seconds.empty() || seconds.find_first_not_of("0123456789") != std::string::npos)
            throw std::runtime_error("Таймаут должен быть целым числом");
        auto n = std::stoll(seconds);
        if (n < 1 || n > 86400) throw std::runtime_error("Таймаут: 1..86400 секунд");
        config.timeout = static_cast<int>(n);
    }
    if (argc == 6) {
        if (std::string(argv[5]) != "--dry-run") throw std::runtime_error("Ожидался --dry-run");
        config.dryRun = true;
    }
    if (argc >= 5 && std::string(argv[4]) != "-") {
        std::ifstream file(argv[4]);
        if (!file || !std::getline(file, config.cookie)) throw std::runtime_error("Не удалось прочитать cookies");
        if (!config.cookie.empty() && config.cookie.back() == '\r') config.cookie.pop_back();
        if (config.cookie.size() > 65536) throw std::runtime_error("Слишком длинная строка cookies");
        shellQuote(config.cookie);
    }
    return config;
}

class SQLMapRunner {
public:
    ScanResult scan(const TargetInfo& target, const Config& config) const {
        if (config.dryRun) return {true, DRY_RUN, 0, "DRY_RUN: sqlmap не запускался\n"};
        auto start = std::chrono::steady_clock::now();
        // Каждая попытка имеет отдельный каталог, чтобы процессы не делили session.sqlite
        char directory[] = "/tmp/mpi-sqlmap-XXXXXX";
        if (!mkdtemp(directory)) throw std::runtime_error("Не удалось создать каталог sqlmap");
        struct Cleanup {
            const char* path;
            ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
        } cleanup{directory};
        std::string command = "timeout --signal=TERM --kill-after=2s " + std::to_string(config.timeout) +
            "s sqlmap -u " + shellQuote(target.url) + " --batch --disable-coloring --threads=1"
            " --timeout=10 --retries=1 --level=" + std::to_string(config.level) +
            " --risk=" + std::to_string(config.risk) + " --output-dir=" + shellQuote(directory);
        if (!target.data.empty()) command += " --data=" + shellQuote(target.data);
        if (!config.cookie.empty()) command += " --cookie=" + shellQuote(config.cookie);
        command += " 2>&1";
        FILE* pipe = popen(command.c_str(), "r");
        if (!pipe) throw std::runtime_error("Не удалось запустить sqlmap");
        ScanResult result;
        char buffer[4096];
        bool truncated = false;
        try {
            while (fgets(buffer, sizeof(buffer), pipe)) {
                if (result.output.size() < 1024*1024) result.output += buffer;
                else truncated = true; // Дочитываем канал, не блокируя sqlmap на записи
            }
        } catch (...) { pclose(pipe); throw; }
        bool readError = ferror(pipe);
        int status = pclose(pipe);
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
        bool positive = result.output.find("sqlmap identified the following injection point") != std::string::npos;
        bool negative = result.output.find("all tested parameters do not appear to be injectable") != std::string::npos;
        bool toolError = false;
        std::istringstream lines(result.output);
        std::string line;
        while (std::getline(lines, line)) {
            bool error = line.find("[CRITICAL]") != std::string::npos || line.find("[ERROR]") != std::string::npos;
            if (error && line.find("all tested parameters do not appear to be injectable") == std::string::npos)
                toolError = true;
        }
        result.finding = positive ? FOUND : UNKNOWN;
        int exitCode = status != -1 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        bool normalExit = exitCode == 0 || (exitCode == 1 && negative && !positive);
        result.success = normalExit && !readError && !truncated && !toolError && (positive || negative);
        if (result.success && !positive) result.finding = NOT_FOUND;
        if (truncated) result.output += "\n[Вывод превышает 1 MiB; проверка неполная]\n";
        if (!result.success) result.output += "\n[ERROR: таймаут, ошибка или нет однозначного результата sqlmap]\n";
        return result;
    }
};

void workerProcess(MPI_Comm comm) {
    sendText("", 0, READY, comm);
    SQLMapRunner runner;
    for (;;) {
        MPI_Status status;
        std::string message = receiveText(0, MPI_ANY_TAG, comm, status);
        if (status.MPI_TAG == STOP) return;
        int id;
        TargetInfo target;
        Config config;
        std::istringstream in(message);
        if (!(in >> id >> config.level >> config.risk >> config.timeout >> config.dryRun
              >> std::quoted(target.url) >> std::quoted(target.data) >> std::quoted(config.cookie)))
            throw std::runtime_error("Некорректное задание");
        ScanResult result;
        try { result = runner.scan(target, config); }
        catch (const std::exception& e) { result.output = std::string("Ошибка worker: ") + e.what(); }
        std::ostringstream out;
        out << id << ' ' << result.success << ' ' << result.finding << ' ' << result.seconds << '\n' << result.output;
        sendText(out.str(), 0, RESULT, comm);
    }
}

void masterProcess(MPI_Comm comm, std::vector<Task>& tasks, const Config& config, double start) {
    int size;
    check(MPI_Comm_size(comm, &size));
    std::vector<int> busy(size, -1), completed(size, 0);
    std::vector<double> assigned(size, 0), workTime(size, 0);
    for (int w = 1; w < size; ++w) {
        MPI_Status status;
        receiveText(w, READY, comm, status);
    }
    double lastStats = -1;
    for (;;) {
        for (int w = 1; w < size; ++w) {
            if (busy[w] != -1) continue;
            auto it = std::find_if(tasks.begin(), tasks.end(), [](const Task& t) { return t.state == PENDING; });
            if (it == tasks.end()) break;
            int id = static_cast<int>(it - tasks.begin());
            it->state = RUNNING; ++it->attempts; busy[w] = id; assigned[w] = MPI_Wtime();
            std::ostringstream out;
            out << id << ' ' << config.level << ' ' << config.risk << ' ' << config.timeout << ' ' << config.dryRun
                << ' ' << std::quoted(it->target.url) << ' ' << std::quoted(it->target.data) << ' ' << std::quoted(config.cookie);
            sendText(out.str(), w, TASK, comm);
            std::cout << "TASK " << id << " -> worker " << w << " attempt=" << it->attempts << std::endl;
        }
        int finished = 0, failed = 0, found = 0, active = 0;
        for (const auto& task : tasks) {
            finished += task.state == DONE || task.state == FAILED;
            failed += task.state == FAILED;
            found += task.result.finding == FOUND;
        }
        for (int w = 1; w < size; ++w) active += busy[w] != -1;
        double now = MPI_Wtime();
        if (now - lastStats >= 1 || finished == static_cast<int>(tasks.size())) {
            std::cout << "STATS finished=" << finished << '/' << tasks.size() << " failed=" << failed
                      << " vulnerable_targets=" << found << " busy=" << active << '/' << size-1
                      << " seconds=" << std::fixed << std::setprecision(1) << now-start << '\n';
            for (int w = 1; w < size; ++w)
                std::cout << "  worker=" << w << " task=" << busy[w] << " attempts_done=" << completed[w]
                          << " work_seconds=" << workTime[w] + (busy[w] == -1 ? 0 : now-assigned[w]) << '\n';
            std::cout << std::flush;
            lastStats = now;
        }
        if (finished == static_cast<int>(tasks.size())) break;
        int available;
        MPI_Status status;
        check(MPI_Iprobe(MPI_ANY_SOURCE, RESULT, comm, &available, &status));
        if (!available) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }
        std::string message = receiveText(status.MPI_SOURCE, RESULT, comm, status);
        int id;
        ScanResult result;
        std::istringstream in(message);
        if (!(in >> id >> result.success >> result.finding >> result.seconds) || id < 0 ||
            id >= static_cast<int>(tasks.size()) || busy[status.MPI_SOURCE] != id ||
            result.finding < UNKNOWN || result.finding > DRY_RUN)
            throw std::runtime_error("Некорректный ответ worker");
        result.output = message.substr(message.find('\n')+1);
        Task& task = tasks[id];
        if (task.result.finding == FOUND && result.finding != FOUND) {
            result.finding = FOUND;
            result.output = task.result.output + "\n=== Следующая попытка ===\n" + result.output;
        }
        task.result = std::move(result);
        task.state = task.result.success ? DONE : (task.attempts < 3 ? PENDING : FAILED);
        int w = status.MPI_SOURCE;
        workTime[w] += MPI_Wtime()-assigned[w]; ++completed[w]; busy[w] = -1;
        std::cout << (task.result.success ? "OK " : "ERROR ") << id
                  << (task.state == PENDING ? " retry queued" : "") << std::endl;
    }
    for (int w = 1; w < size; ++w) sendText("", w, STOP, comm);
}

int writeReport(const std::vector<Task>& tasks, const Config& config, double seconds) {
    std::ofstream report("sqlmap_report.txt");
    if (!report) throw std::runtime_error("Не удалось создать sqlmap_report.txt");
    report << "MPI sqlmap: level=" << config.level << " risk=" << config.risk
           << " dry_run=" << config.dryRun << " seconds=" << seconds << '\n';
    int failed = 0, found = 0;
    const char* labels[] = {"UNKNOWN", "NOT_FOUND_IN_THIS_SCAN", "FOUND", "DRY_RUN"};
    for (size_t i = 0; i < tasks.size(); ++i) {
        const auto& t = tasks[i];
        failed += t.state == FAILED; found += t.result.finding == FOUND;
        report << "\n=== Task " << i << " " << t.target.url << " ===\n"
               << "Status=" << (t.state == DONE ? "OK" : "FAILED") << " Finding=" << labels[t.result.finding]
               << " Attempts=" << t.attempts << " LastSeconds=" << t.result.seconds << '\n' << t.result.output << '\n';
        std::cout << "TARGET " << i << ' ' << labels[t.result.finding] << ' ' << t.target.url << '\n';
    }
    report << "\nCompleted=" << tasks.size()-failed << " Failed=" << failed << " VulnerableTargets=" << found << '\n';
    report.close();
    if (!report) throw std::runtime_error("Ошибка записи отчёта");
    std::cout << "Completed=" << tasks.size()-failed << " Failed=" << failed << " VulnerableTargets=" << found
              << " Time=" << seconds << " s\nОтчёт: " << std::filesystem::absolute("sqlmap_report.txt") << std::endl;
    return failed ? 2 : 0;
}

int main(int argc, char** argv) {
    MPI_Init(&argc, &argv);
    MPI_Comm comm;
    MPI_Comm_dup(MPI_COMM_WORLD, &comm);
    MPI_Comm_set_errhandler(comm, MPI_ERRORS_RETURN);
    int rank, size;
    MPI_Comm_rank(comm, &rank); MPI_Comm_size(comm, &size);
    std::vector<Task> tasks;
    Config config;
    int valid = 1;
    if (rank == 0) {
        try {
            if (size < 2) throw std::runtime_error("Нужны минимум два MPI-процесса");
            config = readConfig(argc, argv);
            XMLParser parser;
            for (auto& target : parser.parseFile(argv[1])) tasks.push_back({std::move(target), PENDING, 0, {}});
            if (tasks.empty()) throw std::runtime_error("Файл целей пуст");
            std::cout << "Targets=" << tasks.size() << " Workers=" << size-1 << " Level=" << config.level
                      << " Risk=" << config.risk << " DryRun=" << config.dryRun << std::endl;
        } catch (const std::exception& e) { std::cerr << e.what() << std::endl; valid = 0; }
    }
    MPI_Bcast(&valid, 1, MPI_INT, 0, comm);
    if (!valid) { MPI_Comm_free(&comm); MPI_Finalize(); return 1; }
    double start = MPI_Wtime();
    try {
        for (;;) {
            try {
                if (rank == 0) masterProcess(comm, tasks, config, start);
                else workerProcess(comm);
                check(MPI_Barrier(comm));
                break;
            } catch (const MpiFailure& failure) {
#ifdef USE_ULFM
                int errorClass;
                MPI_Error_class(failure.code, &errorClass);
                if (errorClass != MPIX_ERR_PROC_FAILED && errorClass != MPIX_ERR_PROC_FAILED_PENDING &&
                    errorClass != MPIX_ERR_REVOKED) throw;
                MPIX_Comm_revoke(comm);
                MPI_Comm repaired;
                check(MPIX_Comm_shrink(comm, &repaired));
                MPI_Comm_set_errhandler(repaired, MPI_ERRORS_RETURN);
                int oldRank = rank, firstSurvivor;
                check(MPI_Allreduce(&oldRank, &firstSurvivor, 1, MPI_INT, MPI_MIN, repaired));
                if (firstSurvivor != 0) throw std::runtime_error("Потерян диспетчер; нужен новый запуск");
                MPI_Comm_free(&comm); comm = repaired;
                check(MPI_Comm_rank(comm, &rank)); check(MPI_Comm_size(comm, &size));
                if (size < 2) throw std::runtime_error("Не осталось рабочих процессов");
                if (rank == 0) {
                    for (auto& task : tasks) if (task.state == RUNNING) { task.state = PENDING; --task.attempts; }
                    std::cout << "RECOVERY: processes=" << size << "; unfinished tasks requeued" << std::endl;
                }
#else
                (void)failure;
                throw std::runtime_error("Сбой MPI: для восстановления нужна сборка USE_ULFM и запуск --with-ft ulfm");
#endif
            }
        }
        int exitCode = rank == 0 ? writeReport(tasks, config, MPI_Wtime()-start) : 0;
        check(MPI_Bcast(&exitCode, 1, MPI_INT, 0, comm));
        MPI_Comm_free(&comm); MPI_Finalize(); return exitCode;
    } catch (const std::exception& e) { std::cerr << "Rank " << rank << ": " << e.what() << std::endl; }
    catch (...) { std::cerr << "Ошибка MPI или восстановления коммуникатора\n"; }
    MPI_Abort(MPI_COMM_WORLD, 1);
    return 1;
}
