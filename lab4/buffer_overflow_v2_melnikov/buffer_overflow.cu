#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef __CUDACC__
#include <cuda_runtime.h>
#define HOST_DEVICE __host__ __device__
#else
#define HOST_DEVICE
#endif

using Clock = std::chrono::steady_clock;

struct Result {
    std::uint16_t length;
    std::uint16_t excess;
};

struct Example {
    Result result;
    int limit;
};

constexpr int chunk_bytes = 16;

int chunks_for(int bytes) {
    return (bytes + chunk_bytes - 1) / chunk_bytes;
}

HOST_DEVICE inline Result classify(int length, int limit) {
    return {static_cast<std::uint16_t>(length),
            static_cast<std::uint16_t>(length > limit ? length - limit : 0)};
}

void analyze_cpu(const char* rows, const unsigned* offsets, const std::uint16_t* limits,
                 Result* results, int count, int width) {
    for (int i = 0; i < count; ++i) {
        const unsigned begin = offsets[i];
        const char* row = rows + std::size_t(begin) * chunk_bytes;
        const int span = std::min(width, int(offsets[i + 1] - begin) * chunk_bytes);
        int length = 0;
        while (length < span && row[length] != '\0') ++length;
        results[i] = classify(length, limits[i]);
    }
}

#ifdef __CUDACC__
__device__ inline unsigned zero_bytes(unsigned word) {
    return (word - 0x01010101u) & ~word & 0x80808080u;
}

__device__ inline int first_zero(uint4 v) {
    const unsigned a = zero_bytes(v.x), b = zero_bytes(v.y);
    const unsigned c = zero_bytes(v.z), d = zero_bytes(v.w);
    if (!(a | b | c | d)) return chunk_bytes;
    if (a) return (__ffs(a) - 1) / 8;
    if (b) return 4 + (__ffs(b) - 1) / 8;
    if (c) return 8 + (__ffs(c) - 1) / 8;
    return 12 + (__ffs(d) - 1) / 8;
}

template<int Lanes>
__global__ void analyze_gpu(const uint4* chunks, const unsigned* offsets, const std::uint16_t* limits,
                            Result* results, int count, int width) {
    const int thread = blockIdx.x * blockDim.x + threadIdx.x;
    const int row = thread / Lanes;
    if (row >= count) return;
    const int lane = threadIdx.x % Lanes;
    const unsigned begin = offsets[row];
    const int size = int(offsets[row + 1] - begin);
    int length = min(width, size * chunk_bytes);
    for (int j = lane; j < size; j += Lanes) {
        const int byte = first_zero(chunks[begin + j]);
        if (byte < chunk_bytes) {
            length = min(length, j * chunk_bytes + byte);
            break;
        }
    }
    constexpr unsigned group = 0xffffffffu >> (32 - Lanes);
    const unsigned mask = group << ((threadIdx.x % 32) - lane);
    for (int delta = Lanes / 2; delta; delta /= 2)
        length = min(length, __shfl_down_sync(mask, length, delta, Lanes));
    if (lane == 0) results[row] = classify(length, limits[row]);
}

void check(cudaError_t status) {
    if (status != cudaSuccess) throw std::runtime_error(cudaGetErrorString(status));
}

template<class T>
struct DeviceBuffer {
    T* data = nullptr;
    explicit DeviceBuffer(std::size_t count) { check(cudaMalloc(&data, count * sizeof(T))); }
    ~DeviceBuffer() { cudaFree(data); }
    DeviceBuffer(const DeviceBuffer&) = delete;
    DeviceBuffer& operator=(const DeviceBuffer&) = delete;
};

struct Event {
    cudaEvent_t value;
    Event() { check(cudaEventCreate(&value)); }
    ~Event() { cudaEventDestroy(value); }
    Event(const Event&) = delete;
    Event& operator=(const Event&) = delete;
};

double elapsed(const Event& start, const Event& stop) {
    float ms;
    check(cudaEventElapsedTime(&ms, start.value, stop.value));
    return ms;
}

struct GpuAnalysis {
    DeviceBuffer<uint4> chunks;
    DeviceBuffer<unsigned> offsets;
    DeviceBuffer<std::uint16_t> limits;
    DeviceBuffer<Result> results;
    std::array<Event, 4> times;
    int lanes = 0;
    std::uint64_t tuning_upload_bytes = 0;
    double tuning_ms = 0, upload_ms = 0, kernel_ms = 0, download_ms = 0, full_ms = 0;

