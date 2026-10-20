#include "sha1_bruteforce.h"
#include <iostream>
#include <stdexcept>

int main(int argc, char* argv[]) {
    if (argc != 6) {
        std::cout << "Перебор: " << argv[0] << " brute HASH MIN MAX CHARSET\n"
                  << "Словарь: " << argv[0] << " dict HASH MIN MAX FILE\n"
                  << "Словарь с преобразованиями: " << argv[0] << " rules HASH MIN MAX FILE\n";
        return 1;
    }
    try {
        SHA1BruteForce search;
        search.setTargetHash(argv[2]);
        search.setLengthRange(std::stoi(argv[3]), std::stoi(argv[4]));
        std::string result;
        const std::string mode = argv[1];
        bool found;
        if (mode == "brute") {
            search.setCharset(argv[5]);
            found = search.bruteForce(result);
        } else if (mode == "dict" || mode == "rules") {
            search.setDictionaryFile(argv[5]);
            if (mode == "rules") search.setDictionaryRules({"all"});
            found = search.dictionaryAttack(result);
        } else {
            throw std::invalid_argument("Неизвестный режим");
        }
        if (found) std::cout << "Найдено соответствие: " << result << '\n';
        else std::cout << "Соответствие не найдено\n";
        std::cout << "Всего попыток: " << search.getTotalAttempts()
                  << "\nВремя: " << search.getElapsedTime()
                  << " секунд\nСкорость: " << search.getSpeed() << " попыток/с\n";
        return found ? 0 : 2;
    } catch (const std::exception& e) {
        std::cerr << "Ошибка: " << e.what() << '\n';
        return 1;
    }
}
