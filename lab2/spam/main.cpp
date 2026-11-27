#include "spam_filter.h"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

int main(int argc, char* argv[]) try {
    Backend backend = Backend::CPU;
    std::vector<std::string> files;
    bool selected = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cpu" || arg == "--gpu" || arg == "--verify-gpu" || arg == "--verify-host") {
            if (selected) throw std::invalid_argument("Укажи только один режим");
            selected = true;
            backend = arg == "--cpu" ? Backend::CPU : arg == "--gpu" ? Backend::GPU :
                      arg == "--verify-gpu" ? Backend::VerifyGPU : Backend::VerifyHost;
        } else if (arg.rfind("--",0) == 0 || files.size() == 2) {
            throw std::invalid_argument("Запуск: spam_filter [--cpu|--gpu|--verify-gpu|--verify-host] [train.csv] [test.csv]");
        } else files.push_back(arg);
    }
    if (backend == Backend::CPU) std::cout << "Device=CPU\n";
    SpamFilter filter;
    std::string trainFile = files.empty() ? "spam.csv" : files[0];
    filter.trainFromCsv(trainFile);
    filter.saveModel("spam_model.dat");

    //ниже проходит классификация контрольной выборки
    if (files.size() == 2) {
        const auto& controlFile = files[1];
        if (filter.evaluate(controlFile,backend) < 0) return 1;
        SpamFilter loaded;
        loaded.loadModel("spam_model.dat");
        std::cout << "\n--- Контрольная выборка после загрузки модели из файла ---" << std::endl;
        if (loaded.evaluate(controlFile,backend) < 0) return 1;
    } else {
        std::vector<std::string> testEmails = {
            "Get cheap viagra now!!! Special offer!!!",
            "WINNER! You have won $1000, claim now at http://win-prize.example.com",
            "URGENT! Text WIN to 87121 to receive your free prize",
            "Hey, are we still meeting for lunch tomorrow?",
            "Thanks for your help with the report, really appreciate it.",
            "Do not forget about the team meeting at 14:00."
        };

        std::cout << "\n=== ТЕСТИРОВАНИЕ ===" << std::endl;
        const auto answers = filter.classifyBatch(testEmails, backend);
        for (std::size_t i = 0; i < testEmails.size(); ++i) {
            const auto& email = testEmails[i];
            bool isSpam = answers[i];
            std::cout << (isSpam ? "SPAM" : "HAM ") << " | " << email << std::endl;
        }
    }

    return 0;
} catch (const std::exception& e) {
    std::cerr << "Ошибка: " << e.what() << '\n';
    return 1;
}
