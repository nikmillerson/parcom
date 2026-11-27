#include <mpi.h>
#ifdef USE_ULFM
#include <mpi-ext.h>
#endif
#include <cstdlib>
#include <thread>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Count = std::uint64_t;
enum Tag { TASK = 1, RESULT, STOP, BODY };
enum Level { DEBUG, INFO, WARN, ERROR };
struct IOCPattern { std::string type, value, description, severity; };
struct Task {
    int file; Count offset, length, size;
    std::int64_t mtimeSec = 0; int mtimeNsec = -1;
};
struct Hit { int pattern; Count count, first; };
struct ScanResult { bool success = false; double seconds = 0; std::string error; std::vector<Hit> hits; };
struct Skipped : std::runtime_error { using std::runtime_error::runtime_error; };
struct Config { std::string sources, report = "ioc_report.txt"; std::vector<std::string> feeds; Count block = 1024*1024; int level = INFO; int workerTimeout = 120; bool checkMtime = false; };

class Logger {
    int threshold = INFO;
    std::ofstream file;
public:
    void open(const Config& c) {
        threshold = c.level;
        auto path = fs::path(c.report).replace_extension(".log");
        file.open(path);
        if (!file) throw std::runtime_error("Не удалось создать журнал: " + path.string());
    }
    void log(int level, const std::string& message, int rank = 0) {
        if (level < threshold) return;
        const char* names[] = {"DEBUG", "INFO", "WARN", "ERROR"};
        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::ostringstream row;
        row << '[' << std::put_time(std::localtime(&now), "%F %T") << "] [" << names[level]
            << "] [rank " << rank << "] " << message << '\n';
        file << row.str(); file.flush();
        if (!file) throw std::runtime_error("Ошибка записи журнала");
        std::cout << row.str() << std::flush;
    }
};
struct FD {
    int value;
    explicit FD(int fd) : value(fd) {}
    ~FD() { if (value >= 0) close(value); }
    FD(const FD&) = delete;
    FD& operator=(const FD&) = delete;
};

int openRegular(const std::string& path) {
    std::vector<std::string> parts;
    for (const auto& part : fs::absolute(path).relative_path())
        if (!part.empty() && part != ".") parts.push_back(part.string());
    if (parts.empty()) throw Skipped("Каталог вместо файла: " + path);
    FD current(open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (current.value < 0) throw std::runtime_error("Не удалось открыть / ");
    for (size_t i = 0; i < parts.size(); ++i) {
        struct stat st{};
        if (fstatat(current.value, parts[i].c_str(), &st, AT_SYMLINK_NOFOLLOW))
            throw std::runtime_error(path + ": " + std::strerror(errno));
        bool last = i+1 == parts.size();
        if (S_ISLNK(st.st_mode) || (last ? !S_ISREG(st.st_mode) : !S_ISDIR(st.st_mode)))
            throw Skipped("Симлинк, каталог или специальный файл: " + path);
        int flags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | (last ? 0 : O_DIRECTORY);
        int next = openat(current.value, parts[i].c_str(), flags);
        if (next < 0) throw std::runtime_error(path + ": " + std::strerror(errno));
        close(current.value); current.value = next;
    }
    struct stat st{};
    if (fstat(current.value, &st)) throw std::runtime_error("Ошибка fstat: " + path);
    if (!S_ISREG(st.st_mode)) throw Skipped("Тип файла изменился: " + path);
    int result = current.value; current.value = -1;
    return result;
}
std::string readText(const std::string& path) {
    FD fd(openRegular(path));
    std::string text; char buffer[8192];
    for (;;) {
        auto n = read(fd.value, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) throw std::runtime_error("Ошибка чтения: " + path);
        if (n == 0) break;
        if (text.size() + static_cast<size_t>(n) > 16*1024*1024)
            throw std::runtime_error("Файл списка больше 16 MiB: " + path);
        text.append(buffer, static_cast<size_t>(n));
    }
    return text;
}
std::string trim(const std::string& s) {
    auto begin = s.find_first_not_of(" \t\r\n");
    return begin == std::string::npos ? "" : s.substr(begin, s.find_last_not_of(" \t\r\n")-begin+1);
}
std::vector<std::string> splitLine(const std::string& line) {
    std::vector<std::string> fields;
    size_t begin = 0;
    for (;;) {
        auto end = line.find(';', begin);
        fields.push_back(trim(line.substr(begin, end == std::string::npos ? end : end-begin)));
        if (end == std::string::npos) return fields;
        begin = end+1;
    }
}
Config readConfig(int argc, char** argv) {
    if (argc < 3) throw std::runtime_error("Запуск: mpi_ioc sources.txt iocs.txt [ещё_базы.txt] [--log-level INFO] [--block-mib 1] [--worker-timeout 120] [--check-mtime] [--report ioc_report.txt]");
    Config c; c.sources = argv[1];
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg.rfind("--", 0) != 0) { c.feeds.push_back(arg); continue; }
        if (arg == "--check-mtime") { c.checkMtime = true; continue; }
        if (++i == argc) throw std::runtime_error("Нет значения опции " + arg);
        std::string value = argv[i];
        if (arg == "--report") c.report = value;
        else if (arg == "--log-level") {
            const std::vector<std::string> levels = {"DEBUG", "INFO", "WARN", "ERROR"};
            auto it = std::find(levels.begin(), levels.end(), value);
            if (it == levels.end()) throw std::runtime_error("Неизвестный уровень журнала");
            c.level = static_cast<int>(it-levels.begin());
        } else if (arg == "--worker-timeout") {
            if (value.empty() || value.size()>5 || value.find_first_not_of("0123456789")!=std::string::npos ||
                (c.workerTimeout=std::stoi(value))<1 || c.workerTimeout>86400)
                throw std::runtime_error("--worker-timeout: целое число секунд от 1 до 86400");
        } else if (arg == "--block-mib") {
            if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
                throw std::runtime_error("Размер блока должен быть целым числом");
            auto n = std::stoull(value);
            if (n < 1 || n > 64) throw std::runtime_error("Размер блока: 1..64 MiB");
            c.block = n*1024*1024;
        } else throw std::runtime_error("Неизвестная опция " + arg);
    }
    if (c.feeds.empty()) throw std::runtime_error("Не указана база IoC");
    return c;
}

