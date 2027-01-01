#include "test_framework.h"

#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
    const char* filter = nullptr;
    if (argc != 1) {
        if (argc != 3 || std::strcmp(argv[1], "--filter") != 0 || argv[2][0] == '\0') {
            std::fprintf(stderr, "usage: %s [--filter <nonempty>]\n", argv[0]);
            return 2;
        }
        filter = argv[2];
    }
    size_t run_count = 0;
    for (const auto& test : sfh::test::cases()) {
        if (filter != nullptr && std::strstr(test.name, filter) == nullptr) {
            continue;
        }
        std::printf("RUN  %s\n", test.name);
        test.fn();
        ++run_count;
    }
    if (run_count == 0) {
        std::fprintf(stderr, "ERROR no tests matched filter: %s\n", filter);
        return 1;
    }
    std::printf("PASS %zu tests\n", run_count);
    return 0;
}