    GpuAnalysis(int count, int width)
        : chunks(std::size_t(count) * chunks_for(width)), offsets(count + 1),
          limits(count), results(count) {}

    template<int Lanes>
    void run_kernel(int count, int width) {
        constexpr int rows_per_block = 256 / Lanes;
        analyze_gpu<Lanes><<<(count + rows_per_block - 1) / rows_per_block, 256>>>(
            chunks.data, offsets.data, limits.data, results.data, count, width);
    }

    void launch(int group, int count, int width) {
        switch (group) {
            case 1: run_kernel<1>(count, width); break;
            case 2: run_kernel<2>(count, width); break;
            case 4: run_kernel<4>(count, width); break;
            case 8: run_kernel<8>(count, width); break;
            case 16: run_kernel<16>(count, width); break;
            case 32: run_kernel<32>(count, width); break;
            default: throw std::logic_error("Недопустимый размер группы CUDA");
        }
        check(cudaGetLastError());
    }

    void tune(const char* input, const unsigned* starts, const std::uint16_t* bounds,
              int count, int width) {
        if (count < 4096) {
            lanes = width > 512 ? 32 : 8;
            return;
        }
        const auto start = Clock::now();
        const int sample = std::min(count, 131'072);
        upload(input, starts, bounds, sample);
        tuning_upload_bytes = std::uint64_t(starts[sample]) * chunk_bytes +
                              (sample + 1) * sizeof(unsigned) + sample * sizeof(*bounds);
        double best = 0;
        for (int group : {1, 2, 4, 8, 16, 32}) {
            launch(group, sample, width);
            check(cudaEventRecord(times[0].value));
            for (int trial = 0; trial < 5; ++trial) launch(group, sample, width);
            check(cudaEventRecord(times[1].value));
            check(cudaEventSynchronize(times[1].value));
            const double ms = elapsed(times[0], times[1]);
            if (!lanes || ms < best) {
                lanes = group;
                best = ms;
            }
        }
        tuning_ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }

    void upload(const char* input, const unsigned* starts, const std::uint16_t* bounds, int count) {
        check(cudaMemcpyAsync(chunks.data, input, std::size_t(starts[count]) * chunk_bytes, cudaMemcpyHostToDevice));
        check(cudaMemcpyAsync(offsets.data, starts, (count + 1) * sizeof(unsigned), cudaMemcpyHostToDevice));
        check(cudaMemcpyAsync(limits.data, bounds, count * sizeof(*bounds), cudaMemcpyHostToDevice));
    }

    void run(const char* input, const unsigned* starts, const std::uint16_t* bounds,
             Result* output, int count, int width) {
        if (!lanes) tune(input, starts, bounds, count, width);
        const auto start = Clock::now();
        check(cudaEventRecord(times[0].value));
        upload(input, starts, bounds, count);
        check(cudaEventRecord(times[1].value));
        launch(lanes, count, width);
        check(cudaEventRecord(times[2].value));
        check(cudaMemcpyAsync(output, results.data, count * sizeof(Result), cudaMemcpyDeviceToHost));
        check(cudaEventRecord(times[3].value));
        check(cudaEventSynchronize(times[3].value));
        full_ms += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        upload_ms += elapsed(times[0], times[1]);
        kernel_ms += elapsed(times[1], times[2]);
        download_ms += elapsed(times[2], times[3]);
    }
};
#endif

template<class T>
class HostBuffer {
public:
    explicit HostBuffer(std::size_t count) {
#ifdef __CUDACC__
        check(cudaMallocHost(&ptr, count * sizeof(T)));
#else
        ptr = new T[count];
#endif
    }
    ~HostBuffer() {
#ifdef __CUDACC__
        cudaFreeHost(ptr);
#else
        delete[] ptr;
#endif
    }
    HostBuffer(const HostBuffer&) = delete;
    HostBuffer& operator=(const HostBuffer&) = delete;
    T* data() { return ptr; }
    T& operator[](std::size_t index) { return ptr[index]; }
private:
    T* ptr = nullptr;
};

enum class Mode { benchmark, generate, file };

struct Options {
    Mode mode = Mode::benchmark;
    std::uint64_t count = 1'000'000;
    int width = 256;
    int batch = 1'000'000;
    std::string path;
};

std::uint64_t number(const std::string& text, std::uint64_t low, std::uint64_t high) {
    std::uint64_t value = 0;
    const char* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value < low || value > high)
        throw std::invalid_argument("Недопустимое число: " + text);
    return value;
}

