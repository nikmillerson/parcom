#pragma once
#include <cstddef>
#ifdef __CUDACC__
#define HD __host__ __device__
#else
#define HD
#endif

template<std::size_t N>
HD inline bool contains(const char* text, std::size_t length,
                        const char (&pattern)[N]) {
    constexpr std::size_t patternLength = N - 1;
    if (length < patternLength) return false;
    for (std::size_t i = 0; i <= length - patternLength; ++i) {
        std::size_t j = 0;
        while (j < patternLength && text[i + j] == pattern[j]) ++j;
        if (j == patternLength) return true;
    }
    return false;
}

HD inline int classify(const char* text, std::size_t length) {
    if (contains(text, length, "' OR '1'='1")) return 3;
    if (contains(text, length, "<script>")) return 2;
    return contains(text, length, "../") ? 1 : 0;
}
#undef HD
