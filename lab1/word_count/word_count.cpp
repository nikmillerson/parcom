#include <iostream>
#include <fstream>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <thread>
#include <mutex>
#include <atomic>
#include <exception>
#include <memory_resource>
#include <string_view>
#include <filesystem>
#include <cstdint>
#include <stdexcept>
#include <memory>

constexpr std::size_t BLOCK_SIZE = 256 * 1024;

std::string toLower(const std::string& str) {
    std::string result;
    result.reserve(str.size());
    for (unsigned char c : str) {
        result += static_cast<char>(std::tolower(c));
    }
    return result;
}

std::string_view cleanWord(std::string_view word) { //функция для удаления знаков препинапия
    while (!word.empty() && std::ispunct(static_cast<unsigned char>(word.front()))) {
        word.remove_prefix(1);
    }

    while (!word.empty() && std::ispunct(static_cast<unsigned char>(word.back()))) {
        word.remove_suffix(1);
    }

    return word;
}

struct WordCount {
    std::string word;
    std::uint64_t count;
};

bool compareWordCount(const WordCount& a, const WordCount& b) {
    return a.count != b.count ? a.count > b.count : a.word < b.word;
}


template <typename Function>
void runLimitedTasks(std::size_t taskCount, std::size_t threadLimit, //выполняет задачи только по заданному заранее числу потоков
                     Function task) {
    if (taskCount == 0) {
        return;
    }

    const std::size_t workerCount =
        std::min(taskCount, std::max<std::size_t>(1, threadLimit));
    std::atomic<std::size_t> nextTask{0};
    std::atomic<bool> failed{false};
    std::vector<std::exception_ptr> exceptions(workerCount);

    {
        std::vector<std::jthread> workers;
        workers.reserve(workerCount);
        for (std::size_t worker = 0; worker < workerCount; ++worker) {
            workers.emplace_back([&, worker]() {
                try {
                    while (!failed.load()) {
                        const std::size_t index = nextTask.fetch_add(1);
                        if (index >= taskCount) {
                            break;
                        }
                        task(index);
                    }
                } catch (...) {
                    exceptions[worker] = std::current_exception();
                    failed.store(true);
                }
            });
        }
    }

    for (const auto& exception : exceptions) {
        if (exception) {
            std::rethrow_exception(exception);
        }
    }
}

bool readBlock(std::ifstream& file, std::string& block) {
    block.resize(BLOCK_SIZE);
    file.read(block.data(), static_cast<std::streamsize>(block.size()));
    block.resize(static_cast<std::size_t>(file.gcount())); //читаем блок байтов и дочитываем последнее слово,дабы не разорвать его
    char c;
    while (!block.empty() &&
           !std::isspace(static_cast<unsigned char>(block.back())) && file.get(c)) {
        block += c;
    }
    return !block.empty();
}

using LocalMap = std::pmr::map<std::pmr::string, std::uint64_t, std::less<>>;

struct WorkerData {
    std::pmr::unsynchronized_pool_resource pool;
    LocalMap counts; //делаем отдлельный поток на каждый объект

    WorkerData() : counts(&pool) {}
};

void countWordsInBlock(const std::string& block, LocalMap& counts) {
    //одна нормализация блока вместо выделения новой строки для каждого слова
    const std::string lower = toLower(block);
    std::size_t pos = 0;
    while (pos < lower.size()) {
        while (pos < lower.size() &&
               std::isspace(static_cast<unsigned char>(lower[pos]))) {
            ++pos;
        }
        const std::size_t begin = pos;
        while (pos < lower.size() &&
               !std::isspace(static_cast<unsigned char>(lower[pos]))) {
            ++pos;
        }
        const auto word = cleanWord(std::string_view(lower).substr(begin, pos - begin));
        if (!word.empty()) {
            const auto found = counts.find(word);
            if (found != counts.end()) {
                ++found->second;
            } else {
                counts.emplace(std::pmr::string(word, counts.get_allocator().resource()), 1);
            }
        }
    }
}

void mergeMaps(LocalMap& destination, LocalMap& source) {
    for (const auto& [word, count] : source) {
        const std::string_view key(word.data(), word.size());
        const auto found = destination.find(key);
        if (found != destination.end()) {
            found->second += count;
        } else {
            destination.emplace(
                std::pmr::string(word.data(), word.size(),
                                 destination.get_allocator().resource()),
                count);
        }
    }
    source.clear();
}

void parallelMerge(std::vector<std::unique_ptr<WorkerData>>& workerData,
                   std::size_t threadLimit) {
    for (std::size_t step = 1; step < workerData.size(); step *= 2) {
        std::vector<std::size_t> leftIndexes;
        for (std::size_t left = 0; left + step < workerData.size();
             left += 2 * step) {
            leftIndexes.push_back(left); //объединяем словари
        }
        runLimitedTasks(leftIndexes.size(), threadLimit,
                        [&](std::size_t taskIndex) {
            const std::size_t left = leftIndexes[taskIndex];
            mergeMaps(workerData[left]->counts,
                      workerData[left + step]->counts);
        });
        if (step > workerData.size() / 2) {
            break;
        }
    }
}

