#include "test_framework.h"
#include "sfh/font_format.h"

#include <charconv>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <span>
#include <string_view>
#include <vector>

namespace {

constexpr std::uintmax_t maximum_font_size = sizeof(sfh::DiskHeader) +
    std::uintmax_t{(std::numeric_limits<std::uint16_t>::max)()} * sizeof(sfh::DiskGlyph) +
    std::uintmax_t{(std::numeric_limits<std::uint16_t>::max)()} * sizeof(sfh::DiskLigature) +
    std::uintmax_t{(std::numeric_limits<std::uint16_t>::max)()} * sizeof(sfh::DiskKerning);
static_assert(maximum_font_size == 2'883'572);

bool parse_positive_decimal(const char* text, std::uint32_t& value) {
    if (!text || text[0] == '\0') return false;
    const std::string_view input{text};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), value, 10);
    return parsed.ec == std::errc{} && parsed.ptr == input.data() + input.size() && value != 0;
}

int validate_font(const char* path, const char* width_text, const char* height_text) {
    std::uint32_t width{};
    std::uint32_t height{};
    if (!path || path[0] == '\0' || !parse_positive_decimal(width_text, width) ||
        !parse_positive_decimal(height_text, height)) {
        return 2;
    }

    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        std::fprintf(stderr, "ERROR cannot open font: %s\n", path);
        return 1;
    }
    const auto end = input.tellg();
    if (end == std::streampos{-1}) {
        std::fprintf(stderr, "ERROR cannot size font: %s\n", path);
        return 1;
    }
    const auto length = static_cast<std::uintmax_t>(static_cast<std::streamoff>(end));
    if (length > maximum_font_size ||
        length > (std::numeric_limits<std::size_t>::max)() ||
        length > static_cast<std::uintmax_t>((std::numeric_limits<std::streamsize>::max)())) {
        std::fprintf(stderr, "ERROR font is too large: %s\n", path);
        return 1;
    }
    std::vector<std::byte> bytes;
    try {
        bytes.resize(static_cast<std::size_t>(length));
    } catch (const std::bad_alloc&) {
        std::fprintf(stderr, "ERROR cannot allocate font buffer: %s\n", path);
        return 1;
    }
    input.seekg(0, std::ios::beg);
    if (!bytes.empty() &&
        !input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        std::fprintf(stderr, "ERROR cannot read font: %s\n", path);
        return 1;
    }

    const auto parsed = sfh::parse_font(std::span<const std::byte>{bytes}, {width, height});
    if (!parsed.ok()) {
        std::fprintf(stderr, "ERROR invalid font: parse_error=%u\n",
                     static_cast<unsigned>(parsed.error));
        return 1;
    }
    const auto& header = parsed.font->header();
    std::printf("VALID glyphs=%u ligatures=%u kernings=%u atlas=%ux%u\n",
                static_cast<unsigned>(header.glyph_count),
                static_cast<unsigned>(header.ligature_count),
                static_cast<unsigned>(header.kerning_count),
                static_cast<unsigned>(width), static_cast<unsigned>(height));
    return 0;
}

void print_usage(const char* executable) {
    std::fprintf(stderr,
                 "usage: %s [--filter <nonempty>] | --validate-font <font> <atlas-width> <atlas-height>\n",
                 executable);
}

}

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--validate-font") == 0) {
        if (argc != 5) {
            print_usage(argv[0]);
            return 2;
        }
        const auto result = validate_font(argv[2], argv[3], argv[4]);
        if (result == 2) print_usage(argv[0]);
        return result;
    }
    const char* filter = nullptr;
    if (argc != 1) {
        if (argc != 3 || std::strcmp(argv[1], "--filter") != 0 || argv[2][0] == '\0') {
            print_usage(argv[0]);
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
