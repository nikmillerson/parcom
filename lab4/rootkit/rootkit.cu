#include "rules.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef __CUDACC__
#include <cuda_runtime.h>
#endif

using std::string;
using std::vector;
using Clock = std::chrono::steady_clock;

static std::uint64_t number(const string& s, int base = 10) {
    std::uint64_t v = 0;
    const char* b = s.data();
    const char* e = b + s.size();
    if (base == 16 && s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) b += 2;
    auto r = std::from_chars(b, e, v, base);
    if (r.ec != std::errc{} || r.ptr != e) throw std::runtime_error("некорректное число: " + s);
    return v;
}
static std::uint32_t id(const string& s) {
    auto v = number(s);
    if (v > UINT32_MAX) throw std::runtime_error("слишком большой идентификатор");
    return static_cast<std::uint32_t>(v);
}

template<class Fn>
static void read_table(const string& path, size_t columns, Fn accept) {
    std::ifstream file(path);
    if (!file) throw std::runtime_error("не удалось открыть " + path);
    string line;
    for (size_t row = 1; std::getline(file, line); ++row) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        try {
            std::istringstream in(line);
            vector<string> fields;
            string field;
            while (std::getline(in, field, '\t')) fields.push_back(field);
            if (fields.size() != columns || line.back() == '\t') throw std::runtime_error("проверь поля TSV");
            accept(fields);
        } catch (const std::exception& e) {
            throw std::runtime_error(path + ":" + std::to_string(row) + ": " + e.what());
        }
    }
    if (file.bad()) throw std::runtime_error("ошибка чтения " + path);
}

template<class T, class Key>
static void sort_unique(vector<T>& rows, Key key) {
    if (rows.size() > size_t(INT32_MAX)) throw std::runtime_error("слишком большой снимок");
    std::sort(rows.begin(), rows.end(), [&](auto& a, auto& b){ return key(a) < key(b); });
    for (size_t i = 1; i < rows.size(); ++i)
        if (key(rows[i-1]) == key(rows[i]))
            throw std::runtime_error("повтор идентификатора в снимке: " + std::to_string(key(rows[i])));
}

#ifdef __CUDACC__
__global__ void scan_processes(const Process* p, int n, Flag* out, Patterns rules) {
    for (size_t i = size_t(blockIdx.x) * blockDim.x + threadIdx.x; i < size_t(n);
         i += size_t(gridDim.x) * blockDim.x)
        out[i] = inspect(p, n, int(i), rules);
}

__global__ void scan_ssdt(const Service* s, int n, Flag* out) {
    for (size_t i = size_t(blockIdx.x) * blockDim.x + threadIdx.x; i < size_t(n);
         i += size_t(gridDim.x) * blockDim.x)
        // Эталон и снимок содержат адреса для одного и того же слота SSDT.
        out[i] = s[i].reference != s[i].observed;
}

static void checked(cudaError_t status, const char* call) {
    if (status != cudaSuccess) throw std::runtime_error(string(call) + ": " + cudaGetErrorString(status));
}
#define CUDA(call) checked((call), #call)

template<class T> struct DeviceArray {
    T* ptr = nullptr;
    explicit DeviceArray(size_t n) { CUDA(cudaMalloc(&ptr, n * sizeof(T))); }
    ~DeviceArray() { cudaFree(ptr); }
    DeviceArray(const DeviceArray&) = delete;
    DeviceArray& operator=(const DeviceArray&) = delete;
};

template<class T, class Kernel, class Launch>
static void scan_on_gpu(const vector<T>& host, vector<Flag>& flags, Kernel kernel, Launch launch, const char* label) {
    if (host.empty()) return;
    int n = int(host.size()), min_grid = 0, threads = 0;
    CUDA(cudaOccupancyMaxPotentialBlockSize(&min_grid, &threads, kernel, 0, 0));
    // Малый снимок помещается в один блок. Большой ядро обходит с шагом по всей сетке.
    threads = std::min(threads, n);
    int blocks = std::min(min_grid, 1 + (n - 1) / threads);
    DeviceArray<T> inputs(n);
    DeviceArray<Flag> outputs(n);
    CUDA(cudaMemcpy(inputs.ptr, host.data(), n * sizeof(T), cudaMemcpyHostToDevice));
    launch(blocks, threads, inputs.ptr, n, outputs.ptr);
    CUDA(cudaGetLastError());
    CUDA(cudaMemcpy(flags.data(), outputs.ptr, n * sizeof(Flag), cudaMemcpyDeviceToHost));
    std::cout << label << "_grid=" << blocks << " blocks x " << threads << " threads\n";
}
#endif

