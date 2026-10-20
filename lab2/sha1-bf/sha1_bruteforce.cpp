#include "sha1_bruteforce.h"
#include <iostream>
#include <iomanip>
#include <sstream>
#include <cmath>
#include <fstream>
#include <algorithm>
#include <cctype>
#include <atomic>
#include <exception>
#include <limits>
#include <stdexcept>
#include <omp.h>

// в этой функции обработка одного 64-байтового блока SHA1
void sha1_block(const unsigned char* block, uint32_t h[5]) {
    uint32_t w[80];
    for (int j = 0; j < 16; ++j) {
        w[j] = (static_cast<uint32_t>(block[j*4]) << 24) |
               (static_cast<uint32_t>(block[j*4+1]) << 16) |
               (static_cast<uint32_t>(block[j*4+2]) << 8) |
               static_cast<uint32_t>(block[j*4+3]);
    }
    for (int j = 16; j < 80; ++j) {
        uint32_t x = w[j-3] ^ w[j-8] ^ w[j-14] ^ w[j-16];
        w[j] = (x << 1) | (x >> 31);
    }

    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int j = 0; j < 80; ++j) {
        uint32_t f, k;
        if (j < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999;
        } else if (j < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1;
        } else if (j < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDC;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6;
        }
        uint32_t temp = (a << 5 | a >> 27) + f + e + k + w[j];
        e = d;
        d = c;
        c = (b << 30) | (b >> 2);
        b = a;
        a = temp;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

SHA1BruteForce::SHA1BruteForce()
    : minLength(1), maxLength(6), totalAttempts(0), elapsedTime(0.0) {
    charset = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
}

SHA1BruteForce::~SHA1BruteForce() {
}

void SHA1BruteForce::setTargetHash(const std::string& targetHash) {
    if (targetHash.size() != 40 || !std::all_of(targetHash.begin(), targetHash.end(),
            [](unsigned char c) { return std::isxdigit(c); }))
        throw std::invalid_argument("SHA-1 должен содержать 40 шестнадцатеричных символов");
    this->targetHash = targetHash;
    std::transform(this->targetHash.begin(), this->targetHash.end(),
                   this->targetHash.begin(), [](unsigned char c) { return std::tolower(c); });
}

void SHA1BruteForce::setCharset(const std::string& charset) {
    this->charset = charset;
}

void SHA1BruteForce::setLengthRange(int minLength, int maxLength) {
    if (minLength < 1 || maxLength < minLength || maxLength > 55)
        throw std::invalid_argument("Нужен диапазон 1 <= min <= max <= 55");
    this->minLength = minLength;
    this->maxLength = maxLength;
}

void SHA1BruteForce::setProgressCallback(std::function<void(int, long long, double)> callback) {
    this->progressCallback = callback;
}

void SHA1BruteForce::setDictionaryFile(const std::string& dictionaryPath) {
    this->dictionaryPath = dictionaryPath;
}

void SHA1BruteForce::setDictionaryRules(const std::vector<std::string>& rules) {
    this->dictionaryRules = rules;
}

std::string SHA1BruteForce::computeSHA1(const std::string& input) {
    std::string msg = input;
    uint64_t original_bit_len = static_cast<uint64_t>(input.size()) * 8;

    msg += static_cast<char>(0x80);
    while ((msg.size() * 8) % 512 != 448) {
        msg += static_cast<char>(0x00);
    }
    for (int i = 7; i >= 0; --i) {
        msg += static_cast<char>((original_bit_len >> (i * 8)) & 0xFF);
    }

    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};

    for (size_t i = 0; i < msg.size(); i += 64) {
        sha1_block(reinterpret_cast<const unsigned char*>(msg.data() + i), h);
    }

    return toHexString(h[0]) + toHexString(h[1]) + toHexString(h[2]) +
           toHexString(h[3]) + toHexString(h[4]);
}

std::string SHA1BruteForce::toHexString(uint32_t value)
{
    std::stringstream ss;
    ss << std::hex << std::setfill('0') << std::setw(8) << value;
    return ss.str();
}

//проверяем переполнение до умножения
long long SHA1BruteForce::calculateTotalCombinations() const {
    long long total = 0, count = 1;
    for (int len = 1; len <= maxLength; ++len) {
        if (charset.empty() || count > std::numeric_limits<long long>::max() / static_cast<long long>(charset.size()))
            throw std::overflow_error("Слишком большой диапазон перебора");
        count *= charset.size();
        if (len >= minLength) {
            if (total > std::numeric_limits<long long>::max() - count)
                throw std::overflow_error("Слишком большой диапазон перебора");
            total += count;
        }
    }
    return total;
}

