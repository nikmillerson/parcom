#include <mpi.h>
#ifdef USE_ULFM
#include <mpi-ext.h>
#endif
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <sys/wait.h>
#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <thread>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// Один процесс управляет очередью, остальные выполняют задания nmap.
enum { READY = 1, TASK, RESULT, STOP };
struct Task {
    std::string ip;
    unsigned address;
    int first, last, attempts = 0, state = 0, previousWorker = -1;
    std::string output;
};
struct ScanResult { bool success; double seconds; std::string output; };
struct MpiFailure { int code; };
void check(int code) { if (code != MPI_SUCCESS) throw MpiFailure{code}; }

void send_text(const std::string& text, int dest, int tag, MPI_Comm comm) {
    check(MPI_Send(text.data(), static_cast<int>(text.size()), MPI_CHAR, dest, tag, comm));
}
std::string receive_text(int source, int tag, MPI_Comm comm, MPI_Status& status) {
    check(MPI_Probe(source, tag, comm, &status));
    int count;
    check(MPI_Get_count(&status, MPI_CHAR, &count));
    std::string text(count, '\0');
    check(MPI_Recv(text.data(), count, MPI_CHAR, status.MPI_SOURCE,
                   status.MPI_TAG, comm, MPI_STATUS_IGNORE));
    return text;
}
// MPI вызывает только основной поток ранга. Мастер ждёт до фиксированного срока:
// результат от другого worker не продлевает срок уже выданной задачи.
using Clock = std::chrono::steady_clock;
constexpr int graceSeconds = 5;  // включает 2 секунды на остановку дочернего процесса

[[noreturn]] void fail_stop(MPI_Comm comm, const std::string& why) {
    std::cerr << "MPI: " << why << std::endl;
    MPI_Abort(comm, 3);
    std::abort(); // на случай, если реализация вернула управление
}