static string explain(Flag f, const Process& row) {
    string s;
    if (f & NAME) s += string(" NAME:") + patterns.words[signature(row.name, patterns)];
    if (f & ZERO_PARENT) s += " PPID_ZERO";
    if (f & MISSING) s += " PARENT_MISSING";
    if (f & SELF) s += " SELF_PARENT";
    if (f & LATE) s += " PARENT_NEWER";
    if (f & PAIR) s += " PARENT_PAIR_CYCLE";
    return s;
}

int main(int argc, char** argv) try {
    if (argc < 2 || argc > 3 || (argc == 3 && string(argv[2]) != "--summary")) {
        std::cerr << "Usage: rootkit_scan SNAPSHOT_DIR [--summary]\n"; return 1;
    }
    const bool details = argc == 2;
    string dir = argv[1];
    vector<Process> p;
    vector<Service> s;
    read_table(dir + "/processes.tsv", 4, [&](const auto& col) {
        Process x{id(col[0]), id(col[1]), number(col[2]), {}};
        if (col[3].empty() || col[3].size() >= sizeof x.name || col[3].find('\0') != string::npos)
            throw std::runtime_error("имя должно занимать 1–63 байта без NUL");
        std::memcpy(x.name, col[3].data(), col[3].size());
        p.push_back(x);
    });
    read_table(dir + "/ssdt.tsv", 3, [&](const auto& col) {
        s.push_back({id(col[0]), number(col[1], 16), number(col[2], 16)});
    });
    sort_unique(p, [](const Process& x){ return x.pid; });
    sort_unique(s, [](const Service& x){ return x.slot; });

    vector<Flag> pc(p.size()), sc(s.size());
    auto start = Clock::now();
    for (size_t i = 0; i < p.size(); ++i) pc[i] = inspect(p.data(), int(p.size()), int(i), patterns);
    for (size_t i = 0; i < s.size(); ++i) sc[i] = s[i].reference != s[i].observed;
    const auto cpu_ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
#ifdef __CUDACC__
    cudaDeviceProp dev{};
    CUDA(cudaGetDeviceProperties(&dev, 0));
    std::cout << "GPU=" << dev.name << '\n';
    vector<Flag> gp(p.size()), gs(s.size());
    start = Clock::now();
    scan_on_gpu(p, gp, scan_processes, [](int b,int t,const Process* a,int n,Flag* out){
        scan_processes<<<b,t>>>(a,n,out,patterns);
    }, "process");
    scan_on_gpu(s, gs, scan_ssdt, [](int b,int t,const Service* a,int n,Flag* out){
        scan_ssdt<<<b,t>>>(a,n,out);
    }, "ssdt");
    const auto gpu_ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    if (gp != pc || gs != sc) throw std::runtime_error("не совпали флаги CPU и GPU");
    std::cout << "GPU_with_transfers_ms=" << gpu_ms << "\nGPU_CPU_mismatches=0\n";
    const auto& pf = gp; const auto& sf = gs;
#else
    std::cout << "Mode=CPU-only\n";
    const auto& pf = pc; const auto& sf = sc;
#endif
    size_t suspicious = 0, changed = 0, zero_ppid = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        const bool no_parent = (pf[i] & ZERO_PARENT) != 0;
        zero_ppid += no_parent;
        // У Idle и System в учебном снимке PPID равен нулю по соглашению.
        const bool expected_root = no_parent && (p[i].pid == 0 || p[i].pid == 4);
        if (!pf[i]) continue;
        if (!expected_root || pf[i] != ZERO_PARENT) ++suspicious;
        if (details) std::cout << "PID=" << p[i].pid << " PPID=" << p[i].ppid << " " << p[i].name
                               << ":" << explain(pf[i], p[i])
                               << (expected_root ? " EXPECTED_ROOT" : "") << '\n';
    }
    for (size_t i = 0; i < s.size(); ++i) {
        if (!sf[i]) continue;
        ++changed;
        if (details) std::cout << "SSDT[" << s[i].slot << "] 0x" << std::hex << s[i].reference
                               << " -> 0x" << s[i].observed << std::dec << '\n';
    }
    std::cout << "Processes=" << p.size() << " Suspicious=" << suspicious << " ZeroPPID=" << zero_ppid
              << " SSDT_entries=" << s.size() << " SSDT_changed=" << changed << "\nCPU_ms=" << cpu_ms << '\n';
    return 0;
} catch (const std::exception& e) { std::cerr << "Ошибка: " << e.what() << '\n'; return 1; }
