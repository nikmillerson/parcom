#include "spam_filter.h"
#include <fstream>
#include <mutex>
#include <exception>
#include <iostream>
#include <algorithm>
#include <cmath>
#include <omp.h>
#include <stdexcept>
#include <cstddef>

SpamFilter::SpamFilter(double smoothing) : alpha(smoothing) {
    if (!(alpha > 0) || !std::isfinite(alpha)) throw std::invalid_argument("alpha должна быть положительной");
}

std::string SpamFilter::toLower(const std::string& str) {
    std::string result = str;
    for (char& c : result) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return result;
}

std::vector<std::string> SpamFilter::tokenize(const std::string& text) {
    std::vector<std::string> tokens;
    std::string token;
    auto flush = [&] {
        if (token.size() > 2) tokens.push_back(toLower(token));
        token.clear();
    };
    for (unsigned char c : text) {
        const bool space = c == ' ' || (c >= 9 && c <= 13);
        const bool punctuation = (c >= 33 && c <= 47) || (c >= 58 && c <= 64) ||
                                 (c >= 91 && c <= 96) || (c >= 123 && c <= 126);
        if (space) flush();
        else if (!punctuation) token += static_cast<char>(c);
    }
    flush();

    return tokens;
}

void SpamFilter::addMessage(const std::string& text, bool isSpam) {
    std::unique_lock<std::shared_mutex> lock(modelMutex);
    addMessageUnlocked(text, isSpam);
}

void SpamFilter::addMessageUnlocked(const std::string& text, bool isSpam) {
    auto tokens = tokenize(text);
    for (const auto& token : tokens) {
        if (isSpam) {
            vocabulary[token].spamCount++;
        } else {
            vocabulary[token].hamCount++;
        }
    }
    if (isSpam) {
        totalSpam++;
    } else {
        totalHam++;
    }
}

void SpamFilter::train(const std::string& spamFile, const std::string& hamFile) {
    std::unique_lock<std::shared_mutex> lock(modelMutex);
    std::ifstream spamStream(spamFile);
    std::ifstream hamStream(hamFile);
    std::string line;
    if (!spamStream || !hamStream) throw std::runtime_error("Не удалось открыть обучающие файлы");

    while (std::getline(spamStream, line)) {
        addMessageUnlocked(line, true);
    }

    while (std::getline(hamStream, line)) {
        addMessageUnlocked(line, false);
    }
}

std::pair<std::string, std::string> SpamFilter::parseCsvLine(const std::string& line) {
    std::string label, message;

    size_t i = 0;

    while (i < line.size() && line[i] != ',') {
        label += line[i];
        i++;
    }
    if (i < line.size() && line[i] == ',') {
        i++;
    }

    if (i < line.size() && line[i] == '"') {
        i++;
        while (i < line.size()) {
            if (line[i] == '"') {
                if (i + 1 < line.size() && line[i + 1] == '"') {
                    message += '"';
                    i += 2;
                } else {
                    i++;
                    break;
                }
            } else {
                message += line[i];
                i++;
            }
        }
    } else {
        while (i < line.size()) {
            message += line[i];
            i++;
        }
    }

    return {label, message};
}

void SpamFilter::trainFromCsv(const std::string& csvFile) {
    std::unique_lock<std::shared_mutex> lock(modelMutex);
    std::ifstream file(csvFile);
    std::string line;

    if (!file.is_open()) {
        throw std::runtime_error("Не удалось открыть файл: " + csvFile);
    }

    std::cout << "Загрузка обучающих писем из " << csvFile << "..." << std::endl;

    int skipped = 0;
    bool firstLine = true;

    while (std::getline(file, line)) {
        if (line.empty()) {
            continue;
        }

        auto [label, message] = parseCsvLine(line);

        if (firstLine) {
            firstLine = false;
            std::string lowerLabel = toLower(label);
            if (lowerLabel == "category" || lowerLabel == "label" || lowerLabel == "class") {
                continue;
            }
        }

        if (message.empty()) {
            skipped++;
            continue;
        }

        std::string lowerLabel = toLower(label);
        if (lowerLabel == "spam") {
            addMessageUnlocked(message, true);
        } else if (lowerLabel == "ham") {
            addMessageUnlocked(message, false);
        } else {
            skipped++;
        }
    }

    std::cout << "Загружено писем: спам " << totalSpam
              << ", обычных " << totalHam
              << ", слов в словаре " << vocabulary.size() << std::endl;
    if (skipped > 0) {
        std::cout << "Пропущено некорректных строк: " << skipped << std::endl;
    }
}