void parallelSort(std::vector<WordCount>& values, std::size_t threadCount) {
    if (values.size() < 2 || threadCount < 2) {
        std::sort(values.begin(), values.end(), compareWordCount);
        return;
    }

    const std::size_t partCount = std::min(threadCount, values.size());
    std::vector<std::size_t> borders(partCount + 1);
    for (std::size_t i = 0; i <= partCount; ++i) {
        borders[i] = values.size() * i / partCount;
    }

    runLimitedTasks(partCount, threadCount, [&](std::size_t part) {
        std::sort(values.begin() + borders[part],
                  values.begin() + borders[part + 1], compareWordCount);
    });
    for (std::size_t step = 1; step < partCount; step *= 2) {
        std::vector<std::size_t> leftIndexes;
        for (std::size_t left = 0; left + step < partCount;
             left += 2 * step) {
            leftIndexes.push_back(left); //объединяем параллельно уже отсортированные части
        }
        runLimitedTasks(leftIndexes.size(), threadCount,
                        [&](std::size_t taskIndex) {
            const std::size_t left = leftIndexes[taskIndex];
            const std::size_t middle = borders[left + step];
            const std::size_t right =
                borders[std::min(left + 2 * step, partCount)];
            std::inplace_merge(values.begin() + borders[left],
                               values.begin() + middle,
                               values.begin() + right, compareWordCount);
        });
        if (step > partCount / 2) {
            break;
        }
    }
}

int positiveNumber(const char* value) {
    const std::string text(value);
    std::size_t used = 0;
    const int result = std::stoi(text, &used);
    if (result <= 0 || used != text.size()) {
        throw std::invalid_argument("Ожидалось положительное целое число");
    }
    return result;
}

int main(int argc, char* argv[]) try {
    if (argc < 2 || argc > 4) {
        std::cerr << "Использование: " << argv[0]
                  << " <файл> [количество слов=100] [потоки]" << std::endl;
        return 1;
    }
    std::string filename = argv[1];
    int topN = 100;
    if (argc > 2) {
        topN = positiveNumber(argv[2]);
    }

    // Открываем файл
    std::ifstream file(filename, std::ios::binary);
    if (!file.is_open()) {
        std::cerr << "Не удалось открыть файл: " << filename << std::endl;
        return 1;
    }

    file.exceptions(std::ios::badbit);
    const auto fileSize = std::filesystem::file_size(filename);
    const std::size_t hardwareLimit =
        std::max(1u, std::thread::hardware_concurrency());
    const std::size_t requestedThreads = argc > 3
        ? static_cast<std::size_t>(positiveNumber(argv[3]))
        : hardwareLimit;
    std::size_t threadCount = std::min(requestedThreads, hardwareLimit);
    if (fileSize == 0) {
        threadCount = 0;
    } else {
        const std::uintmax_t blockCount = 1 + (fileSize - 1) / BLOCK_SIZE; //округление числа блоков тут
        threadCount = static_cast<std::size_t>(
            std::min<std::uintmax_t>(threadCount, blockCount));
    }

    std::mutex fileMutex, errorMutex;
    std::atomic<bool> failed{false};
    std::exception_ptr error;
    std::vector<std::unique_ptr<WorkerData>> workerData;
    workerData.reserve(threadCount);
    for (std::size_t t = 0; t < threadCount; ++t) {
        workerData.push_back(std::make_unique<WorkerData>());
    }

    {
        std::vector<std::jthread> workers;
        workers.reserve(threadCount);
        for (std::size_t t = 0; t < threadCount; ++t) {
            workers.emplace_back([&, t]() {
                try {
                    std::string block;
                    while (!failed.load()) {
                        {
                            std::lock_guard<std::mutex> lock(fileMutex);
                            if (!readBlock(file, block)) {
                                break;
                            }
                        }
                        countWordsInBlock(block, workerData[t]->counts); //выполняем подсчёт без блокировок
                    }
                } catch (...) {
                    failed.store(true);
                    std::lock_guard<std::mutex> lock(errorMutex);
                    if (!error) {
                        error = std::current_exception();
                    }
                }
            });
        }
    }
    if (error) {
        std::rethrow_exception(error);
    }
    std::cerr << "Рабочих потоков: " << threadCount << '\n';
    file.close();

    parallelMerge(workerData, threadCount);

    std::vector<WordCount> wordCounts;
    if (!workerData.empty()) {
        const LocalMap& result = workerData.front()->counts;
        wordCounts.reserve(result.size());
        for (const auto& [word, count] : result) {
            wordCounts.push_back({std::string(word), count});
        }
    }

    parallelSort(wordCounts, threadCount);

    std::cout << "Топ-" << topN << " самых частых слов в файле '" << filename << "':" << std::endl;
    std::cout << std::setw(20) << std::left << "Слово" << "Количество" << std::endl;
    std::cout << std::string(30, '-') << std::endl;

    const std::size_t limit = std::min(static_cast<std::size_t>(topN), wordCounts.size());
    for (std::size_t i = 0; i < limit; i++) {
        std::cout << std::setw(20) << std::left << wordCounts[i].word
                  << wordCounts[i].count << std::endl;
    }

    return 0;
} catch (const std::exception& e) {
    std::cerr << "Ошибка: " << e.what() << '\n';
    return 1;
} catch (...) {
    std::cerr << "Неизвестная ошибка\n";
    return 1;
}
