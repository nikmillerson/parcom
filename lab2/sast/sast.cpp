#include <iostream>
#include <vector>
#include <string>
#include <unordered_map>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <filesystem>
#include <exception>
#include <stdexcept>
#include <omp.h>
#include <iterator>

struct SecurityIssue {
    std::string type;
    std::string description;
    int line_number;
    std::string code_snippet;
    std::string filename;
};

struct CodeToken {
    std::string content;
    std::string type;  // "dangerous_function", "sensitive_data", "potential_credential", "identifier"
    int line_number;
};

class SASTAnalyzer {
private:
    std::vector<CodeToken> tokens;
    std::vector<SecurityIssue> issues;
    std::string current_filename;

    std::vector<std::string> sensitive_keywords = {
        "password", "secret", "key", "token", "auth"
    };

public:
    std::vector<std::string> code_only(const std::vector<std::string>& lines) {
        auto result = lines;
        bool blockComment = false;
        char quote = 0;
        bool escaped = false;
        for (auto& line : result) {
            for (std::size_t i = 0; i < line.size(); ++i) {
                const char c = line[i];
                const char next = i + 1 < line.size() ? line[i + 1] : '\0';
                if (blockComment) {
                    line[i] = ' ';
                    if (c == '*' && next == '/') {
                        line[++i] = ' ';
                        blockComment = false;
                    }
                } else if (quote) {
                    line[i] = ' ';
                    if (escaped) escaped = false;
                    else if (c == '\\') escaped = true;
                    else if (c == quote) quote = 0;
                } else if (c == '/' && next == '/') {
                    std::fill(line.begin() + i, line.end(), ' ');
                    break;
                } else if (c == '/' && next == '*') {
                    line[i] = ' ';
                    line[++i] = ' ';
                    blockComment = true;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                    line[i] = ' ';
                }
            }
            // Обратный слеш перед переводом строки продолжает литерал.
            escaped = false;
        }
        return result;
    }

    void tokenize(const std::vector<std::string>& source_lines) {
        tokens.clear();
        const auto lines = code_only(source_lines);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            for (std::size_t pos = 0; pos < lines[i].size();) {
                unsigned char c = lines[i][pos];
                if (std::isspace(c)) { ++pos; continue; }
                const std::size_t begin = pos++;
                if (std::isalnum(c) || c == '_') {
                    while (pos < lines[i].size() &&
                           (std::isalnum(static_cast<unsigned char>(lines[i][pos])) ||
                            lines[i][pos] == '_')) ++pos;
                }
                tokens.push_back({lines[i].substr(begin, pos - begin),
                                  "identifier", static_cast<int>(i + 1)});
            }
        }
    }


    void analyze_patterns(const std::vector<std::string>& source_lines) {
        std::vector<std::size_t> borders(source_lines.size() + 1);
        std::size_t pos = 0;     //каждый поток записывает предупреждения только в список своей строки
        for (std::size_t line = 0; line < source_lines.size(); ++line) {
            borders[line] = pos;
            while (pos < tokens.size() &&
                   tokens[pos].line_number == static_cast<int>(line + 1)) ++pos;
        }
        borders.back() = tokens.size();
        std::vector<std::vector<SecurityIssue>> lineIssues(source_lines.size());
        std::vector<std::exception_ptr> errors(source_lines.size());

        #pragma omp parallel for schedule(dynamic, 32)
        for (std::size_t line = 0; line < source_lines.size(); ++line) {
            try {
                for (std::size_t i = borders[line]; i < borders[line + 1]; ++i) {
                    const auto& word = tokens[i].content;
                    const bool call = i + 1 < tokens.size() && tokens[i + 1].content == "(";
                    auto add = [&](const std::string& type, const std::string& text) {
                        lineIssues[line].push_back({type, text + word,
                            static_cast<int>(line + 1), source_lines[line], current_filename});
                    };
                    if (call && (word == "strcpy" || word == "strcat" || word == "gets"))
                        add("BUFFER_OVERFLOW", "Небезопасная функция: ");
                    if (call && (word == "printf" || word == "sprintf" || word == "scanf"))
                        add("FORMAT_STRING", "Проверить форматную строку: ");
                    if (call && (word == "system" || word == "popen"))
                        add("COMMAND_INJECTION", "Проверить системную команду: ");
                    if (std::find(sensitive_keywords.begin(), sensitive_keywords.end(), word)
                            != sensitive_keywords.end() || word.find("pass") != std::string::npos)
                        add("SENSITIVE_DATA_EXPOSURE", "Проверить чувствительные данные: ");
                }
            } catch (...) {
                errors[line] = std::current_exception();
            }
        }
        //неявный барьер OpenMP уже завершил все записи к этому моменту
        for (std::size_t line = 0; line < lineIssues.size(); ++line) {
            if (errors[line]) std::rethrow_exception(errors[line]);
            issues.insert(issues.end(), lineIssues[line].begin(), lineIssues[line].end());
        }
    }

    void analyze_memory_leaks() {
        struct Allocation { std::string variable, kind; int line; };
        std::vector<Allocation> pending;
        int depth = 0, functionDepth = -1;
        auto report = [&]() {
            for (const auto& a : pending) {
                issues.push_back({"MEMORY_LEAK",
                    "Возможная утечка: " + a.kind + " без " +
                    (a.kind == "malloc" ? "free" : "delete") + " для " + a.variable,
                    a.line, "Не найдено освобождение в этой функции", current_filename});
            }
            pending.clear();
        };
        for (std::size_t i = 0; i < tokens.size(); ++i) {
            const auto& word = tokens[i].content;
            if (word == "{") {
                ++depth;
                // Простой matcher обычных определений функций: ... (...) { ... }
                if (functionDepth < 0 && i > 0 && tokens[i - 1].content == ")")
                    functionDepth = depth;
            } else if (word == "}") {
                if (depth == functionDepth) { report(); functionDepth = -1; }
                --depth;
            } else if (functionDepth >= 0 &&
                       (word == "new" || (word == "malloc" && i + 1 < tokens.size() &&
                                                         tokens[i + 1].content == "("))) {
                std::string variable = "<неизвестная переменная>";
                for (std::size_t j = i; j > 0; --j) {
                    const auto& previous = tokens[j - 1].content;
                    if (previous == ";" || previous == "{" || previous == "}") break;
                    if (previous == "=" && j >= 2) {
                        variable = tokens[j - 2].content;
                        break;
                    }
                }
                pending.push_back({variable, word, tokens[i].line_number});
            } else if (functionDepth >= 0 && (word == "free" || word == "delete")) {
                std::size_t j = i + 1;
                if (word == "free") {
                    if (j >= tokens.size() || tokens[j].content != "(") continue;
                    ++j;
                } else if (j + 1 < tokens.size() && tokens[j].content == "[" &&
                                                       tokens[j + 1].content == "]") j += 2;
                if (j >= tokens.size()) continue;
                const std::string kind = word == "free" ? "malloc" : "new";
                auto found = std::find_if(pending.rbegin(), pending.rend(), [&](const Allocation& a) {
                    return a.variable == tokens[j].content && a.kind == kind;
                });
                if (found != pending.rend()) pending.erase(std::next(found).base());
            }
        }
        report();
    }

    void analyze(const std::vector<std::string>& source_code,
                 const std::string& filename = "") {
        current_filename = filename;

        std::cout << "Начало SAST анализа";
        if (!filename.empty()) {
            std::cout << ": " << filename;
        }
        std::cout << "..." << std::endl;

        tokenize(source_code);
        std::cout << "Токенизация завершена. Найдено токенов: " << tokens.size() << std::endl;

        analyze_patterns(source_code);
        analyze_memory_leaks();

        std::cout << "Анализ завершен. Найдено проблем: " << issues.size() << std::endl;
    }

    void print_results() {
        std::cout << "\n=== РЕЗУЛЬТАТЫ SAST АНАЛИЗА ===" << std::endl;

        std::unordered_map<std::string, std::vector<SecurityIssue>> grouped_issues;

        for (const auto& issue : issues) {
            grouped_issues[issue.type].push_back(issue);
        }

        for (const auto& group : grouped_issues) {
            std::cout << "\n--- " << group.first << " (" << group.second.size() << " найденных) ---" << std::endl;

            for (const auto& issue : group.second) {
                if (!issue.filename.empty()) {
                    std::cout << issue.filename << ":" << issue.line_number
                              << ": " << issue.description << std::endl;
                } else {
                    std::cout << "Строка " << issue.line_number << ": "
                              << issue.description << std::endl;
                }
                std::cout << "   Контекст: " << issue.code_snippet << std::endl;
            }
        }

        std::cout << "\n=== СВОДНАЯ СТАТИСТИКА ===" << std::endl;
        std::cout << "Всего проблем безопасности: " << issues.size() << std::endl;

        for (const auto& group : grouped_issues) {
            std::cout << group.first << ": " << group.second.size() << std::endl;
        }
    }

    const std::vector<SecurityIssue>& get_issues() const {
        return issues;
    }
};

