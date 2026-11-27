#ifndef SPAMFILTER_H
#define SPAMFILTER_H

#include <string>
#include <vector>
#include <unordered_map>
#include <utility>
#include <shared_mutex>

enum class Backend { CPU, GPU, VerifyGPU, VerifyHost };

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
    bool classifyUnlocked(const std::string& email) const;
    void addMessageUnlocked(const std::string& text, bool isSpam);
    std::vector<unsigned char> predictCpuUnlocked(const std::vector<std::string>& emails) const;
    static std::pair<std::string, std::string> parseCsvLine(const std::string& line);

public:
    SpamFilter(double smoothing = 1.0);
    void addMessage(const std::string& text, bool isSpam);
    void train(const std::string& spamFile, const std::string& hamFile);
    void trainFromCsv(const std::string& csvFile);
    double evaluate(const std::string& csvFile, Backend backend = Backend::CPU) const;
    std::vector<unsigned char> classifyBatch(const std::vector<std::string>& emails,
                                             Backend backend = Backend::CPU) const;
    bool classify(const std::string& email) const;
    void saveModel(const std::string& filename) const;
    void loadModel(const std::string& filename);
};

#endif