double SpamFilter::evaluate(const std::string& csvFile, Backend backend) const {
    std::ifstream file(csvFile);
    std::string line;

    if (!file.is_open()) {
        std::cerr << "Ошибка: не удалось открыть файл " << csvFile << std::endl;
        return -1.0;
    }

    std::vector<std::string> messages;
    std::vector<unsigned char> labels;
    bool firstLine = true;

    while (std::getline(file, line)) {
        if (line.empty()) {
            continue;
        }

        auto [label, message] = parseCsvLine(line);

        if (firstLine) {
            firstLine = false;
            std::string lowerLabel = toLower(label);
            if (lowerLabel == "category" || lowerLabel == "label" || lowerLabel == "class") {
                continue;
            }
        }

        if (message.empty()) {
            continue;
        }

        label = toLower(label);
        if (label != "spam" && label != "ham") continue;
        messages.push_back(std::move(message));
        labels.push_back(label == "spam");
    }

    const auto predictions = classifyBatch(messages, backend);
    std::size_t tp = 0, fp = 0, tn = 0, fn = 0;
    for (std::size_t i = 0; i < messages.size(); ++i) {
        if (predictions[i]) (labels[i] ? tp : fp)++;
        else (labels[i] ? fn : tn)++;
    }
    std::size_t total = tp + fp + tn + fn;
    if (total == 0) {
        std::cout << "Контрольная выборка пуста" << std::endl;
        return -1.0;
    }

    double accuracy = static_cast<double>(tp + tn) / total;

    std::cout << "\n=== ОЦЕНКА НА КОНТРОЛЬНОЙ ВЫБОРКЕ ===" << std::endl;
    std::cout << "Сообщений: " << total << std::endl;
    std::cout << "Верно определён спам (TP):     " << tp << std::endl;
    std::cout << "Спам пропущен (FN):            " << fn << std::endl;
    std::cout << "Ложные срабатывания (FP):      " << fp << std::endl;
    std::cout << "Верно определено обычное (TN): " << tn << std::endl;
    std::cout << "Accuracy:  " << accuracy * 100.0 << "%" << std::endl;
    if (tp + fp > 0) {
        std::cout << "Precision: " << 100.0 * static_cast<double>(tp) / (tp + fp) << "%" << std::endl;
    }
    if (tp + fn > 0) {
        std::cout << "Recall:    " << 100.0 * static_cast<double>(tp) / (tp + fn) << "%" << std::endl;
    }

    return accuracy;
}

bool SpamFilter::classify(const std::string& email) const {
    std::shared_lock<std::shared_mutex> lock(modelMutex);
    return classifyUnlocked(email);
}

bool SpamFilter::classifyUnlocked(const std::string& email) const {
    if (!totalSpam && !totalHam) throw std::logic_error("Сначала нужно обучить модель");
    if (!totalSpam || !totalHam) return totalSpam != 0;
    auto tokens = tokenize(email);
    double spamLogProb = std::log(static_cast<double>(totalSpam) / (static_cast<double>(totalSpam) + totalHam));
    double hamLogProb = std::log(static_cast<double>(totalHam) / (static_cast<double>(totalSpam) + totalHam));
    int vocabSize = vocabulary.size();

    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const auto& token = tokens[i];
        auto it = vocabulary.find(token);
        double spamProb = alpha;
        double hamProb = alpha;

        if (it != vocabulary.end()) {
            spamProb += it->second.spamCount;
            hamProb += it->second.hamCount;
        }

        spamLogProb += std::log(spamProb / (totalSpam + alpha * vocabSize));
        hamLogProb += std::log(hamProb / (totalHam + alpha * vocabSize));
    }
    return spamLogProb > hamLogProb;
}

std::vector<unsigned char> SpamFilter::predictCpuUnlocked(const std::vector<std::string>& emails) const {
    std::vector<unsigned char> predictions(emails.size());
    std::exception_ptr error;
    #pragma omp parallel for schedule(dynamic,32) if(emails.size() > 1)
    for (std::size_t i = 0; i < emails.size(); ++i) {
        try {
            predictions[i] = classifyUnlocked(emails[i]);
        } catch (...) {
            #pragma omp critical(spam_predict_error)
            {
                if (!error) error = std::current_exception();
            }
        }
    }
    if (error) std::rethrow_exception(error);
    return predictions;
}