std::vector<std::string> SHA1BruteForce::applyRules(const std::string& word) {
    std::vector<std::string> transformations;
    transformations.push_back(word);

    std::string upper = word;
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return std::toupper(c); });
    transformations.push_back(upper);

    std::string lower = word;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    transformations.push_back(lower);

    if (!word.empty()) {
        std::string capitalized = word;
        capitalized[0] = std::toupper(static_cast<unsigned char>(capitalized[0]));
        transformations.push_back(capitalized);
    }

    for (int i = 0; i <= 999; i++) {
        transformations.push_back(word + std::to_string(i));
        if (i <= 99) {
            transformations.push_back(word + (i < 10 ? "0" + std::to_string(i) : std::to_string(i)));
        }
    }

    std::string leet = word;
    std::replace(leet.begin(), leet.end(), 'a', '@');
    std::replace(leet.begin(), leet.end(), 'e', '3');
    std::replace(leet.begin(), leet.end(), 'i', '1');
    std::replace(leet.begin(), leet.end(), 'o', '0');
    std::replace(leet.begin(), leet.end(), 's', '$');
    transformations.push_back(leet);

    transformations.push_back(word + word);

    std::string reversed = word;
    std::reverse(reversed.begin(), reversed.end());
    transformations.push_back(reversed);

    std::sort(transformations.begin(), transformations.end());
    transformations.erase(std::unique(transformations.begin(), transformations.end()), transformations.end());

    return transformations;
}

bool SHA1BruteForce::dictionaryAttack(std::string& result) {
    result.clear();
    totalAttempts = 0;
    elapsedTime = 0;
    std::ifstream file(dictionaryPath);
    if (!file) throw std::runtime_error("Не удалось открыть словарь: " + dictionaryPath);

    const double started = omp_get_wtime();
    std::vector<std::string> dictionaryWords;
    std::string word;
    while (std::getline(file, word)) {
        if (!word.empty() && word.back() == '\r') word.pop_back();
        if (!word.empty()) dictionaryWords.push_back(word);
    }
    if (file.bad()) throw std::runtime_error("Ошибка чтения словаря");

    std::atomic<bool> stopped{false};
    std::exception_ptr error;
    long long attempts = 0;
    const long long wordCount = static_cast<long long>(dictionaryWords.size());
    //здесь каждая итерация работает со своим словом и локальными кандидатами
    #pragma omp parallel for schedule(dynamic, 16) reduction(+:attempts)
    for (long long i = 0; i < wordCount; ++i) {
        if (stopped.load()) continue;
        try {
            auto candidates = dictionaryRules.empty()
                ? std::vector<std::string>{dictionaryWords[i]} : applyRules(dictionaryWords[i]);
            for (const auto& candidate : candidates) {
                if (stopped.load()) break;
                if (candidate.size() < static_cast<size_t>(minLength) ||
                    candidate.size() > static_cast<size_t>(maxLength)) continue;
                ++attempts;
                if (computeSHA1(candidate) == targetHash) {
                    #pragma omp critical(search_result)
                    {
                        if (!stopped.load()) {
                            result = candidate;
                            stopped.store(true);
                        }
                    }
                    break;
                }
            }
        } catch (...) {
            #pragma omp critical(search_result)
            {
                if (!error) error = std::current_exception();
                stopped.store(true);
            }
        }
    }
    totalAttempts = attempts;
    elapsedTime = omp_get_wtime() - started;
    if (error) std::rethrow_exception(error);
    if (progressCallback && !stopped.load()) progressCallback(0, totalAttempts, 100.0);
    return stopped.load();
}

bool SHA1BruteForce::hybridAttack(std::string& result) {
    std::cout << "Starting hybrid attack (dictionary + brute force)..." << std::endl;

    if (!dictionaryPath.empty()) {
        std::cout << "Trying dictionary attack first..." << std::endl;
        if (dictionaryAttack(result)) {
            return true;
        }
        std::cout << "Dictionary attack failed, switching to brute force..." << std::endl;
    }

    return bruteForce(result);
}

