#include <mpi.h>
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
enum Tag { TASK = 1, RESULT, STOP };
enum Level { DEBUG, INFO, WARN, ERROR };
struct IOCPattern { std::string type, value, description, severity; };
struct Task { int file; Count offset, length, size; };
struct Hit { int pattern; Count count, first; };
struct ScanResult { bool success = false; double seconds = 0; std::string error; std::vector<Hit> hits; };
struct Skipped : std::runtime_error { using std::runtime_error::runtime_error; };
struct Config { std::string sources, report = "ioc_report.txt"; std::vector<std::string> feeds; Count block = 1024*1024; int level = INFO; };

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
    if (argc < 3) throw std::runtime_error("Запуск: mpi_ioc sources.txt iocs.txt [ещё_базы.txt] [--log-level INFO] [--block-mib 1] [--report ioc_report.txt]");
    Config c; c.sources = argv[1];
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg.rfind("--", 0) != 0) { c.feeds.push_back(arg); continue; }
        if (++i == argc) throw std::runtime_error("Нет значения опции " + arg);
        std::string value = argv[i];
        if (arg == "--report") c.report = value;
        else if (arg == "--log-level") {
            const std::vector<std::string> levels = {"DEBUG", "INFO", "WARN", "ERROR"};
            auto it = std::find(levels.begin(), levels.end(), value);
            if (it == levels.end()) throw std::runtime_error("Неизвестный уровень журнала");
            c.level = static_cast<int>(it-levels.begin());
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
            if(size==0) tasks.push_back({index,0,0,0});
            for(Count offset=0;offset<size;offset+=std::min(c.block,size-offset))
                tasks.push_back({index,offset,std::min(c.block,size-offset),size});
        } catch(const Skipped& e) { ++skipped;log.log(WARN,e.what()); }
        catch(const std::exception& e) { ++errors;log.log(ERROR,e.what()); }
    }
    std::stable_sort(tasks.begin(),tasks.end(),[](const Task& a,const Task& b){return a.length>b.length;});
    if(tasks.empty()) throw std::runtime_error("Нет доступных обычных файлов для сканирования");
}
void check(int code) {if(code!=MPI_SUCCESS) throw std::runtime_error("Ошибка MPI-коммуникации");}
void sendText(const std::string& text,int dest,int tag) {
    if(text.size()>32*1024*1024) throw std::runtime_error("MPI-сообщение больше 32 MiB");
    check(MPI_Send(text.data(),static_cast<int>(text.size()),MPI_CHAR,dest,tag,MPI_COMM_WORLD));
}
std::string receiveText(int source,int tag,MPI_Status& status) {
    check(MPI_Probe(source,tag,MPI_COMM_WORLD,&status)); int size;
    check(MPI_Get_count(&status,MPI_CHAR,&size));
    if(size<0 || size>32*1024*1024) throw std::runtime_error("Некорректный размер MPI-сообщения");
    std::string text(size,'\0');
    check(MPI_Recv(text.data(),size,MPI_CHAR,status.MPI_SOURCE,status.MPI_TAG,MPI_COMM_WORLD,MPI_STATUS_IGNORE));
    return text;
}
void broadcast_iocs(IOCScanner& scanner,int rank) {
    std::string text;
    if(rank==0) {
        std::ostringstream out;
        for(const auto& ioc:scanner.known_iocs)
            out<<ioc.type<<' '<<std::quoted(ioc.value)<<' '<<std::quoted(ioc.description)<<' '<<ioc.severity<<'\n';
        text=out.str();
        if(text.size()>32*1024*1024) throw std::runtime_error("База IoC больше 32 MiB после сериализации");
    }
    int size=static_cast<int>(text.size());check(MPI_Bcast(&size,1,MPI_INT,0,MPI_COMM_WORLD));
    text.resize(size);check(MPI_Bcast(text.data(),size,MPI_CHAR,0,MPI_COMM_WORLD));
    if(rank!=0) {
        std::istringstream in(text); IOCPattern ioc;
        while(in>>ioc.type>>std::quoted(ioc.value)>>std::quoted(ioc.description)>>ioc.severity) {
            scanner.maxLength=std::max(scanner.maxLength,ioc.value.size());
            scanner.known_iocs.push_back(ioc);
        }
    }
}
void worker_process(const IOCScanner& scanner) {
    for(;;) {
        MPI_Status status; auto message=receiveText(0,MPI_ANY_TAG,status);
        if(status.MPI_TAG==STOP) return;
        int id; Task task{};std::string path;std::istringstream in(message);
        if(!(in>>id>>task.offset>>task.length>>task.size>>std::quoted(path)) ||
           task.offset>task.size || task.length>task.size-task.offset || task.length>64*1024*1024)
            throw std::runtime_error("Некорректное задание");
        auto result=scanner.scan_file(path,task);
        std::ostringstream out;
        out<<id<<' '<<result.success<<' '<<result.seconds<<' '<<std::quoted(result.error)<<'\n';
        for(const auto& hit:result.hits) out<<hit.pattern<<' '<<hit.count<<' '<<hit.first<<'\n';
        sendText(out.str(),0,RESULT);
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
Summary master_process(const IOCScanner& scanner,const std::vector<std::string>& files,
                       const std::vector<Task>& tasks,int size,Logger& log) {
    Summary summary;
    if(size==1) {
        for(const auto& task:tasks) summary.add(task,scanner.scan_file(files[task.file],task),log,0);
        return summary;
    }
    std::vector<int> busy(size,-1), completed(size,0);
    std::vector<double> workTime(size,0);
    size_t next=0,done=0;
    auto assign=[&](int w) {
        if(next==tasks.size()) {sendText("",w,STOP);busy[w]=-1;return;}
        int id=static_cast<int>(next++);busy[w]=id;const auto& task=tasks[id];
        std::ostringstream out;
        out<<id<<' '<<task.offset<<' '<<task.length<<' '<<task.size<<' '<<std::quoted(files[task.file]);
        sendText(out.str(),w,TASK);
        log.log(DEBUG,"TASK="+std::to_string(id)+" bytes="+std::to_string(task.length),w);
    };
    for(int w=1;w<size;++w) assign(w);
    while(done<tasks.size()) {
        MPI_Status status;auto message=receiveText(MPI_ANY_SOURCE,RESULT,status);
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
        ++done;++completed[w];workTime[w]+=result.seconds;
        log.log(DEBUG,"RESULT="+std::to_string(id)+" success="+std::to_string(result.success),w);
        assign(w);
    }
    for(int w=1;w<size;++w)
        log.log(INFO,"Blocks="+std::to_string(completed[w])+" WorkSeconds="+std::to_string(workTime[w]),w);
    return summary;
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
    MPI_Init(&argc,&argv);
    MPI_Comm_set_errhandler(MPI_COMM_WORLD,MPI_ERRORS_RETURN);
    int rank,size;MPI_Comm_rank(MPI_COMM_WORLD,&rank);MPI_Comm_size(MPI_COMM_WORLD,&size);
    try {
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
        check(MPI_Bcast(&valid,1,MPI_INT,0,MPI_COMM_WORLD));
        if(!valid) {MPI_Finalize();return 1;}
        broadcast_iocs(scanner,rank);
        double start=MPI_Wtime(); Summary summary;
        if(rank==0) summary=master_process(scanner,files,tasks,size,log);
        else worker_process(scanner);
        int exitCode=0;
        if(rank==0) {
            generate_ioc_report(config,scanner,files,summary,skipped,errors,tasks.size(),MPI_Wtime()-start);
            exitCode=summary.failed || errors ? 2 : 0;
        }
        check(MPI_Bcast(&exitCode,1,MPI_INT,0,MPI_COMM_WORLD));
        MPI_Finalize();return exitCode;
    } catch(const std::exception& e) {std::cerr<<"[ERROR] rank="<<rank<<' '<<e.what()<<std::endl;}
    MPI_Abort(MPI_COMM_WORLD,1);return 1;
}
