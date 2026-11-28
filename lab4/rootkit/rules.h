#pragma once
#include <cstdint>
#ifdef __CUDACC__
#define BOTH __host__ __device__
#else
#define BOTH
#endif

using Flag = unsigned char;
struct Process {
    std::uint32_t pid, ppid;
    std::uint64_t started;
    char name[64];
};
struct Service {
    std::uint32_t slot;
    std::uint64_t reference, observed;
};

enum Reason : Flag { NAME = 1, ZERO_PARENT = 2, MISSING = 4, SELF = 8, LATE = 16, PAIR = 32 };
struct Patterns { char words[4][16]; };
constexpr Patterns patterns = {{"necurs", "tdss", "rustock", "zeroaccess"}};

BOTH inline char lower_ascii(char c) {
    return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c;
}

BOTH inline int signature(const char* name, const Patterns& rules) {
    for (int k = 0; k < 4; ++k) {
        for (int i = 0; name[i]; ++i) {
            int j = 0;
            while (rules.words[k][j] && lower_ascii(name[i + j]) == rules.words[k][j]) ++j;
            if (!rules.words[k][j]) return k;
        }
    }
    return -1;
}

BOTH inline int find_pid(const Process* p, int n, std::uint32_t pid) {
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (p[mid].pid < pid) lo = mid + 1;
        else hi = mid;
    }
    return lo < n && p[lo].pid == pid ? lo : -1;
}

BOTH inline Flag inspect(const Process* p, int n, int i, const Patterns& rules) {
    const Process& child = p[i];
    Flag f = signature(child.name, rules) >= 0 ? NAME : 0;
    if (child.ppid == 0) {
        return Flag(f | ZERO_PARENT);
    }
    if (child.ppid == child.pid) return Flag(f | SELF);
    int j = find_pid(p, n, child.ppid);
    if (j < 0) return Flag(f | MISSING);
    if (child.started && p[j].started && p[j].started > child.started) f |= LATE;
    if (child.pid != 0 && p[j].ppid == child.pid) f |= PAIR;
    return f;
}
#undef BOTH
