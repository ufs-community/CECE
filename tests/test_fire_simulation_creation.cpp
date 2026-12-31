// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>
#include <mpi.h>

#include <string>

#include "cece/cece_fire_runtime.hpp"
#include "cece/cece_sim_c_abi.h"
#include "cece/physics/cece_fire.hpp"
#include "conf/config.hpp"

TEST(FireSimulationCreation, RegistersFireBeforeYamlPhaseOneAndHandlesInvalidConfig) {
    const std::string path = std::string(CECE_SOURCE_DIR) + "/tests/data/fire/nonexistent-config.yaml";
    CeceSimulation* sim = nullptr;
    int rc = 0;
    cece_sim_create_from_yaml(path.c_str(), static_cast<int>(path.size()), MPI_Comm_c2f(MPI_COMM_WORLD), &sim, &rc);

    EXPECT_LT(rc, 0);
    EXPECT_EQ(sim, nullptr);
    EXPECT_NE(cece::CreateFireRuntimeAdapter(cece::FireInputProvider::Prepared), nullptr);

    const auto options = conf::Config::from_string(
        "chemistry_state: bulk\n"
        "target_id: SYNTHETIC\n"
        "target_version: test-v1\n"
        "fire_mapping_file: " +
        std::string(CECE_SOURCE_DIR) + "/tests/data/fire/synthetic_target_profile.yaml\nrequested_species: [CO]\n");
    cece::FireScheme scheme;
    EXPECT_NO_THROW(scheme.Initialize(options.root(), nullptr));
}
