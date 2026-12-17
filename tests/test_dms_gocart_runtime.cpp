/**
 * @file test_dms_gocart_runtime.cpp
 * @brief Runtime acceptance tests for the native Kokkos GOCART2G DMS scheme.
 *
 * Exercises the native DmsGocartScheme end-to-end: physical invariants
 * (land/ice/cold masking, wind dependence, SST cap, non-negativity), molecular
 * weight and map scale handling, and a frozen golden regression generated from
 * the GOCART2G DMSemission loop body.
 */

#include <gtest/gtest.h>
#include <unistd.h>

#include <Kokkos_Core.hpp>
#include <cmath>
#include <conf/config.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "cece/cece_state.hpp"
#include "cece/physics/cece_dms_gocart.hpp"

namespace cece {
namespace {

struct Met {
    double tmpu = 293.15;
    double u10m = 6.0;
    double v10m = 0.0;
    double lwi = 0.0;
    double dmso_conc = 2.5;
};

class DmsGocartRuntimeTest : public ::testing::Test {
   protected:
    double mw_kg_per_mol_ = 0.062;
    double map_scale_ = 1.0;
    std::filesystem::path dir_;

    // ctest runs each discovered case as its own process, in parallel under -j,
    // so the input files live in a directory unique per test and per process.
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = std::filesystem::temp_directory_path() / ("cece_dms_gocart_runtime_" + std::string{info->name()} + '_' + std::to_string(getpid()));
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    // Serializes the current member properties so per-test mutations take effect on reload.
    std::string WriteMechanismFile() const {
        const std::string path = (dir_ / "spc.yaml").string();
        std::ofstream f(path);
        f << "name: TEST_GOCART\nspecies:\n  - name: DMS\n    molecular weight [kg mol-1]: " << mw_kg_per_mol_ << "\n";
        return path;
    }

    std::string WriteMapFile() const {
        const std::string path = (dir_ / "map.yaml").string();
        std::ofstream f(path);
        f << "mechanism: TEST_GOCART\ndatasets:\n  DMS:\n    DMS:\n      DMS: " << map_scale_ << "\n";
        return path;
    }

    conf::Config MakeConfig() const {
        std::ostringstream y;
        y << "mechanism_file: \"" << WriteMechanismFile() << "\"\n"
          << "speciation_file: \"" << WriteMapFile() << "\"\n"
          << "speciation_dataset: \"DMS\"\n";
        return conf::Config::from_string(y.str());
    }

    static DualView3D MakeField(const std::string& name, double value) {
        DualView3D field(name, 1, 1, 1);
        Kokkos::deep_copy(field.view_host(), value);
        field.modify_host();
        field.sync_device();
        return field;
    }

    // Runs one cell; the -1 sentinel checks the scheme assigns (not accumulates) the flux.
    double Run(const Met& met) const {
        CeceImportState import_state;
        import_state.fields["tmpu"] = MakeField("tmpu", met.tmpu);
        import_state.fields["u10m"] = MakeField("u10m", met.u10m);
        import_state.fields["v10m"] = MakeField("v10m", met.v10m);
        import_state.fields["lwi"] = MakeField("lwi", met.lwi);
        import_state.fields["dmso_conc"] = MakeField("dmso_conc", met.dmso_conc);
        CeceExportState export_state;
        export_state.fields["dms_emis"] = MakeField("dms_emis", -1.0);

        DmsGocartScheme scheme;
        conf::Config config = MakeConfig();
        scheme.Initialize(config.root(), nullptr);
        scheme.Run(import_state, export_state);

        auto& out = export_state.fields.at("dms_emis");
        out.sync_host();
        return out.view_host()(0, 0, 0);
    }
};

TEST_F(DmsGocartRuntimeTest, LandAndSeaIceCellsProduceZero) {
    Met land;
    land.lwi = 1.0;
    Met ice;
    ice.lwi = 2.0;
    EXPECT_DOUBLE_EQ(Run(land), 0.0);
    EXPECT_DOUBLE_EQ(Run(ice), 0.0);
}

TEST_F(DmsGocartRuntimeTest, ColdOceanBelowMinus20CProducesZero) {
    Met cold;
    cold.tmpu = 253.0;
    EXPECT_DOUBLE_EQ(Run(cold), 0.0);
}

TEST_F(DmsGocartRuntimeTest, EmissionsAreNonNegativeAndFinite) {
    const double flux = Run(Met{});
    EXPECT_TRUE(std::isfinite(flux));
    EXPECT_GT(flux, 0.0);
}

TEST_F(DmsGocartRuntimeTest, EmissionsIncreaseWithWindSpeed) {
    double previous = 0.0;
    for (double w : {2.0, 6.0, 12.0, 15.0}) {
        Met met;
        met.u10m = w;
        const double flux = Run(met);
        EXPECT_GT(flux, previous) << "w10m=" << w;
        previous = flux;
    }
}

TEST_F(DmsGocartRuntimeTest, TemperatureAbove28CIsCapped) {
    Met at_cap;
    at_cap.tmpu = 273.15 + 28.0;
    Met above_cap;
    above_cap.tmpu = 273.15 + 32.0;
    EXPECT_DOUBLE_EQ(Run(above_cap), Run(at_cap));
}

TEST_F(DmsGocartRuntimeTest, FluxScalesWithMolecularWeightAndMapScale) {
    const double base = Run(Met{});
    mw_kg_per_mol_ = 0.124;
    EXPECT_NEAR(Run(Met{}), 2.0 * base, 1.0e-12 * base);
    mw_kg_per_mol_ = 0.062;
    map_scale_ = 2.5;
    EXPECT_NEAR(Run(Met{}), 2.5 * base, 1.0e-12 * base);
}

TEST_F(DmsGocartRuntimeTest, GoldenRegressionMatchesGocart) {
    // Frozen reference values from the GOCART2G DMSemission loop body compiled in
    // double precision with fMassDMS = 62 g/mol.
    struct Case {
        Met met;
        double expected;
    };
    const Case cases[] = {
        {{293.15, 2.0, 1.0, 0.0, 2.5}, 1.1579287312183452e-13},   // w10m <= 3.6
        {{288.15, 6.0, 0.0, 0.0, 2.5}, 2.2070967838171770e-12},   // 3.6 < w10m <= 13
        {{298.15, 12.0, 9.0, 0.0, 2.5}, 1.4428437782548032e-11},  // w10m > 13
        {{305.15, 6.0, 0.0, 0.0, 2.5}, 2.9047582942180839e-12},   // SST capped at 28 C
        {{255.15, 6.0, 0.0, 0.0, 2.5}, 9.4995120970483423e-13},   // -18 C still emits
        {{283.15, 3.6, 0.0, 0.0, 1.0}, 5.4175233146020882e-14},   // w10m == 3.6 boundary
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(::testing::Message() << "tmpu=" << c.met.tmpu << " u10m=" << c.met.u10m << " v10m=" << c.met.v10m);
        EXPECT_NEAR(Run(c.met), c.expected, 1.0e-12 * c.expected);
    }
}

}  // namespace
}  // namespace cece