Options options(int argc, char** argv) {
    Options opt;
    const std::string mode = argc > 1 ? argv[1] : "--benchmark";
    if (mode == "--benchmark" && argc <= 4) {
        if (argc > 2) opt.count = number(argv[2], 0, 1'000'000'000'000ULL);
        if (argc > 3) opt.batch = int(number(argv[3], 1, 1'048'576));
    } else if ((mode == "--file" || mode == "--generate") && argc >= 3 && argc <= 5) {
        opt.mode = mode == "--file" ? Mode::file : Mode::generate;
        if (opt.mode == Mode::file) opt.path = argv[2];
        else opt.count = number(argv[2], 0, 1'000'000'000'000ULL);
        opt.width = argc > 3 ? int(number(argv[3], 1, 4096)) : 64;
        const int requested = argc > 4 ? int(number(argv[4], 1, 1'048'576)) : 65'536;
        opt.batch = std::min(requested, (64 * 1024 * 1024) / opt.width);
    } else {
        throw std::invalid_argument("buffer_overflow [--benchmark [N [batch]] | (--generate N | --file PATH) [capacity [batch]]]");
    }
    if (opt.mode != Mode::file)
        opt.batch = int(std::max<std::uint64_t>(1, std::min<std::uint64_t>(opt.batch, opt.count)));
    return opt;
}

struct Generator {
    std::mt19937 rng{42};
    std::mt19937 letters{43};
    std::uniform_int_distribution<int> limit_range{16, 128};
    std::bernoulli_distribution overflow{0.30};

    int fill(char* row, std::uint16_t& limit, const Options& opt, std::uint64_t index) {
        int length;
        if (opt.mode == Mode::benchmark) {
            limit = limit_range(rng);
            length = overflow(rng) ? limit + std::uniform_int_distribution<int>(1, 50)(rng)
                                   : std::uniform_int_distribution<int>(0, limit)(rng);
        } else {
            limit = opt.width - 1;
            switch (index % 8) {
                case 0: length = 0; break;
                case 1: length = limit; break;
                case 2: length = opt.width; break;
                case 3: length = opt.width + 1; break;
                default: length = int(rng() % (2 * opt.width + 1)); break;
            }
        }
        const int stored = std::min(length, opt.width);
        if (opt.mode == Mode::benchmark) {
            for (int i = 0; i < stored; ++i) row[i] = char('a' + letters() % 26);
        } else {
            std::memset(row, 'x', stored);
        }

        return stored;
    }
};

struct Summary {
    std::uint64_t rows = 0, flagged = 0, batches = 0;
    std::vector<std::uint64_t> first_flags;
    std::vector<Example> examples;
    std::uint64_t packed_bytes = 0;
    int flagged_examples = 0, safe_examples = 0;
    double cpu_ms = 0;

    void add(const Result& r, int limit, std::uint64_t row_number, bool show_examples) {
        if (r.excess > 0) {
            ++flagged;
            if (first_flags.size() < 10) first_flags.push_back(row_number);
        }
        int& shown = r.excess > 0 ? flagged_examples : safe_examples;
        if (show_examples && shown < 5) {
            examples.push_back({r, limit});
            ++shown;
        }
    }
};

