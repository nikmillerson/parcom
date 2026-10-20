#include "spam_filter.h"
#include <fstream>
#include <sstream>
#include <iostream>
#include <algorithm>
#include <cmath>
#include <omp.h>

SpamFilter::SpamFilter(double smoothing) : alpha(smoothing) {}

std::string SpamFilter::toLower(const std::string& str) {
    std::string result = str;
    std::transform(result.begin(), result.end(), result.begin(), ::tolower);
    return result;
}

std::vector<std::string> SpamFilter::tokenize(const std::string& text) {
    std::vector<std::string> tokens;
    std::stringstream ss(text);
    std::string token;
    
    while (ss >> token) {
        token.erase(std::remove_if(token.begin(), token.end(), ::ispunct), token.end());
        token = toLower(token);
        if (!token.empty() && token.length() > 2) tokens.push_back(token);
    }
    
    return tokens;
}

void SpamFilter::addMessage(const std::string& text, bool isSpam) {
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
    std::ifstream spamStream(spamFile);
    std::ifstream hamStream(hamFile);
    std::string line;
    
    while (std::getline(spamStream, line)) {
        addMessage(line, true);
    }
    
    while (std::getline(hamStream, line)) {
        addMessage(line, false);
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
    std::ifstream file(csvFile);
    std::string line;
    
    if (!file.is_open()) {
        std::cerr << "Ошибка: не удалось открыть файл " << csvFile << std::endl;
        return;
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
            addMessage(message, true);
        } else if (lowerLabel == "ham") {
            addMessage(message, false);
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

double SpamFilter::evaluate(const std::string& csvFile) {
    std::ifstream file(csvFile);
    std::string line;
    
    if (!file.is_open()) {
        std::cerr << "Ошибка: не удалось открыть файл " << csvFile << std::endl;
        return -1.0;
    }
    
    int tp = 0, fp = 0, tn = 0, fn = 0;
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
        
        bool isSpam = (toLower(label) == "spam");
        bool predicted = classify(message);
        
        if (isSpam && predicted) {
            tp++;
        } else if (!isSpam && predicted) {
            fp++;
        } else if (!isSpam && !predicted) {
            tn++;
        } else {
            fn++;
        }
    }
    
    int total = tp + fp + tn + fn;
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

bool SpamFilter::classify(const std::string& email) {
    auto tokens = tokenize(email);
    double spamLogProb = std::log(static_cast<double>(totalSpam) / (totalSpam + totalHam));
    double hamLogProb = std::log(static_cast<double>(totalHam) / (totalSpam + totalHam));
    int vocabSize = vocabulary.size();
    
    #pragma omp parallel for reduction(+:spamLogProb, hamLogProb)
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

void SpamFilter::saveModel(const std::string& filename) {
    std::ofstream file(filename);
    file << totalSpam << " " << totalHam << " " << alpha << std::endl;
    for (const auto& [word, stats] : vocabulary) {
        file << word << " " << stats.spamCount << " " << stats.hamCount << std::endl;
    }
}

void SpamFilter::loadModel(const std::string& filename) {
    std::ifstream file(filename);
    file >> totalSpam >> totalHam >> alpha;
    
    std::string word;
    int spamCount, hamCount;
    while (file >> word >> spamCount >> hamCount) {
        vocabulary[word] = {spamCount, hamCount};
    }
}
