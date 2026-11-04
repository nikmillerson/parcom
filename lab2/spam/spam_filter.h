#ifndef SPAMFILTER_H
#define SPAMFILTER_H

#include <string>
#include <vector>
#include <unordered_map>
#include <utility>
#include <shared_mutex>

class SpamFilter {
private:
    struct WordStats {
        int spamCount = 0;
        int hamCount = 0;
    };

    std::unordered_map<std::string, WordStats> vocabulary;
    int totalSpam = 0;
    int totalHam = 0;
    double alpha = 1.0;
    mutable std::shared_mutex modelMutex;

    static std::vector<std::string> tokenize(const std::string& text);
    static std::string toLower(const std::string& str);
    // Вызываются только при уже захваченном modelMutex.
    bool classifyUnlocked(const std::string& email) const;
    void addMessage(const std::string& text, bool isSpam);
    static std::pair<std::string, std::string> parseCsvLine(const std::string& line);

public:
    SpamFilter(double smoothing = 1.0);
    void train(const std::string& spamFile, const std::string& hamFile);
    // Обучение и оценка по CSV в формате датасета UCI (Category,Message)
    void trainFromCsv(const std::string& csvFile);
    // Классификация контрольной выборки из CSV, возвращает accuracy
    double evaluate(const std::string& csvFile) const;
    bool classify(const std::string& email) const;
    void saveModel(const std::string& filename) const;
    void loadModel(const std::string& filename);
};

#endif