std::vector<unsigned char> SpamFilter::classifyBatch(const std::vector<std::string>& emails,
                                                      Backend backend) const {
    if (emails.empty()) return {};
    if (backend == Backend::CPU) {
        std::shared_lock<std::shared_mutex> lock(modelMutex);
        return predictCpuUnlocked(emails);
    }
    const bool useDevice = backend != Backend::VerifyHost;
    if (useDevice && omp_get_num_devices() == 0)
        throw std::runtime_error("OpenMP не видит ускоритель. Для CPU выбери --cpu.");

    struct Weight { double spam, ham; };
    std::vector<Weight> weights;
    std::vector<std::size_t> ids, offsets{0};
    std::vector<unsigned char> reference;
    double spamPrior, hamPrior;
    {
        std::shared_lock<std::shared_mutex> lock(modelMutex);
        if (!totalSpam && !totalHam) throw std::logic_error("Сначала нужно обучить модель");
        const double total = static_cast<double>(totalSpam) + totalHam;
        spamPrior = std::log(totalSpam / total);
        hamPrior = std::log(totalHam / total);
        const double spamDen = totalSpam + alpha * vocabulary.size();
        const double hamDen = totalHam + alpha * vocabulary.size();
        auto weight = [&](WordStats w) -> Weight {
            return {totalSpam ? std::log((w.spamCount + alpha) / spamDen) : 0.0,
                    totalHam ? std::log((w.hamCount + alpha) / hamDen) : 0.0};
        };
        std::unordered_map<std::string, std::size_t> index;
        index.reserve(vocabulary.size());
        weights.reserve(vocabulary.size()+1);
        weights.push_back(weight({}));
        for (const auto& entry : vocabulary) {
            index.emplace(entry.first, weights.size());
            weights.push_back(weight(entry.second));
        }
        for (const auto& email : emails) {
            for (const auto& word : tokenize(email)) {
                const auto it = index.find(word);
                ids.push_back(it == index.end() ? 0 : it->second);
            }
            offsets.push_back(ids.size());
        }
        if (backend != Backend::GPU) reference = predictCpuUnlocked(emails);
    }

    if (ids.empty()) ids.push_back(0);
    const std::size_t n = emails.size(), idCount = ids.size(), weightCount = weights.size();
    std::vector<unsigned char> predictions(n);
    const auto* words = ids.data();
    const auto* begin = offsets.data();
    const auto* table = weights.data();
    auto* out = predictions.data();
    int onHost = 1;
    #pragma omp target teams distribute parallel for \
        map(to:words[0:idCount],begin[0:n+1],table[0:weightCount]) map(from:out[0:n],onHost) \
        firstprivate(spamPrior,hamPrior) shared(onHost) if(target:useDevice)
    for (std::size_t i = 0; i < n; ++i) {
        if (i == 0) onHost = omp_is_initial_device();
        double spam = spamPrior, ham = hamPrior;
        for (std::size_t pos = begin[i]; pos < begin[i+1]; ++pos) {
            const auto w = table[words[pos]];
            spam += w.spam;
            ham += w.ham;
        }
        out[i] = spam > ham;
    }
    if (useDevice && onHost) throw std::runtime_error("OpenMP выполнил классификацию на CPU вместо GPU");
    std::cout << (onHost ? "Device=CPU(target-test)" : "Device=GPU") << " Messages=" << n << '\n';
    if (backend != Backend::GPU) {
        std::size_t differences = 0;
        for (std::size_t i = 0; i < n; ++i) differences += predictions[i] != reference[i];
        std::cout << (onHost ? "HostTarget_CPU_mismatches=" : "GPU_CPU_mismatches=") << differences << '\n';
        if (differences) throw std::runtime_error("Результаты классификации расходятся");
    }
    return predictions;
}

void SpamFilter::saveModel(const std::string& filename) const {
    std::shared_lock<std::shared_mutex> lock(modelMutex);
    std::ofstream file(filename);
    if (!file) throw std::runtime_error("Не удалось создать модель: " + filename);
    file << totalSpam << " " << totalHam << " " << alpha << std::endl;
    for (const auto& [word, stats] : vocabulary) {
        file << word << " " << stats.spamCount << " " << stats.hamCount << std::endl;
    }
}

void SpamFilter::loadModel(const std::string& filename) {
    std::unique_lock<std::shared_mutex> lock(modelMutex);
    std::ifstream file(filename);
    int spam, ham;
    double smoothing;
    if (!(file >> spam >> ham >> smoothing) || spam < 0 || ham < 0 ||
        !(smoothing > 0) || !std::isfinite(smoothing))
        throw std::runtime_error("Не удалось загрузить модель: " + filename);
    decltype(vocabulary) words;
    std::string word;
    while (file >> word) {
        WordStats stats;
        if (!(file >> stats.spamCount >> stats.hamCount) || stats.spamCount < 0 || stats.hamCount < 0)
            throw std::runtime_error("Повреждена запись модели: " + word);
        words.emplace(word, stats);
    }
    if (!file.eof()) throw std::runtime_error("Ошибка чтения модели");
    vocabulary.swap(words);
    totalSpam = spam; totalHam = ham; alpha = smoothing;
}