bool SHA1BruteForce::bruteForce(std::string& result) {
    result.clear();
    std::atomic<bool> found{false};
    std::exception_ptr error;
    totalAttempts = 0;
    elapsedTime = 0.0;

    const int charsetSize = static_cast<int>(charset.size());
    if (charsetSize <= 0 || charsetSize > 128) {
        throw std::invalid_argument("Нужен алфавит от 1 до 128 байтов");
    }
    if (targetHash.size() != 40 || maxLength > 55) {
        std::cerr << "Некорректные параметры перебора" << std::endl;
        return false;
    }

    char charsetBuf[128];
    for (int i = 0; i < charsetSize; i++) {
        charsetBuf[i] = charset[i];
    }

    uint32_t targetH[5];
    for (int w = 0; w < 5; w++) {
        uint32_t value = 0;
        for (int c = 0; c < 8; c++) {
            char hc = targetHash[w * 8 + c];
            int digit = (hc <= '9') ? hc - '0'
                        : std::tolower(static_cast<unsigned char>(hc)) - 'a' + 10;
            value = (value << 4) | static_cast<uint32_t>(digit);
        }
        targetH[w] = value;
    }

    const double started = omp_get_wtime();
    long long totalCombinations = calculateTotalCombinations();

    for (int length = minLength; length <= maxLength && !found; length++) {
        long long combinationsForLength = 1;
        for (int k = 0; k < length; ++k) combinationsForLength *= charsetSize;

        for (long long base = 0; base < combinationsForLength && !found.load();) {
            const long long end = base + std::min(4096LL, combinationsForLength - base);
            long long attempts = 0;
            #pragma omp parallel for schedule(dynamic, 64) reduction(+:attempts)
            for (long long i = base; i < end; ++i) {
                if (found.load()) continue;
                try {
                    char candidate[64];
                    long long temp = i;
                    for (int k = 0; k < length; k++) {
                        candidate[k] = charsetBuf[temp % charsetSize];
                        temp /= charsetSize;
                    }

                    unsigned char block[64];
                    for (int k = 0; k < length; k++) {
                        block[k] = static_cast<unsigned char>(candidate[k]);
                    }
                    block[length] = 0x80;
                    for (int k = length + 1; k < 64; k++) {
                        block[k] = 0;
                    }
                    uint64_t bits = static_cast<uint64_t>(length) * 8;
                    for (int k = 0; k < 8; k++) {
                        block[63 - k] = static_cast<unsigned char>((bits >> (8 * k)) & 0xFF);
                    }

                    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
                    sha1_block(block, h);

                    if (h[0] == targetH[0] && h[1] == targetH[1] && h[2] == targetH[2] &&
                        h[3] == targetH[3] && h[4] == targetH[4]) {
                        #pragma omp critical(search_result)
                        {
                            if (!found.load()) {
                                result.assign(candidate, length);
                                found.store(true);
                            }
                        }
                    }

                    ++attempts;
                } catch (...) {
                    #pragma omp critical(search_result)
                    {
                        if (!error) error = std::current_exception();
                        found.store(true);
                    }
                }
            }
            totalAttempts += attempts;
            base = end;
            if (error) std::rethrow_exception(error);
        }

        if (progressCallback) {
            double progress =
                static_cast<double>(totalAttempts) / totalCombinations * 100.0;
            progressCallback(length, totalAttempts, progress);
        }
    }

    elapsedTime = omp_get_wtime() - started;
    return found.load();
}

bool SHA1BruteForce::bruteForceWithMask(std::string& result, const std::string& mask) {
    bool found = false;
    totalAttempts = 0;
    startTime = clock();

    int variableCount = 0;
    for (char c : mask) {
        if (c == '?') variableCount++;
    }

    if (variableCount == 0) {
        std::string candidateHash = computeSHA1(mask);
        if (candidateHash == targetHash) {
            result = mask;
            found = true;
        }
        totalAttempts = 1;
        elapsedTime = (clock() - startTime) / (double)CLOCKS_PER_SEC;
        return found;
    }

    long long combinationsForMask = static_cast<long long>(std::pow(charset.size(), variableCount));

    for (long long i = 0; i < combinationsForMask; i++) {
        if (found) continue;

        std::string candidate = mask;
        long long temp = i;

        for (char& c : candidate) {
            if (c == '?') {
                int charIndex = temp % charset.size();
                c = charset[charIndex];
                temp /= charset.size();
            }
        }

        std::string candidateHash = computeSHA1(candidate);

        if (candidateHash == targetHash) {
            found = true;
            result = candidate;
        }

        totalAttempts++;

        if (progressCallback && totalAttempts % 10000 == 0) {
            double progress = static_cast<double>(totalAttempts) / combinationsForMask * 100.0;
            progressCallback(variableCount, totalAttempts, progress);
        }
    }

    elapsedTime = (clock() - startTime) / (double)CLOCKS_PER_SEC;
    return found;
}

long long SHA1BruteForce::getTotalAttempts() {
    return totalAttempts;
}

double SHA1BruteForce::getElapsedTime() {
    return elapsedTime;
}

double SHA1BruteForce::getSpeed() {
    return elapsedTime > 0 ? totalAttempts / elapsedTime : 0;
}