std::vector<std::string> read_source_file(const std::string& filename) {
    std::vector<std::string> lines;
    std::ifstream file(filename);
    std::string line;
    if (!file) throw std::runtime_error("Не удалось открыть файл: " + filename);

    while (std::getline(file, line)) {
        lines.push_back(line);
    }

    return lines;
}

bool has_source_extension(const std::filesystem::path& path) {
    static const std::set<std::string> source_extensions = {
        ".c", ".cpp", ".cc", ".cxx", ".h", ".hpp"
    };
    return source_extensions.count(path.extension().string()) > 0;
}

std::vector<std::string> collect_files(int argc, char* argv[]) {
    std::vector<std::string> files;

    for (int i = 1; i < argc; i++) {
        std::filesystem::path path(argv[i]);

        if (std::filesystem::is_directory(path)) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(path)) {
                if (entry.is_regular_file() && has_source_extension(entry.path())) {
                    files.push_back(entry.path().string());
                }
            }
        } else if (std::filesystem::exists(path)) {
            files.push_back(path.string());
        } else {
            std::cerr << "Файл или каталог не найден: " << path.string() << std::endl;
        }
    }

    std::sort(files.begin(), files.end());
    return files;
}

int main(int argc, char* argv[]) try {
    if (argc < 2) {
        std::cerr << "Использование: sast <файл или каталог> [ещё файлы/каталоги...]" << std::endl;
        std::cerr << "Анализирует исходники C/C++ на уязвимости" << std::endl;
        return 1;
    }

    SASTAnalyzer analyzer;

    std::vector<std::string> files = collect_files(argc, argv);

    if (files.empty()) {
        std::cerr << "Не найдено файлов для анализа" << std::endl;
        return 1;
    }

    for (const auto& file : files) {
        std::vector<std::string> source_code = read_source_file(file);

        if (!source_code.empty()) {
            analyzer.analyze(source_code, file);
        }
    }

    analyzer.print_results();

    return 0;
} catch (const std::exception& error) {
    std::cerr << "Ошибка: " << error.what() << '\n';
    return 1;
}
