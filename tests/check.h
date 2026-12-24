#pragma once
#include <cmath>
#include <cstdio>
inline int g_failed = 0;
#define CHECK(c) \
    do { if (!(c)) { std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); g_failed++; } } while (0)
#undef NEAR  // a leftover of 16-bit Windows headers
#define NEAR(a, b, tol) \
    do { const double x_ = (a), y_ = (b); \
         if (!(std::fabs(x_ - y_) <= (tol))) { \
             std::printf("FAILED %s:%d: %s = %g, expected %g +- %g\n", __FILE__, __LINE__, #a, x_, y_, double(tol)); g_failed++; } } while (0)