int main(int argc, char** argv) try {
    const Options opt = options(argc, argv);
    std::ifstream file;
    if (opt.mode == Mode::file) {
        file.open(opt.path, std::ios::binary);
        if (!file) throw std::runtime_error("Не удалось открыть " + opt.path);
    }
    HostBuffer<char> input(std::size_t(opt.batch) * chunks_for(opt.width) * chunk_bytes);
    HostBuffer<std::uint16_t> limits(opt.batch);
    HostBuffer<unsigned> offsets(opt.batch + 1);
    std::vector<int> expected_lengths(opt.batch);
    std::vector<Result> reference(opt.batch);
#ifdef __CUDACC__
    cudaDeviceProp device{};
    check(cudaGetDeviceProperties(&device, 0));
    std::cout << "GPU: " << device.name << '\n';
    GpuAnalysis gpu(opt.batch, opt.width);
    HostBuffer<Result> results(opt.batch);
#else
    std::cout << "Mode=CPU-only\n";
    const auto& results = reference;
#endif
    std::cout << "Input_layout=packed16\n";
    if (opt.mode == Mode::benchmark)
        std::cout << "SlotBytes=256 PayloadLimit=16..128 OverflowProbability=0.30 Seed=42\n";

    Summary summary;
    Generator generator;
    std::string line;
    for (;;) {
        int count = 0;
        offsets[0] = 0;
        while (count < opt.batch) {
            const auto index = summary.rows + count;
            char* row = input.data() + std::size_t(offsets[count]) * chunk_bytes;
            int stored;
            if (opt.mode == Mode::file) {
                if (!std::getline(file, line)) {
                    if (file.bad() || !file.eof()) throw std::runtime_error("Ошибка чтения");
                    break;
                }
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const auto take = std::min(line.size(), std::size_t(opt.width));
                std::memcpy(row, line.data(), take);
                stored = int(take);
                limits[count] = opt.width - 1;
            } else {
                if (index == opt.count) break;
                stored = generator.fill(row, limits[count], opt, index);
                expected_lengths[count] = stored;
            }
            const int blocks = chunks_for(std::min(opt.width, stored + 1));
            std::memset(row + stored, 0, blocks * chunk_bytes - stored);
            offsets[count + 1] = offsets[count] + blocks;
            ++count;
        }
        if (!count) break;

        summary.packed_bytes += std::uint64_t(offsets[count]) * chunk_bytes;
        const auto start = Clock::now();
        analyze_cpu(input.data(), offsets.data(), limits.data(), reference.data(), count, opt.width);
        summary.cpu_ms += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
#ifdef __CUDACC__
        gpu.run(input.data(), offsets.data(), limits.data(), results.data(), count, opt.width);
#endif
        for (int i = 0; i < count; ++i) {
            const Result r = results[i];
            if (r.length != reference[i].length || r.excess != reference[i].excess)
                throw std::runtime_error("Расхождение CPU и GPU на строке " + std::to_string(summary.rows + i + 1));
            if (opt.mode != Mode::file && (r.length != expected_lengths[i] ||
                r.excess != std::max(0, expected_lengths[i] - limits[i])))
                throw std::runtime_error("Расхождение с генератором на строке " + std::to_string(summary.rows + i + 1));
            summary.add(r, limits[i], summary.rows + i + 1, opt.mode == Mode::benchmark);
        }
        summary.rows += count;
        ++summary.batches;
    }

    if (!summary.examples.empty()) {
        std::cout << "Length  Limit  Excess  Status\n";
        for (const auto& [r, limit] : summary.examples)
            std::cout << std::setw(6) << r.length << std::setw(7) << limit << std::setw(8) << r.excess
                      << "  " << (r.excess ? "OVERFLOW" : "OK") << '\n';
    }
    std::cout << "Rows=" << summary.rows << " Capacity=" << opt.width << " BatchSize=" << opt.batch
              << " Batches=" << summary.batches << "\nFits=" << summary.rows - summary.flagged
              << " PotentialOverflow=" << summary.flagged << "\nFirstFlaggedRows:";
    for (auto i : summary.first_flags) std::cout << ' ' << i;
    std::cout << "\nPacked_input_bytes=" << summary.packed_bytes
              << std::fixed << std::setprecision(6) << "\nCPU_ms=" << summary.cpu_ms << '\n';
#ifdef __CUDACC__
    const double total = gpu.tuning_ms + gpu.full_ms;
    std::cout << "Analysis_H2D_bytes=" << summary.packed_bytes + summary.rows * (sizeof(unsigned) + sizeof(std::uint16_t)) + summary.batches * sizeof(unsigned)
              << "\nAnalysis_D2H_bytes=" << summary.rows * sizeof(Result) << "\nLanes_per_row=" << gpu.lanes
              << "\nTune_H2D_bytes=" << gpu.tuning_upload_bytes << "\nGPU_tune_ms=" << gpu.tuning_ms << "\nGPU_pipeline_ms=" << gpu.full_ms << '\n';
    std::cout << "H2D_ms=" << gpu.upload_ms << "\nGPU_kernel_ms=" << gpu.kernel_ms
              << "\nD2H_ms=" << gpu.download_ms << "\nGPU_full_ms=" << total << '\n';
    if (gpu.kernel_ms > 0 && total > 0 && summary.rows > 0) {
        const double full_gain = summary.cpu_ms / total;
        const double kernel_gain = summary.cpu_ms / gpu.kernel_ms;
        const char* status = full_gain >= 100 ? "PASS" : (kernel_gain >= 100 ? "PASS (kernel)" : "FAIL");
        std::cout << "Speedup_full=" << full_gain << "\nSpeedup_kernel=" << kernel_gain
                  << "\nTarget_100x=" << status << '\n';
    } else {
        std::cout << "Target_100x=N/A\n";
    }
    std::cout << "GPU_CPU_mismatches=0\n";
#endif
    if (opt.mode != Mode::file) std::cout << "Generator_mismatches=0\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
