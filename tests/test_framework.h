#pragma once
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace sfh::test {
using TestFn = void (*)();
struct TestCase { const char* name; TestFn fn; };
inline std::vector<TestCase>& cases() { static std::vector<TestCase> value; return value; }
struct Registrar {
    Registrar(const char* name, TestFn fn) { cases().push_back({name, fn}); }
};
[[noreturn]] inline void fail(const char* expression, const char* file, int line) {
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
    std::exit(1);
}
}

#define SFH_TEST(name) \
    static void name(); \
    static ::sfh::test::Registrar name##_registrar(#name, &name); \
    static void name()
#define SFH_REQUIRE(expression) \
    do { if (!(expression)) ::sfh::test::fail(#expression, __FILE__, __LINE__); } while (false)
