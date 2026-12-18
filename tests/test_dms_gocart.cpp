/**
 * @file test_dms_gocart.cpp
 * @brief Registration and configuration-contract checks for the native GOCART2G
 *        DMS Kokkos scheme.
 */

#include <gtest/gtest.h>
#include <unistd.h>

#include <Kokkos_Core.hpp>
#include <conf/config.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include "cece/cece_physics_factory.hpp"
#include "cece/cece_state.hpp"
#include "cece/physics/cece_dms_gocart.hpp"

namespace cece {
namespace {

conf::Config MakeConfig(const std::string& mechanism_file, const std::string& speciation_file, const std::string& dataset = "DMS") {
    std::ostringstream y;
    y << "mechanism_file: \"" << mechanism_file << "\"\n"
      << "speciation_file: \"" << speciation_file << "\"\n"
      << "speciation_dataset: \"" << dataset << "\"\n";
    return conf::Config::from_string(y.str());
}

DualView3D MakeField(const std::string& name, int nx, int ny, double value) {
    DualView3D field(name, nx, ny, 1);
    Kokkos::deep_copy(field.view_host(), value);
    field.modify_host();
    field.sync_device();
    return field;
}

void AddOceanImports(CeceImportState& import_state, int nx, int ny) {
    import_state.fields["tmpu"] = MakeField("tmpu", nx, ny, 293.15);
    import_state.fields["u10m"] = MakeField("u10m", nx, ny, 6.0);
    import_state.fields["v10m"] = MakeField("v10m", nx, ny, 0.0);
    import_state.fields["lwi"] = MakeField("lwi", nx, ny, 0.0);
    import_state.fields["dmso_conc"] = MakeField("dmso_conc", nx, ny, 2.5);
}

class DmsGocartSchemeTest : public ::testing::Test {
   protected:
    std::filesystem::path dir_;

    // ctest runs each discovered case as its own process, in parallel under -j,
    // so the input files live in a directory unique per test and per process.
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = std::filesystem::temp_directory_path() / ("cece_dms_gocart_" + std::string{info->name()} + '_' + std::to_string(getpid()));
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    // Writes a temporary MICM mechanism file with a gas species and DMS.
    std::string WriteMechanismFile(const std::string& tag) const {
        const std::string path = (dir_ / ("spc_" + tag + ".yaml")).string();
        std::ofstream f(path);
        f << "name: TEST_GOCART\nspecies:\n"
          << "  - name: ISOP\n    molecular weight [kg mol-1]: 0.06812\n"
          << "  - name: DMS\n    molecular weight [kg mol-1]: 0.062\n";
        return path;
    }

    // Writes a map whose DMS dataset holds the given species entries.
    std::string WriteMapFile(const std::string& tag, const std::string& dms_dataset = "    DMS:\n      DMS: 1.0\n") const {
        const std::string path = (dir_ / ("map_" + tag + ".yaml")).string();
        std::ofstream f(path);
        f << "mechanism: TEST_GOCART\ndatasets:\n  DMS:\n" << dms_dataset;
        return path;
    }
};

TEST_F(DmsGocartSchemeTest, FactoryCreatesScheme) {
    PhysicsSchemeConfig config;
    config.name = "dms_gocart";
    EXPECT_NE(PhysicsFactory::CreateScheme(config), nullptr);
}

TEST_F(DmsGocartSchemeTest, ValidConfigurationInitializes) {
    conf::Config cfg = MakeConfig(WriteMechanismFile("valid"), WriteMapFile("valid"));
    DmsGocartScheme scheme;
    EXPECT_NO_THROW(scheme.Initialize(cfg.root(), nullptr));
}

TEST_F(DmsGocartSchemeTest, SharedGocartSpeciationFilesInitialize) {
    const std::string src_dir = CECE_SOURCE_DIR;
    conf::Config cfg = MakeConfig(src_dir + "/data/speciation/spc_gocart.yaml", src_dir + "/data/speciation/map_gocart.yaml");
    DmsGocartScheme scheme;
    EXPECT_NO_THROW(scheme.Initialize(cfg.root(), nullptr));
}

TEST_F(DmsGocartSchemeTest, MissingMechanismFileFails) {
    conf::Config cfg = MakeConfig("/nonexistent/path/spc.yaml", WriteMapFile("valid"));
    DmsGocartScheme scheme;
    EXPECT_THROW(scheme.Initialize(cfg.root(), nullptr), std::runtime_error);
}

TEST_F(DmsGocartSchemeTest, SpeciesMissingFromMechanismFails) {
    conf::Config cfg = MakeConfig(WriteMechanismFile("valid"), WriteMapFile("missing", "    MSA:\n      MSA: 1.0\n"));
    DmsGocartScheme scheme;
    EXPECT_THROW(scheme.Initialize(cfg.root(), nullptr), std::invalid_argument);
}

TEST_F(DmsGocartSchemeTest, DatasetWithMultipleSpeciesFails) {
    conf::Config cfg = MakeConfig(WriteMechanismFile("valid"), WriteMapFile("multi", "    DMS:\n      DMS: 1.0\n    ISOP:\n      ISOP: 1.0\n"));
    DmsGocartScheme scheme;
    EXPECT_THROW(scheme.Initialize(cfg.root(), nullptr), std::invalid_argument);
}

TEST_F(DmsGocartSchemeTest, MissingImportFieldsLeaveOutputUnchanged) {
    CeceImportState import_state;
    CeceExportState export_state;
    export_state.fields["dms_emis"] = MakeField("dms_emis", 1, 1, -1.0);

    DmsGocartScheme scheme;
    conf::Config cfg = MakeConfig(WriteMechanismFile("valid"), WriteMapFile("valid"));
    scheme.Initialize(cfg.root(), nullptr);
    EXPECT_NO_THROW(scheme.Run(import_state, export_state));

    auto& out = export_state.fields.at("dms_emis");
    out.sync_host();
    EXPECT_DOUBLE_EQ(out.view_host()(0, 0, 0), -1.0);
}

TEST_F(DmsGocartSchemeTest, ProducesPositiveEmissionsOverOcean) {
    CeceImportState import_state;
    CeceExportState export_state;
    AddOceanImports(import_state, 1, 1);
    export_state.fields["dms_emis"] = MakeField("dms_emis", 1, 1, -1.0);

    DmsGocartScheme scheme;
    conf::Config cfg = MakeConfig(WriteMechanismFile("valid"), WriteMapFile("valid"));
    scheme.Initialize(cfg.root(), nullptr);
    scheme.Run(import_state, export_state);

    auto& out = export_state.fields.at("dms_emis");
    out.sync_host();
    EXPECT_GT(out.view_host()(0, 0, 0), 0.0);
}

TEST_F(DmsGocartSchemeTest, MismatchedImportExtentsThrowsInvalidArgument) {
    CeceImportState import_state;
    CeceExportState export_state;
    AddOceanImports(import_state, 1, 1);
    // u10m sized (2, 1, 1) mismatches dms_emis (1, 1, 1); the scheme must reject
    // it rather than index out of bounds on the device.
    import_state.fields["u10m"] = MakeField("u10m", 2, 1, 5.0);
    export_state.fields["dms_emis"] = MakeField("dms_emis", 1, 1, 0.0);

    DmsGocartScheme scheme;
    conf::Config cfg = MakeConfig(WriteMechanismFile("valid"), WriteMapFile("valid"));
    scheme.Initialize(cfg.root(), nullptr);
    EXPECT_THROW(scheme.Run(import_state, export_state), std::invalid_argument);
}

}  // namespace
}  // namespace cece
