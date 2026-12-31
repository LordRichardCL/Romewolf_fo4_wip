#pragma once
#include <cstdio>

inline int g_checks, g_failures;
#define CHECK(what) \
    do { \
        ++g_checks; \
        if (!(what)) { \
            ++g_failures; \
            std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #what); \
        } \
    } while (0)

inline int Finish()
{
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
