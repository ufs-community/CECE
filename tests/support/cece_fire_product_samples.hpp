// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdlib>
#include <filesystem>
#include <string_view>

namespace cece::test::fire {

inline std::filesystem::path ProductSample(std::string_view name) {
    const char* configured = std::getenv("CECE_FIRE_TEST_DATA");
    const auto root = configured ? std::filesystem::path(configured) : std::filesystem::path(CECE_SOURCE_DIR) / "tests/data/fire/product_samples";
    return root / name;
}

}  // namespace cece::test::fire

#define REQUIRE_FIRE_PRODUCT_SAMPLE(name)                                                                                                   \
    do {                                                                                                                                    \
        const auto sample = cece::test::fire::ProductSample(name);                                                                          \
        if (!std::filesystem::exists(sample)) {                                                                                             \
            if (std::getenv("CECE_FIRE_TEST_DATA")) FAIL() << "Missing configured fire product fixture: " << sample;                       \
            GTEST_SKIP() << "External fire product fixture not staged: " << sample << "; set CECE_FIRE_TEST_DATA";                          \
        }                                                                                                                                   \
    } while (false)
