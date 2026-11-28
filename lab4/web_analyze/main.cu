#ifdef __CUDACC__
#include <cuda_runtime.h>
#endif
#include "detector.h"
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <sstream>

#ifdef __CUDACC__
static void check(cudaError_t error) {
    if (error != cudaSuccess) throw std::runtime_error(cudaGetErrorString(error));
}

template<class T> struct DeviceBuffer {
    T* data = nullptr;
    explicit DeviceBuffer(std::size_t count) {
        check(cudaMalloc(reinterpret_cast<void**>(&data), count * sizeof(T)));
    }
    ~DeviceBuffer() { if (data) cudaFree(data); }
    DeviceBuffer(const DeviceBuffer&) = delete;
    DeviceBuffer& operator=(const DeviceBuffer&) = delete;
};

__global__ void findVulnerabilities(const char* inputs, const std::size_t* offsets,
                                    int* results, std::size_t n) {
    const std::size_t idx = std::size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (idx < n) {
        results[idx] = classify(inputs + offsets[idx], offsets[idx + 1] - offsets[idx]);
    }
}

#endif

int main(int argc, char** argv) {
    try {
        if (argc < 2 || argc > 3) {
            std::cerr << "Usage: web_analyzer input.txt [labels.txt]\n";
            return 1;
        }
        const auto opened = std::chrono::steady_clock::now();
        std::ifstream input(argv[1], std::ios::binary);
        if (!input) throw std::runtime_error("Cannot open input file");
        std::vector<char> bytes;
        std::vector<std::size_t> offsets{0};
        std::string line;

        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            bytes.insert(bytes.end(), line.begin(), line.end());
            offsets.push_back(bytes.size());
        }
        if (input.bad()) throw std::runtime_error("Input read error");
        const std::size_t n = offsets.size() - 1;
        if (bytes.empty()) bytes.push_back(0);
        std::vector<int> expected;
        if (argc == 3) {
            std::ifstream labels(argv[2]);
            if (!labels) throw std::runtime_error("Cannot open labels file");
            std::string record;
            while (std::getline(labels, record)) {
                std::istringstream fields(record);
                int value;
                char extra;
                if (!(fields >> value) || value < 0 || value > 3 || (fields >> extra))
                    throw std::runtime_error("Invalid label at row " + std::to_string(expected.size() + 1));
                expected.push_back(value);
            }
            if (labels.bad() || expected.size() != n)
                throw std::runtime_error("Labels must contain exactly one integer per input");
        }
        if (!n) {
            std::ofstream empty("results.txt");
            empty.close();
            if (!empty) throw std::runtime_error("Cannot write results.txt");
            std::cout << "Rows=0: nothing to analyze\n";
            return 0;
        }
#ifdef __CUDACC__
        cudaDeviceProp prop{};
        check(cudaGetDeviceProperties(&prop, 0));
        constexpr unsigned threads = 256;
        const std::size_t blocks = n / threads + (n % threads != 0);
        if (blocks > static_cast<std::size_t>(prop.maxGridSize[0]))
            throw std::runtime_error("Input too large for one CUDA grid");
        std::cout << "GPU=" << prop.name << " Rows=" << n
                  << " Blocks=" << blocks << " ThreadsPerBlock=" << threads << '\n';
#endif
        std::vector<int> cpu(n);
        const auto cpuStart = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < n; ++i)
            cpu[i] = classify(bytes.data() + offsets[i], offsets[i + 1] - offsets[i]);
        const double cpuSeconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - cpuStart).count();

#ifdef __CUDACC__
        std::vector<int> results(n);
        check(cudaFree(nullptr));
        const auto start = std::chrono::steady_clock::now();
        DeviceBuffer<char> d_inputs(bytes.size());
        DeviceBuffer<std::size_t> d_offsets(offsets.size());
        DeviceBuffer<int> d_results(n);
        check(cudaMemcpy(d_inputs.data, bytes.data(), bytes.size(), cudaMemcpyHostToDevice));
        check(cudaMemcpy(d_offsets.data, offsets.data(), offsets.size() * sizeof(std::size_t), cudaMemcpyHostToDevice));
        const auto kernelStart = std::chrono::steady_clock::now();
        findVulnerabilities<<<static_cast<unsigned>(blocks), threads>>>(
            d_inputs.data, d_offsets.data, d_results.data, n);
        check(cudaGetLastError());
        check(cudaDeviceSynchronize());
        const double kernelSeconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - kernelStart).count();
        check(cudaMemcpy(results.data(), d_results.data, n * sizeof(int), cudaMemcpyDeviceToHost));
        const double seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
        if (results != cpu) throw std::runtime_error("CPU/GPU results differ");

#else
        const auto& results = cpu;
        std::cout << "Mode=CPU-only Rows=" << n << '\n';
#endif
        std::ofstream output("results.txt");
        if (!output) throw std::runtime_error("Cannot create results.txt");
        for (int result : results) output << result << '\n';
        output.close();
        if (!output) throw std::runtime_error("Cannot write results.txt");
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - opened).count();
        const double file_rate = n / elapsed;
        std::cout << std::fixed << std::setprecision(6)
                  << "EndToEndThroughput=" << file_rate << " rows/s\nCPUSeconds=" << cpuSeconds;
#ifdef __CUDACC__
        std::cout << " KernelAndSyncSeconds=" << kernelSeconds
                  << " GPUWithCopiesSeconds=" << seconds << '\n'
                  << "Throughput=" << n / seconds << " rows/s (GPU with copies)\n"
                  << "CPU_GPU_MATCH=PASS\nResults: results.txt\n";
        const bool speed_ok = file_rate >= 10000;
#else
        std::cout << "\nResults: results.txt\n";
#endif
        if (!expected.empty()) {
            std::size_t tp=0, tn=0, fp=0, fn=0, correct=0;
            for (std::size_t i=0; i<n; ++i) {
                if (results[i] == expected[i]) ++correct;
                if (expected[i] && results[i]) ++tp;
                else if (!expected[i] && !results[i]) ++tn;
                else if (!expected[i]) ++fp;
                else ++fn;
            }
            const double precision = tp + fp ? double(tp) / (tp + fp) : 0;
            const double recall = tp + fn ? double(tp) / (tp + fn) : 0;
            const double f1 = precision + recall ? 2 * precision * recall / (precision + recall) : 0;
            std::cout << "TP=" << tp << " TN=" << tn << " FP=" << fp << " FN=" << fn
                      << " CorrectType=" << correct << '/' << n << '\n'
                      << "Precision=" << 100 * precision << "% Recall=" << 100 * recall
                      << "% F1=" << 100 * f1 << "%\n";
            // Тип проверяем отдельно. Для precision и recall все три сигнатуры считаются угрозой.
            const bool quality_ok = precision >= .95 && recall >= .98 && f1 >= .96;
#ifdef __CUDACC__
            const bool passed = quality_ok && speed_ok;
            std::cout << "RequirementsOnThisDataset=" << (passed ? "PASS" : "FAIL") << '\n';
            return passed ? 0 : 2;
#else
            std::cout << "QualityOnThisDataset=" << (quality_ok ? "PASS" : "FAIL") << '\n';
            return quality_ok ? 0 : 2;
#endif
        }
        std::cout << "No labels: quality metrics not calculated\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 1;
    }
}