class IOCScanner {
public:
    std::vector<IOCPattern> known_iocs;
    size_t maxLength = 1, invalid = 0, duplicates = 0;
    void load_iocs(const std::vector<std::string>& paths, Logger& log) {
        std::set<std::pair<std::string,std::string>> seen;
        for (const auto& path : paths) {
            std::istringstream feed(readText(path));
            std::string line; size_t number = 0;
            while (std::getline(feed, line)) {
                ++number;
                if (number == 1 && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
                line = trim(line);
                if (line.empty() || line[0] == '#') continue;
                auto fields = splitLine(line);
                IOCPattern ioc{"string", line, "Текстовый индикатор", "MEDIUM"};
                if (fields.size() == 4) ioc = {fields[0],fields[1],fields[2],fields[3]};
                bool type = ioc.type=="string" || ioc.type=="domain" || ioc.type=="ip" || ioc.type=="hash";
                bool severity = ioc.severity=="LOW" || ioc.severity=="MEDIUM" || ioc.severity=="HIGH" || ioc.severity=="CRITICAL";
                if ((fields.size()!=1 && fields.size()!=4) || !type || !severity || ioc.value.empty() ||
                    ioc.value.size()>4096 || line.size()>16384 || line.find('\0')!=std::string::npos) {
                    ++invalid; log.log(WARN, path+":"+std::to_string(number)+": некорректный IoC, пропущен"); continue;
                }
                if (!seen.insert({ioc.type,ioc.value}).second) {
                    ++duplicates; log.log(WARN, path+":"+std::to_string(number)+": повтор IoC, пропущен"); continue;
                }
                maxLength = std::max(maxLength,ioc.value.size());
                known_iocs.push_back(std::move(ioc));
                if (known_iocs.size()>100000) throw std::runtime_error("Более 100000 IoC");
            }
        }
        if (known_iocs.empty()) throw std::runtime_error("Нет корректных IoC для поиска");
    }
    ScanResult scan_data_chunk(const std::string& data, Count offset, Count length) const {
        ScanResult r; r.success = true;
        for (size_t i=0;i<known_iocs.size();++i) {
            size_t pos=0; Hit hit{static_cast<int>(i),0,0};
            while ((pos=data.find(known_iocs[i].value,pos))!=std::string::npos && pos<length) {
                if (!hit.count) hit.first=offset+pos;
                ++hit.count; ++pos; // учитываются и перекрывающиеся вхождения
            }
            if (hit.count) r.hits.push_back(hit);
        }
        return r;
    }
    ScanResult scan_file(const std::string& path, const Task& task) const {
        auto start=std::chrono::steady_clock::now(); ScanResult r;
        try {
            FD fd(openRegular(path)); struct stat before{}, after{};
            if (fstat(fd.value,&before) || before.st_size<0 || static_cast<Count>(before.st_size)!=task.size)
                throw std::runtime_error("Размер файла изменился или отличается на worker: "+path);
            if (task.mtimeNsec >= 0 && (before.st_mtim.tv_sec != task.mtimeSec ||
                before.st_mtim.tv_nsec != task.mtimeNsec))
                throw std::runtime_error("Метка времени отличается от исходной: " + path);
            Count bytes=std::min(task.size-task.offset,task.length+maxLength-1);
            std::string data(static_cast<size_t>(bytes),'\0'); size_t done=0;
            while (done<data.size()) {
                auto n=pread(fd.value,data.data()+done,data.size()-done,static_cast<off_t>(task.offset+done));
                if (n<0 && errno==EINTR) continue;
                if (n<=0) throw std::runtime_error("Не удалось дочитать блок: "+path);
                done+=static_cast<size_t>(n);
            }
            if (fstat(fd.value,&after) || before.st_size!=after.st_size ||
                before.st_mtim.tv_sec!=after.st_mtim.tv_sec || before.st_mtim.tv_nsec!=after.st_mtim.tv_nsec)
                throw std::runtime_error("Файл изменился во время чтения: "+path);
            r=scan_data_chunk(data,task.offset,task.length);
        } catch(const std::exception& e) { r.error=e.what(); }
        r.seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
        return r;
    }
};
void load_data_sources(const Config& c,std::vector<std::string>& files,std::vector<Task>& tasks,
                       int& skipped,int& errors,Logger& log) {
    auto base=fs::absolute(c.sources).parent_path();
    std::istringstream input(readText(c.sources));
    std::set<std::string> seen; std::string line;
    while(std::getline(input,line)) {
        line=trim(line);
        if(line.empty() || line[0]=='#') continue;
        if(line.size()>65536 || line.find('\0')!=std::string::npos) {
            ++errors;log.log(ERROR,"Некорректный путь в списке источников");continue;
        }
        auto path=fs::path(line).is_absolute()?fs::path(line):base/line;
        if(!seen.insert(path.string()).second) continue;
        try {
            FD fd(openRegular(path.string())); struct stat st{};
            if(fstat(fd.value,&st) || st.st_size<0) throw std::runtime_error("Не удалось определить размер: "+path.string());
            Count size=static_cast<Count>(st.st_size);
            Count needed=size==0?1:size/c.block+(size%c.block!=0);
            if(needed>1000000-tasks.size()) throw std::runtime_error("Превышен предел 1000000 блоков: "+path.string());
            int index=static_cast<int>(files.size()); files.push_back(path.string());
            auto addBlock = [&](Count offset, Count length) {
                tasks.push_back({index,offset,length,size,st.st_mtim.tv_sec,
                    c.checkMtime ? static_cast<int>(st.st_mtim.tv_nsec) : -1});
            };
            if(size==0) addBlock(0,0);
            for(Count offset=0;offset<size;offset+=std::min(c.block,size-offset))
                addBlock(offset,std::min(c.block,size-offset));
        } catch(const Skipped& e) { ++skipped;log.log(WARN,e.what()); }
        catch(const std::exception& e) { ++errors;log.log(ERROR,e.what()); }
    }
    std::stable_sort(tasks.begin(),tasks.end(),[](const Task& a,const Task& b){return a.length>b.length;});
    if(tasks.empty()) throw std::runtime_error("Нет доступных обычных файлов для сканирования");
}
constexpr int maxMessage = 32*1024*1024;
using Clock = std::chrono::steady_clock;
struct MpiFailure { int code; const char* call; };

void checkMpi(int code, const char* call) { if (code != MPI_SUCCESS) throw MpiFailure{code, call}; }
#define check(call) checkMpi((call), #call)

[[noreturn]] void abortRun(MPI_Comm comm, int code, const std::string& reason) {
    std::cerr << "[ERROR] " << reason << std::endl;
    MPI_Abort(comm, code);
    std::_Exit(code);
}

#ifdef USE_ULFM
bool lostProcess(int code) {
    int kind;
    check(MPI_Error_class(code, &kind));
    return kind == MPIX_ERR_PROC_FAILED || kind == MPIX_ERR_PROC_FAILED_PENDING ||
           kind == MPIX_ERR_REVOKED;
}
#endif

struct Deadline {
    Clock::time_point at;
    int worker, task;  // task == -1 означает, что ждём подтверждение остановки.
};

void checkDeadline(MPI_Comm comm, const Deadline& limit) {
    if (Clock::now() >= limit.at)
        abortRun(comm, 3, "Таймаут: worker=" + std::to_string(limit.worker) +
                 (limit.task < 0 ? " ожидание STOPPED" : " ожидание RESULT блока " + std::to_string(limit.task)));
}

void waitUntil(MPI_Request& request, MPI_Status& status, MPI_Comm comm, const Deadline& limit) {
    for (;;) {
        checkDeadline(comm, limit);
        int done = 0;
        int rc = MPI_Test(&request, &done, &status);
        if (rc != MPI_SUCCESS) {
#ifdef USE_ULFM
            if (lostProcess(rc)) {
                // При PROC_FAILED_PENDING запрос может остаться активным. Его буфер
                // должен жить до завершения запроса, в том числе при раскрутке стека.
                if (request != MPI_REQUEST_NULL) {
                    const int revoked = MPIX_Comm_revoke(comm);
                    if (revoked != MPI_SUCCESS) abortRun(comm, 1, "Не удалось отозвать коммуникатор");
                    MPI_Wait(&request, MPI_STATUS_IGNORE);
                    if (request != MPI_REQUEST_NULL) abortRun(comm, 1, "Не удалось завершить старый запрос");
                }
                throw MpiFailure{rc, "MPI_Test"};
            }
#endif
            abortRun(comm, 1, "Ошибка MPI_Test: " + std::to_string(rc));
        }
        if (done) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void sendCommand(const std::string& text, int dest, int tag, MPI_Comm comm, const Deadline& limit) {
    if (text.size() > maxMessage) throw std::runtime_error("Слишком большое задание");
    MPI_Request req; MPI_Status status;
    check(MPI_Isend(text.data(), static_cast<int>(text.size()), MPI_CHAR, dest, tag, comm, &req));
    waitUntil(req, status, comm, limit);
}

std::string receiveCommand(MPI_Comm comm, MPI_Status& status) {
    MPI_Message message;
    check(MPI_Mprobe(0, MPI_ANY_TAG, comm, &message, &status));
    int size;
    check(MPI_Get_count(&status, MPI_CHAR, &size));
    if (size < 0 || size > maxMessage) throw std::runtime_error("Некорректный размер задания");
    std::string text(size, '\0');
    check(MPI_Mrecv(text.data(), size, MPI_CHAR, &message, MPI_STATUS_IGNORE));
    return text;
}

void sendReply(const std::string& text, MPI_Comm comm) {
    if (text.size() > maxMessage) throw std::runtime_error("Слишком большой ответ worker");
    int size = static_cast<int>(text.size());
    check(MPI_Send(&size, 1, MPI_INT, 0, RESULT, comm));
    if (size) check(MPI_Send(text.data(), size, MPI_CHAR, 0, BODY, comm));
}

void broadcast_iocs(IOCScanner& scanner,int rank,MPI_Comm comm) {
    std::string text;
    if(rank==0) {
        std::ostringstream out;
        for(const auto& ioc:scanner.known_iocs)
            out<<ioc.type<<' '<<std::quoted(ioc.value)<<' '<<std::quoted(ioc.description)<<' '<<ioc.severity<<'\n';
        text=out.str();
        if(text.size()>32*1024*1024) throw std::runtime_error("База IoC больше 32 MiB после сериализации");
    }
    int size=static_cast<int>(text.size());check(MPI_Bcast(&size,1,MPI_INT,0,comm));
    text.resize(size);check(MPI_Bcast(text.data(),size,MPI_CHAR,0,comm));
    if(rank!=0) {
        std::istringstream in(text); IOCPattern ioc;
        while(in>>ioc.type>>std::quoted(ioc.value)>>std::quoted(ioc.description)>>ioc.severity) {
            scanner.maxLength=std::max(scanner.maxLength,ioc.value.size());
            scanner.known_iocs.push_back(ioc);
        }
    }
}
void worker_process(const IOCScanner& scanner, MPI_Comm comm) {
    for(;;) {
        MPI_Status status; auto message=receiveCommand(comm,status);
        if (status.MPI_TAG == STOP) { sendReply("", comm); return; }
        if (status.MPI_TAG != TASK) throw std::runtime_error("Ожидалось задание");
        int id; Task task{};std::string path;std::istringstream in(message);
        if(!(in>>id>>task.offset>>task.length>>task.size>>task.mtimeSec>>task.mtimeNsec>>std::quoted(path)) ||
           task.offset>task.size || task.length>task.size-task.offset || task.length>64*1024*1024)
            throw std::runtime_error("Некорректное задание");
        auto result=scanner.scan_file(path,task);
        std::ostringstream out;
        out<<id<<' '<<result.success<<' '<<result.seconds<<' '<<std::quoted(result.error)<<'\n';
        for(const auto& hit:result.hits) out<<hit.pattern<<' '<<hit.count<<' '<<hit.first<<'\n';
        sendReply(out.str(), comm);
    }
}
struct Summary {
    std::map<std::pair<int,int>,Hit> hits;
    int failed=0;Count bytes=0;
    void add(const Task& task,const ScanResult& result,Logger& log,int worker) {
        if(!result.success) {++failed;log.log(ERROR,result.error,worker);return;}
        bytes+=task.length;
        for(const auto& hit:result.hits) {
            auto& total=hits[{task.file,hit.pattern}];
            if(total.count==0 || hit.first<total.first) total.first=hit.first;
            total.pattern=hit.pattern; total.count+=hit.count;
        }
    }
};
void master_process(const IOCScanner& scanner, const std::vector<std::string>& files,
                    const std::vector<Task>& tasks, int size, Logger& log, MPI_Comm comm,
                    int timeout, Summary& summary, std::vector<char>& accepted) {
    if (size == 1) {
        for (size_t i=0; i<tasks.size(); ++i) if (!accepted[i]) {
            const auto& t = tasks[i];
            summary.add(t, scanner.scan_file(files[t.file], t), log, 0);
            accepted[i] = true;
        }
        return;
    }
    std::vector<int> busy(size,-1), completed(size,0);
    std::vector<double> workTime(size,0);
    std::set<std::pair<Clock::time_point,int>> pending;
    std::vector<Clock::time_point> due(size);
    auto earliest = [&]() {
        auto [time, w] = *pending.begin();
        return Deadline{time, w, busy[w]};
    };
    size_t next = 0;
    auto assign = [&](int w) {
        while (next < tasks.size() && accepted[next]) ++next;
        due[w] = Clock::now() + std::chrono::seconds(timeout);
        pending.emplace(due[w], w);
        if (next == tasks.size()) {
            busy[w] = -1;
            sendCommand("", w, STOP, comm, earliest());
            return;
        }
        int id=static_cast<int>(next++); busy[w]=id;
        const auto& task=tasks[id];
        std::ostringstream out;
        out<<id<<' '<<task.offset<<' '<<task.length<<' '<<task.size<<' '<<task.mtimeSec<<' '<<task.mtimeNsec<<' '<<std::quoted(files[task.file]);
        sendCommand(out.str(), w, TASK, comm, earliest());
        log.log(DEBUG,"TASK="+std::to_string(id)+" bytes="+std::to_string(task.length),w);
    };
    for (int w=1; w<size; ++w) assign(w);
    while (!pending.empty()) {
        int bytes = 0, count;
        MPI_Request req; MPI_Status status;
        check(MPI_Irecv(&bytes, 1, MPI_INT, MPI_ANY_SOURCE, RESULT, comm, &req));
        waitUntil(req, status, comm, earliest());
        const int sender = status.MPI_SOURCE;
        check(MPI_Get_count(&status, MPI_INT, &count));
        if (count != 1 || sender <= 0 || sender >= size || !pending.count({due[sender],sender}) ||
            bytes < 0 || bytes > maxMessage || ((busy[sender] == -1) != (bytes == 0)))
            throw std::runtime_error("Некорректный заголовок ответа");
        if (!bytes) { pending.erase({due[sender],sender}); continue; }
        std::string message(bytes, '\0');
        check(MPI_Irecv(message.data(), bytes, MPI_CHAR, sender, BODY, comm, &req));
        waitUntil(req, status, comm, earliest());
        check(MPI_Get_count(&status, MPI_CHAR, &count));
        if (count != bytes) throw std::runtime_error("Неполный ответ worker");
        pending.erase({due[sender],sender});
        int id;ScanResult result;std::istringstream in(message);
        if(!(in>>id>>result.success>>result.seconds>>std::quoted(result.error)) || id<0 ||
           id>=static_cast<int>(tasks.size()) || id!=busy[status.MPI_SOURCE])
            throw std::runtime_error("Некорректный ответ worker");
        Hit hit;
        while(in>>hit.pattern>>hit.count>>hit.first) {
            if(hit.pattern<0 || hit.pattern>=static_cast<int>(scanner.known_iocs.size()))
                throw std::runtime_error("Некорректный номер IoC");
            result.hits.push_back(hit);
        }
        int w=status.MPI_SOURCE;
        summary.add(tasks[id],result,log,w);
        accepted[id]=true; ++completed[w];workTime[w]+=result.seconds;
        log.log(DEBUG,"RESULT="+std::to_string(id)+" success="+std::to_string(result.success),w);
        assign(w);
    }
    for(int w=1;w<size;++w)
        log.log(INFO,"Blocks="+std::to_string(completed[w])+" WorkSeconds="+std::to_string(workTime[w]),w);
}
void generate_ioc_report(const Config& c,const IOCScanner& scanner,const std::vector<std::string>& files,
                         const Summary& summary,int skipped,int errors,size_t blocks,double seconds) {
    std::ofstream report(c.report);
    if(!report) throw std::runtime_error("Не удалось создать отчёт: "+c.report);
    std::map<std::string,Count> severities;Count count=0;
    for(const auto& [key,hit]:summary.hits) {
        const auto& ioc=scanner.known_iocs[key.second];
        count+=hit.count;severities[ioc.severity]+=hit.count;
        report<<"FILE "<<std::quoted(files[key.first])<<" IOC "<<std::quoted(ioc.value)
              <<" TYPE "<<ioc.type<<" SEVERITY "<<ioc.severity<<" COUNT "<<hit.count
              <<" FIRST_BYTE "<<hit.first<<" DESCRIPTION "<<std::quoted(ioc.description)<<'\n';
    }
    for(const auto& [severity,total]:severities) report<<severity<<'='<<total<<'\n';
    std::ostringstream totals;
    totals<<"Files="<<files.size()<<" Blocks="<<blocks<<" FailedBlocks="<<summary.failed
          <<" SkippedSources="<<skipped<<" SourceErrors="<<errors<<" InvalidIoCs="<<scanner.invalid
          <<" DuplicateIoCs="<<scanner.duplicates<<" Matches="<<count<<" Bytes="<<summary.bytes
          <<" ScanSeconds="<<std::fixed<<std::setprecision(6)<<seconds<<'\n';
    report<<totals.str();report.close();
    if(!report) throw std::runtime_error("Ошибка записи отчёта");
    std::cout<<totals.str()<<"Report: "<<fs::absolute(c.report)<<std::endl;
}
int main(int argc,char** argv) {
    if (MPI_Init(&argc, &argv) != MPI_SUCCESS) return 1;
    MPI_Comm comm = MPI_COMM_NULL;
    int rank = -1, size = 0;
    try {
        check(MPI_Comm_set_errhandler(MPI_COMM_WORLD, MPI_ERRORS_RETURN));
        check(MPI_Comm_dup(MPI_COMM_WORLD, &comm));
        check(MPI_Comm_rank(comm, &rank));
        check(MPI_Comm_size(comm, &size));
        Config config;Logger log;IOCScanner scanner;
        std::vector<std::string> files;std::vector<Task> tasks;
        int valid=1,skipped=0,errors=0;
        if(rank==0) {
            try {
                config=readConfig(argc,argv);log.open(config);
                scanner.load_iocs(config.feeds,log);
                load_data_sources(config,files,tasks,skipped,errors,log);
                log.log(INFO,"IoCs="+std::to_string(scanner.known_iocs.size())+
                        " Files="+std::to_string(files.size())+" Blocks="+std::to_string(tasks.size()));
            } catch(const std::exception& e) {std::cerr<<"[ERROR] "<<e.what()<<std::endl;valid=0;}
        }
        check(MPI_Bcast(&valid,1,MPI_INT,0,comm));
        if (!valid) { check(MPI_Comm_free(&comm)); MPI_Finalize(); return 1; }
        broadcast_iocs(scanner,rank,comm);
        double start=MPI_Wtime(); Summary summary;
        std::vector<char> accepted(tasks.size(), false);
#ifdef USE_ULFM
        const int originalRank = rank;
        unsigned sameSizeRevokes = 0;
#endif
        for (;;) {
            try {
                if (rank==0) master_process(scanner,files,tasks,size,log,comm,config.workerTimeout,summary,accepted);
                else worker_process(scanner,comm);
#ifdef USE_ULFM
                // STOP закрывает работу одного ранга. Рабочий может уйти в финал
                // только после того, как диспетчер подтвердил завершение всей очереди.
                int closed = (rank == 0);
                check(MPI_Bcast(&closed, 1, MPI_INT, 0, comm));
                int ok = 1;
                check(MPIX_Comm_agree(comm, &ok));
#endif
                break;
            } catch (const MpiFailure& failure) {
#ifdef USE_ULFM
                if (!lostProcess(failure.code)) throw;
                check(MPIX_Comm_revoke(comm));
                MPI_Comm repaired;
                check(MPIX_Comm_shrink(comm, &repaired));
                check(MPI_Comm_free(&comm));
                comm = repaired;
                check(MPI_Comm_set_errhandler(comm, MPI_ERRORS_RETURN));
                const int oldSize = size;
                check(MPI_Comm_rank(comm, &rank));
                check(MPI_Comm_size(comm, &size));
                int firstOriginal;
                check(MPI_Allreduce(&originalRank, &firstOriginal, 1, MPI_INT, MPI_MIN, comm));
                sameSizeRevokes = oldSize == size ? sameSizeRevokes + 1 : 0;
                if (firstOriginal != 0 || sameSizeRevokes >= 3) {
                    if (!rank) std::cerr << (firstOriginal != 0 ? "Утрачен диспетчер и его очередь"
                        : "Три отзыва подряд без изменения состава") << std::endl;
                    check(MPI_Comm_free(&comm)); MPI_Finalize(); return 4;
                }
                if (!rank) log.log(WARN, "Новый коммуникатор: рангов=" + std::to_string(size) +
                    ". Повторяем только неподтверждённые блоки.");
#else
                (void)failure;
                throw;
#endif
            }
        }
        int exitCode=0;
        if(rank==0) {
            generate_ioc_report(config,scanner,files,summary,skipped,errors,tasks.size(),MPI_Wtime()-start);
            exitCode=summary.failed || errors ? 2 : 0;
        }
        check(MPI_Bcast(&exitCode,1,MPI_INT,0,comm));
        check(MPI_Comm_free(&comm));
        MPI_Finalize(); return exitCode;
    } catch (const MpiFailure& failure) {
        char why[MPI_MAX_ERROR_STRING]; int n = 0;
        MPI_Error_string(failure.code, why, &n);
        abortRun(comm == MPI_COMM_NULL ? MPI_COMM_WORLD : comm, 1,
                 "rank=" + std::to_string(rank) + ": " + failure.call + ": " + std::string(why, n));
    } catch (const std::exception& e) {
        abortRun(comm == MPI_COMM_NULL ? MPI_COMM_WORLD : comm, 1, "rank=" + std::to_string(rank) + ": " + e.what());
    }
}
