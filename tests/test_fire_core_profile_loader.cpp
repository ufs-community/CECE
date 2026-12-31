// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include "cece/cece_fire_runtime.hpp"
#include "conf/config.hpp"

TEST(test_fire_core_profile_loader, CoreRequiresAndUsesHostSuppliedLoader) {
    const auto config = conf::Config::from_string(
        "target_id: host-target\n"
        "target_version: v1\n"
        "fire_mapping_file: host-profile\n"
        "requested_species: [CO]\n");
    cece::FireScheme scheme;
    EXPECT_THROW(scheme.Initialize(config.root(), nullptr), std::runtime_error);
    EXPECT_THROW(cece::RegisterFireTargetProfileLoader({}), std::invalid_argument);

    bool called = false;
    cece::RegisterFireTargetProfileLoader([&](const std::string& path, const std::string& target, const std::string& version) {
        EXPECT_EQ(path, "host-profile");
        EXPECT_EQ(target, "host-target");
        EXPECT_EQ(version, "v1");
        called = true;
        cece::FireTargetProfile profile{};
        profile.target_id = target;
        profile.target_version = version;
        return profile;
    });
    EXPECT_NO_THROW(scheme.Initialize(config.root(), nullptr));
    EXPECT_TRUE(called);
}
