#pragma once

// Assertion helper shared by the unit tests: EXPECT records a failure and carries on.
#include <iostream>

inline int g_failures = 0;

inline void expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL at line " << line << ": " << expr << '\n';
        ++g_failures;
    }
}

#define EXPECT(x) expect((x), #x, __LINE__)