std::string receive_until(int tag, MPI_Comm comm, MPI_Status& status,
                          Clock::time_point deadline, const std::string& context) {
    // До Irecv нет активного запроса. Ошибка ULFM дойдёт до внешнего обработчика.
    int available = 0;
    while (!available) {
        if (Clock::now() >= deadline) fail_stop(comm, "Истёк срок ожидания " + context);
        check(MPI_Iprobe(MPI_ANY_SOURCE, tag, comm, &available, &status));
        if (!available) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    int count;
    check(MPI_Get_count(&status, MPI_CHAR, &count));
    if (count < 0) fail_stop(comm, "Некорректный размер сообщения " + context);
    std::string text(static_cast<std::size_t>(count), '\0');
    MPI_Request request = MPI_REQUEST_NULL;
    check(MPI_Irecv(text.data(), count, MPI_CHAR, status.MPI_SOURCE, status.MPI_TAG,
                    comm, &request));
    int done = 0;
    while (!done) {
        const int rc = MPI_Test(&request, &done, MPI_STATUS_IGNORE);
        // Активный запрос ещё владеет буфером text. Разматывать стек в этом случае нельзя.
        if (rc != MPI_SUCCESS && request != MPI_REQUEST_NULL)
            fail_stop(comm, "Ошибка незавершённого приёма " + context);
        check(rc);
        if (!done) {
            if (Clock::now() >= deadline) fail_stop(comm, "Истёк срок передачи " + context);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    return text;
}

int number(const std::string& s, int low, int high) {
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos)
        throw std::runtime_error("Ожидалось целое число: " + s);
    auto n = std::stoll(s);
    if (n < low || n > high) throw std::runtime_error("Число вне диапазона: " + s);
    return static_cast<int>(n);
}

std::vector<Task> load_tasks(const std::string& path) {
    std::ifstream file(path);
    if (!file) throw std::runtime_error("Не удалось открыть " + path);
    std::vector<Task> tasks;
    std::set<std::string> seen;
    std::string line;
    while (std::getline(file, line)) {
        line = line.substr(0, line.find('#'));
        std::istringstream row(line);
        std::string target, ports, extra;
        if (!(row >> target)) continue;
        if (!(row >> ports) || row >> extra)
            throw std::runtime_error("Формат строки: IPv4[/prefix] PORT[-PORT]");
        // В Docker каждый worker проверяет порты только своего контейнера.
        if (target != "127.0.0.1" && target != "127.0.0.1/32")
            throw std::runtime_error("Для локальной проверки ожидается 127.0.0.1");
        auto slash = target.find('/');
        int prefix = slash == std::string::npos ? 32 : number(target.substr(slash+1), 20, 32);
        in_addr address{};
        if (inet_pton(AF_INET, target.substr(0, slash).c_str(), &address) != 1)
            throw std::runtime_error("Неверный IPv4: " + target);
        auto dash = ports.find('-');
        int first = number(ports.substr(0, dash), 1, 65535);
        int last = dash == std::string::npos ? first : number(ports.substr(dash+1), first, 65535);
        unsigned count = 1u << (32-prefix);
        unsigned base = ntohl(address.s_addr) & ~(count-1);
        // В /31 и /32 используются все адреса; в остальных пропускаем network/broadcast.
        for (unsigned h = prefix < 31 ? 1 : 0; h < count-(prefix < 31 ? 1 : 0); ++h) {
            in_addr ip{htonl(base+h)};
            char buf[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &ip, buf, sizeof(buf));
            for (int p = first; p <= last; p += 128) {
                int end = std::min(p+127, last);
                auto key = std::string(buf)+":"+std::to_string(p)+"-"+std::to_string(end);
                if (seen.insert(key).second) tasks.push_back({buf, base+h, p, end, 0, 0, -1, ""});
                if (tasks.size() > 100000) throw std::runtime_error("Более 100000 заданий; разделите файл целей");
            }
        }
    }
    if (file.bad()) throw std::runtime_error("Ошибка чтения файла целей");
    return tasks;
}

// Сети интерфейсов worker нужны для предпочтительного назначения локальных целей.
std::string local_networks() {
    ifaddrs* interfaces = nullptr;
    std::ostringstream out;
    if (getifaddrs(&interfaces) == 0) {
        for (auto* p = interfaces; p; p = p->ifa_next) {
            if (!p->ifa_addr || !p->ifa_netmask || p->ifa_addr->sa_family != AF_INET) continue;
            auto ip = ntohl(reinterpret_cast<sockaddr_in*>(p->ifa_addr)->sin_addr.s_addr);
            auto mask = ntohl(reinterpret_cast<sockaddr_in*>(p->ifa_netmask)->sin_addr.s_addr);
            out << (ip & mask) << ' ' << mask << '\n';
        }
        freeifaddrs(interfaces);
    }
    return out.str();
}
ScanResult scan_ip(const std::string& ip, int first, int last, int rate, int timeout) {
    auto start = std::chrono::steady_clock::now();
    auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count(); };
    if (ip != "127.0.0.1")
        return {false, elapsed(), "Ожидался локальный адрес worker\n"};
    std::string command = "timeout --signal=TERM --kill-after=2s " + std::to_string(timeout) +
        "s nmap -n -Pn -sT -T3 --max-rate " + std::to_string(rate) +
        " -p " + std::to_string(first) + "-" + std::to_string(last) + " " + ip + " 2>&1";
    FILE* pipe = popen(command.c_str(), "r");
    if (!pipe) return {false, elapsed(), "Не удалось запустить nmap\n"};
    std::string output;
    char buffer[4096];
    bool truncated = false;
    while (fgets(buffer, sizeof(buffer), pipe)) {
        if (output.size() < 1024*1024) output += buffer;
        else truncated = true; // Продолжаем читать, чтобы дочерний процесс не заблокировался.
    }
    int status = pclose(pipe);
    if (truncated) output += "\n[Вывод ограничен 1 MiB]\n";
    bool success = status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (!success) output += "\n[Ошибка nmap или превышение времени задания]\n";
    return {success, elapsed(), output};
}

void worker_process(MPI_Comm comm, int timeout) {
    send_text(local_networks(), 0, READY, comm);
    while (true) {
        MPI_Status status;
        auto text = receive_text(0, MPI_ANY_TAG, comm, status);
        if (status.MPI_TAG == STOP) return;
        int id, first, last, rate;
        std::string ip;
        std::istringstream(text) >> id >> ip >> first >> last >> rate;
        auto result = scan_ip(ip, first, last, rate, timeout);
        std::ostringstream message;
        message << id << ' ' << result.success << ' ' << result.seconds << '\n' << result.output;
        send_text(message.str(), 0, RESULT, comm);
    }
}

void master_process(MPI_Comm comm, std::vector<Task>& tasks, int timeout) {
    int size;
    check(MPI_Comm_size(comm, &size));
    std::vector<std::vector<std::pair<unsigned,unsigned>>> networks(size);
    std::vector<int> busy(size, -1), rate(size, 100);
    std::vector<unsigned> previousSubnet(size, 0xffffffffu);
    std::vector<Clock::time_point> deadlines(size);
    std::vector<bool> ready(size, false);
    const auto budget = std::chrono::seconds(timeout + graceSeconds);
    const auto readyDeadline = Clock::now() + budget;
    for (int i = 1; i < size; ++i) {
        MPI_Status status;
        std::istringstream in(receive_until(READY, comm, status, readyDeadline, "READY"));
        const int worker = status.MPI_SOURCE;
        if (worker <= 0 || worker >= size || ready[worker])
            throw std::runtime_error("Неожиданное сообщение READY");
        ready[worker] = true;
        unsigned net, mask;
        while (in >> net >> mask) networks[status.MPI_SOURCE].push_back({net, mask});
    }
    while (true) {
        for (int w = 1; w < size; ++w) {
            if (busy[w] != -1) continue;
            int best = -1, bestScore = -1;
            for (size_t i = 0; i < tasks.size(); ++i) {
                auto& task = tasks[i];
                if (task.state != 0) continue;
                // Повтор отдаём другому worker, если он существует.
                if (size > 2 && task.previousWorker == w) continue;
                int score = (task.address >> 8) == previousSubnet[w] ? 1 : 0;
                for (auto [net, mask] : networks[w])
                    if ((task.address & mask) == net) { score += 2; break; }
                if (score > bestScore) { best = static_cast<int>(i); bestScore = score; }
            }
            if (best == -1) continue;
            auto& t = tasks[best];
            t.state = 1; ++t.attempts; t.previousWorker = w; busy[w] = best;
            previousSubnet[w] = t.address >> 8;
            std::ostringstream text;
            text << best << ' ' << t.ip << ' ' << t.first << ' ' << t.last << ' ' << rate[w];
            deadlines[w] = Clock::now() + budget;
            send_text(text.str(), w, TASK, comm);
            std::cout << "TASK " << best << " -> worker " << w << ": " << t.ip << ':'
                      << t.first << '-' << t.last << " rate=" << rate[w]
                      << " attempt=" << t.attempts << std::endl;
        }
        if (std::none_of(tasks.begin(), tasks.end(), [](auto& t){return t.state < 2;})) break;
        MPI_Status status;
        int nextDue = -1;
        for (int w = 1; w < size; ++w)
            if (busy[w] != -1 && (nextDue == -1 || deadlines[w] < deadlines[nextDue]))
                nextDue = w;
        if (nextDue == -1) throw std::runtime_error("Нет исполнителя, от которого можно ждать RESULT");
        auto text = receive_until(RESULT, comm, status, deadlines[nextDue],
                                  "RESULT (ближайший срок: worker=" + std::to_string(nextDue) +
                                  ", task=" + std::to_string(busy[nextDue]) + ")");
        int id, success;
        double seconds;
        std::istringstream in(text);
        int w = status.MPI_SOURCE;
        if (!(in >> id >> success >> seconds) || id < 0 || static_cast<std::size_t>(id) >= tasks.size()
            || w <= 0 || w >= size || id != busy[w]) throw std::runtime_error("Результат не соответствует назначенному заданию");
        auto& t = tasks[id];
        t.output = text.substr(text.find('\n')+1);
        t.state = success ? 2 : (t.attempts < 3 ? 0 : 3);
        busy[w] = -1;
        // Консервативная регулировка ограничения пакетов/с для следующих заданий.
        if (!success || seconds > timeout*0.75) rate[w] = std::max(25, rate[w]/2);
        else if (seconds < timeout*0.25) rate[w] = std::min(400, rate[w]+25);
        std::cout << (success ? "OK " : "FAIL ") << id << " worker=" << w
                  << " seconds=" << seconds << (t.state == 0 ? " retry queued" : "") << std::endl;
    }
    for (int w = 1; w < size; ++w) send_text("", w, STOP, comm);
}

int main(int argc, char** argv) {
    MPI_Init(&argc, &argv);
    MPI_Comm comm;
    MPI_Comm_dup(MPI_COMM_WORLD, &comm);
    MPI_Comm_set_errhandler(comm, MPI_ERRORS_RETURN);
    int rank, size;
    MPI_Comm_rank(comm, &rank); MPI_Comm_size(comm, &size);
#ifdef USE_ULFM
    const int originalRank = rank; // после shrink новый ранг 0 может быть бывшим worker
#endif
    std::vector<Task> tasks;
    int valid = 1, timeout = 30;
    if (rank == 0) {
        try {
            if (argc < 2 || argc > 3 || size < 2)
                throw std::runtime_error("Запуск: mpirun -np 4 ./mpi_nmap targets.txt [timeout_seconds]; нужно >=2 процессов");
            if (argc == 3) timeout = number(argv[2], 1, 3600);
            tasks = load_tasks(argv[1]);
        } catch (const std::exception& e) { std::cerr << e.what() << '\n'; valid = 0; }
    }
    MPI_Bcast(&valid, 1, MPI_INT, 0, comm);
    MPI_Bcast(&timeout, 1, MPI_INT, 0, comm);
    if (!valid) { MPI_Comm_free(&comm); MPI_Finalize(); return 1; }
    double start = MPI_Wtime();
    try {
        while (true) {
            try {
                if (rank == 0) master_process(comm, tasks, timeout);
                else worker_process(comm, timeout);
                check(MPI_Barrier(comm)); // Workers остаются участниками восстановления до завершения всех.
                break;
            } catch (const MpiFailure& failure) {
#ifdef USE_ULFM
                int errorClass;
                MPI_Error_class(failure.code, &errorClass);
                if (errorClass != MPIX_ERR_PROC_FAILED && errorClass != MPIX_ERR_PROC_FAILED_PENDING &&
                    errorClass != MPIX_ERR_REVOKED) throw;
                check(MPIX_Comm_revoke(comm));
                MPI_Comm repaired;
                check(MPIX_Comm_shrink(comm, &repaired));
                check(MPI_Comm_set_errhandler(repaired, MPI_ERRORS_RETURN));
                check(MPI_Comm_free(&comm));
                comm = repaired;
                check(MPI_Comm_rank(comm, &rank));
                check(MPI_Comm_size(comm, &size));
                int firstSurvivor;
                check(MPI_Allreduce(&originalRank, &firstSurvivor, 1, MPI_INT, MPI_MIN, comm));
                if (firstSurvivor != 0 || size < 2) {
                    // Решение одинаково для всех уцелевших. Новому рангу 0 очередь не досталась.
                    if (rank == 0)
                        std::cerr << (firstSurvivor != 0 ? "Утрачен master и его очередь"
                                                         : "Не осталось workers")
                                  << "; расчёт не завершён" << std::endl;
                    check(MPI_Comm_free(&comm));
                    MPI_Finalize();
                    return 4;
                }
                if (rank == 0) {
                    for (auto& t : tasks) {
                        t.previousWorker = -1;
                        if (t.state == 1) {
                            // Выданная попытка считается, даже если ответ потерян.
                            t.state = t.attempts < 3 ? 0 : 3;
                            if (t.state == 3) t.output = "[Результат не подтверждён; попытки исчерпаны]\n";
                        }
                    }
                    std::cout << "RECOVERY: surviving processes=" << size << "; учтены неподтверждённые задания\n";
                }
#else
                (void)failure;
                throw std::runtime_error("Сбой MPI. Для восстановления процессов нужна сборка USE_ULFM");
#endif
            }
        }
        int failed = 0;
        if (rank == 0) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                auto& t = tasks[i];
                failed += t.state != 2;
                std::cout << "\n=== " << i << ' ' << t.ip << ':' << t.first << '-' << t.last << " ===\n" << t.output;
            }
            std::cout << "\nCompleted=" << tasks.size()-failed << " Failed=" << failed
                      << " Time=" << MPI_Wtime()-start << " s\n";
        }
        check(MPI_Bcast(&failed, 1, MPI_INT, 0, comm));
        MPI_Comm_free(&comm); MPI_Finalize(); return failed ? 2 : 0;
    } catch (const std::exception& e) {
        std::cerr << "Rank " << rank << ": " << e.what() << std::endl;
    } catch (...) { std::cerr << "MPI recovery failed\n"; }
    MPI_Abort(MPI_COMM_WORLD, 1);
    return 1;
}
