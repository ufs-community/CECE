/**
 * @file test_hemco_megan_runtime.cpp
 * @brief Source-conformance and evolving-history tests for HEMCO 3.12.1 MEGAN isoprene.
 *
 * The implementation and oracle are separate-language transcriptions of the
 * pinned HEMCO source identified in tests/data/hemco_megan/README.md. These are
 * scalar/source-conformance tests, not evidence from an executed HEMCO run.
 */

#include <gtest/gtest.h>

#include <Kokkos_Core.hpp>
#include <algorithm>
#include <cmath>
#include <conf/config.hpp>
#include <conf/error.hpp>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "cece/cece_local_time.hpp"
#include "cece/physics/cece_megan.hpp"

namespace fs = std::filesystem;

namespace cece::hemco_megan::v3_12_1 {

namespace {

constexpr double kTol = 1.0e-12;

double SourceNormalizationFactor() {
    const double phi = 0.6;
    const double bbb = 1.0 + 0.0005 * (400.0 - 400.0);
    const double aaa = 2.46 * bbb * phi - 0.9 * phi * phi;
    const double gamma_par = 0.866 * aaa;
    const double gamma_lai = 0.49 * 5.0 / std::sqrt(1.0 + 0.2 * 5.0 * 5.0);
    const double gamma_age = 0.1 * 0.6 + 0.8 * 1.0 + 0.1 * 0.9;
    const double e_opt = 2.0 * std::exp(0.08 * (297.0 - 297.0));
    const double t_opt = 313.0 + 0.6 * (297.0 - 297.0);
    const double x = (1.0 / t_opt - 1.0 / 303.0) / 8.3144598e-3;
    const double gamma_t_ld = e_opt * 200.0 * std::exp(95.0 * x) / (200.0 - 95.0 * (1.0 - std::exp(200.0 * x)));
    return 1.0 / (gamma_age * gamma_lai * gamma_par * gamma_t_ld);
}

struct OracleRow {
    std::string case_id;
    double T_K;
    double lai;
    double lai_prev;
    double pardr_Wm2;
    double pardf_Wm2;
    double suncos;
    double gwetroot;
    double co2_ppm;
    double expected;
};

std::vector<OracleRow> LoadOracle(const fs::path& path) {
    std::vector<OracleRow> rows;
    std::ifstream stream(path);
    if (!stream.is_open()) return rows;

    std::string line;
    std::getline(stream, line);
    while (std::getline(stream, line)) {
        if (line.empty()) continue;
        std::istringstream values(line);
        OracleRow row{};
        char comma;
        std::getline(values, row.case_id, ',');
        if (!(values >> row.T_K >> comma >> row.lai >> comma >> row.lai_prev >> comma >> row.pardr_Wm2 >> comma >> row.pardf_Wm2 >> comma >>
              row.suncos >> comma >> row.gwetroot >> comma >> row.co2_ppm >> comma >> row.expected)) {
            continue;
        }
        rows.push_back(row);
    }
    return rows;
}

std::vector<OracleRow> gOracleRows;

struct OracleLoader {
    OracleLoader() {
        const fs::path path = fs::path(CECE_SOURCE_DIR) / "tests/data/hemco_megan/hemco_3_12_1_megan_reference.csv";
        gOracleRows = LoadOracle(path);
    }
} gLoader;

}  // namespace

TEST(HEMCO3121MeganConstants, SourcePinnedIsopreneValues) {
    EXPECT_DOUBLE_EQ(kLdf, 1.0);
    EXPECT_DOUBLE_EQ(kBeta, 0.13);
    EXPECT_DOUBLE_EQ(kCT1, 95.0);
    EXPECT_DOUBLE_EQ(kCEO, 2.0);
    EXPECT_DOUBLE_EQ(kANew, 0.05);
    EXPECT_DOUBLE_EQ(kAGro, 0.60);
    EXPECT_DOUBLE_EQ(kAMat, 1.00);
    EXPECT_DOUBLE_EQ(kAOld, 0.90);
}

TEST(HEMCO3121MeganConstants, SourceComputedNormalization) {
    EXPECT_NEAR(kNormFac, SourceNormalizationFactor(), 2.0e-16);
    EXPECT_NE(kNormFac, 1.0 / 1.0101081) << "1.0101081 is a rounded source comment, not executable arithmetic";
}

TEST(HEMCO3121MeganConstants, PtoaAndParUnitContract) {
    EXPECT_DOUBLE_EQ(kPtoaC1, 3000.0);
    EXPECT_DOUBLE_EQ(kPtoaC2, 99.0);
    EXPECT_DOUBLE_EQ(kPtoaDoyOffset, 10.0);
    EXPECT_DOUBLE_EQ(kWm2ToUmol, 4.766);
    EXPECT_DOUBLE_EQ(kParDirectHistoryWm2, 30.0);
    EXPECT_DOUBLE_EQ(kParDiffuseHistoryWm2, 48.0);
}

TEST(HEMCO3121MeganConstants, ColdStartHistoryAndLaiInterval) {
    EXPECT_DOUBLE_EQ(kTemperatureHistoryK, static_cast<double>(288.15F));
    EXPECT_DOUBLE_EQ(kDaysBetweenLai, 1.0);
    EXPECT_EQ(kReferenceDoy, 171);
}

TEST(HEMCO3121MeganGamma, CO2SwitchIsExplicit) {
    MeganInputs enabled;
    enabled.T_K = 303.0;
    enabled.lai = 4.0;
    enabled.lai_prev = 4.0;
    enabled.pardr_Wm2 = 200.0;
    enabled.pardf_Wm2 = 100.0;
    enabled.suncos = 0.7;
    enabled.co2_ppm = 390.0;
    enabled.apply_co2_inhibition = true;

    MeganInputs disabled = enabled;
    disabled.apply_co2_inhibition = false;

    const double with_inhibition = IsopreneEmissionFactor(enabled);
    const double without_inhibition = IsopreneEmissionFactor(disabled);
    EXPECT_GT(without_inhibition, with_inhibition);
    EXPECT_NEAR(with_inhibition / without_inhibition, GammaCO2(390.0), kTol);
}

TEST(HEMCO3121MeganGamma, CO2InhibitionDecreasesWithConcentration) {
    EXPECT_GT(GammaCO2(280.0), GammaCO2(390.0));
    EXPECT_GT(GammaCO2(390.0), GammaCO2(560.0));
}

TEST(HEMCO3121MeganGamma, TemperatureHistoryControlsLightDependentResponse) {
    EXPECT_NEAR(GammaTLD(313.0, 297.0), kCEO, kTol);
    EXPECT_NE(GammaTLD(303.0, 288.15), GammaTLD(303.0, 297.0));
}

TEST(HEMCO3121MeganGamma, ParHistoryUsesSeparateWattPerSquareMetreFields) {
    const double implicit_cold_start = GammaPAR(200.0, 100.0, 0.7);
    const double explicit_cold_start = GammaPAR(200.0, 100.0, 0.7, 30.0, 48.0, 171);
    EXPECT_DOUBLE_EQ(implicit_cold_start, explicit_cold_start);

    const double cold_start_bbb = 1.0 + 0.0005 * ((30.0 + 48.0) * 4.766 - 400.0);
    EXPECT_NEAR(cold_start_bbb, 0.985874, 1.0e-12);
    EXPECT_NE(implicit_cold_start, GammaPAR(200.0, 100.0, 0.7, 200.0, 200.0, 171));
}

TEST(HEMCO3121MeganGamma, ParNightAndLowSunGuard) {
    EXPECT_EQ(GammaPAR(200.0, 100.0, 0.0), 0.0);
    EXPECT_EQ(GammaPAR(200.0, 100.0, -0.5), 0.0);
    EXPECT_EQ(GammaPAR(200.0, 100.0, 1.01), 0.0);
    EXPECT_EQ(GammaPAR(200.0, 100.0, std::numeric_limits<double>::quiet_NaN()), 0.0);

    const double sin_half_degree = std::sin(0.5 * std::numbers::pi / 180.0);
    const double ptoa = kPtoaC1 + kPtoaC2 * std::cos(2.0 * std::numbers::pi * (171.0 - kPtoaDoyOffset) / 365.0);
    const double high_history_bbb = 1.0 + 0.0005 * ((1000.0 + 1000.0) * kWm2ToUmol - 400.0);
    const double optimum_phi = kGpC3 * high_history_bbb / (2.0 * kGpC4);
    const double instantaneous_wm2 = optimum_phi * sin_half_degree * ptoa / kWm2ToUmol;
    EXPECT_EQ(GammaPAR(instantaneous_wm2, 0.0, sin_half_degree, 1000.0, 1000.0, 171), 0.0);
}

TEST(HEMCO3121MeganGamma, LeafAndNightGates) {
    EXPECT_EQ(GammaLAI(0.0), 0.0);
    EXPECT_EQ(GammaLAI(-1.0), 0.0);

    MeganInputs no_leaf;
    no_leaf.lai = 0.0;
    EXPECT_EQ(IsopreneEmissionFactor(no_leaf), 0.0);

    MeganInputs night;
    night.T_K = 303.0;
    night.lai = 4.0;
    night.lai_prev = 4.0;
    night.suncos = -0.1;
    EXPECT_EQ(IsopreneEmissionFactor(night), 0.0) << "ISOP is fully light-dependent in HEMCO 3.12.1";
}

TEST(HEMCO3121MeganGamma, LeafAgeUsesHistoryTemperatureAndDailyLaiInterval) {
    const double steady = 0.1 * kAGro + 0.8 * kAMat + 0.1 * kAOld;
    EXPECT_NEAR(GammaAge(4.0, 4.0, kTemperatureHistoryK), steady, kTol);
    EXPECT_NE(GammaAge(5.0, 3.0, 288.15, 1.0), GammaAge(5.0, 3.0, 288.15, 30.0));
    EXPECT_GE(GammaAge(3.0, 5.0, 288.15), 0.0);
}

TEST(HEMCO3121MeganCompounds, ParametersMatchHemcoGetMeganParams) {
    struct Expected {
        Compound compound;
        double beta, ldf, ct1, ceo, a_new, a_gro, a_mat, a_old;
    };
    // Literals from HEMCO 3.12.1 GET_MEGAN_PARAMS (Guenther et al. 2012, Table 4).
    const Expected expected[] = {
        {Compound::ISOP, 0.13, 1.0, 95.0, 2.0, 0.05, 0.6, 1.0, 0.9},  {Compound::APIN, 0.10, 0.6, 80.0, 1.83, 2.0, 1.8, 1.0, 1.05},
        {Compound::BPIN, 0.10, 0.2, 80.0, 1.83, 2.0, 1.8, 1.0, 1.05}, {Compound::SABI, 0.10, 0.6, 80.0, 1.83, 2.0, 1.8, 1.0, 1.05},
        {Compound::CARE, 0.10, 0.2, 80.0, 1.83, 2.0, 1.8, 1.0, 1.05}, {Compound::LIMO, 0.10, 0.2, 80.0, 1.83, 2.0, 1.8, 1.0, 1.05},
        {Compound::MYRC, 0.10, 0.6, 80.0, 1.83, 2.0, 1.8, 1.0, 1.05}, {Compound::OCIM, 0.10, 0.8, 80.0, 1.83, 2.0, 1.8, 1.0, 1.05},
        {Compound::OMON, 0.10, 0.4, 80.0, 1.83, 2.0, 1.8, 1.0, 1.05},
    };
    for (const auto& e : expected) {
        SCOPED_TRACE(kCompoundNames[static_cast<int>(e.compound)]);
        const CompoundParams& p = kCompoundParams[static_cast<int>(e.compound)];
        EXPECT_DOUBLE_EQ(p.beta, e.beta);
        EXPECT_DOUBLE_EQ(p.ldf, e.ldf);
        EXPECT_DOUBLE_EQ(p.ct1, e.ct1);
        EXPECT_DOUBLE_EQ(p.ceo, e.ceo);
        EXPECT_DOUBLE_EQ(p.a_new, e.a_new);
        EXPECT_DOUBLE_EQ(p.a_gro, e.a_gro);
        EXPECT_DOUBLE_EQ(p.a_mat, e.a_mat);
        EXPECT_DOUBLE_EQ(p.a_old, e.a_old);
    }
    MeganInputs in;
    in.lai = 3.0;
    in.lai_prev = 2.5;
    in.pardr_Wm2 = 200.0;
    in.pardf_Wm2 = 60.0;
    in.suncos = 0.7;
    in.T_K = 305.0;
    EXPECT_DOUBLE_EQ(IsopreneEmissionFactor(in), CompoundEmissionFactor(in, kCompoundParams[0])) << "isoprene must keep its exact arithmetic";
}

TEST(HEMCO3121MeganCompounds, NightFactorIsTheLightIndependentTermOnly) {
    // With the sun down gamma_PAR is zero, leaving norm * gamma_age * gamma_LAI * (1 - LDF) * gamma_T_LI,
    // which is evaluated here without the light-dependent helpers.
    MeganInputs in;
    in.lai = 3.0;
    in.lai_prev = 3.0;  // steady state: 0.1 growing, 0.8 mature, 0.1 old
    in.suncos = 0.0;
    in.T_K = 299.0;
    in.apply_co2_inhibition = false;
    const double gamma_lai = 0.49 * in.lai / std::sqrt(1.0 + 0.2 * in.lai * in.lai);
    const double gamma_t_li = std::exp(0.10 * (in.T_K - 303.0));
    const double gamma_age = 0.1 * 1.8 + 0.8 * 1.0 + 0.1 * 1.05;
    const double expected = kNormFac * gamma_age * gamma_lai * (1.0 - 0.2) * gamma_t_li;  // limonene: LDF 0.2
    EXPECT_NEAR(CompoundEmissionFactor(in, kCompoundParams[static_cast<int>(Compound::LIMO)]), expected, expected * 1.0e-12);
    EXPECT_DOUBLE_EQ(CompoundEmissionFactor(in, kIsopParams), 0.0) << "isoprene is fully light dependent";
}

class HEMCO3121MeganRuntime : public ::testing::Test {
   protected:
    struct CellInputs {
        double temperature_k = 307.0;
        double lai = 4.123456789;
        double lai_prev = 2.234567891;
        double par_direct_wm2 = 240.0;
        double par_diffuse_wm2 = 65.0;
        double solar_cosine = 0.78;
    };

    struct OneCellStates {
        CeceImportState import_state;
        CeceExportState export_state;
    };

    static constexpr double kRuntimeAef = 2.5e-9;
    static constexpr double kRuntimeCO2Ppm = 415.0;
    static constexpr double kRuntimeParDirectHistoryWm2 = 31.234567891;
    static constexpr double kRuntimeParDiffuseHistoryWm2 = 47.543210987;
    static constexpr double kRuntimeTemperatureHistoryK = 295.123456789;
    static constexpr int kRuntimeDoy = 200;

    static const std::string& OutputFieldName() {
        static const std::string name = "runtime_isoprene";
        return name;
    }

    static DualView3D MakeField(const std::string& name, double value, int nx = 1, int ny = 1, int nz = 1) {
        DualView3D field(name, nx, ny, nz);
        Kokkos::deep_copy(field.view_host(), value);
        field.modify_host();
        field.sync_device();
        return field;
    }

    static SchemeGridCoordinateView MakeCoordinate(double value) {
        Kokkos::View<double**, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace> coordinate("runtime_coordinate", 1, 1);
        auto host = Kokkos::create_mirror_view(coordinate);
        host(0, 0) = value;
        Kokkos::deep_copy(coordinate, host);
        return coordinate;
    }

    static OneCellStates MakeStates(const CellInputs& input, bool include_previous_lai = true) {
        OneCellStates states;
        states.import_state.fields["temperature"] = MakeField("runtime_temperature", input.temperature_k);
        states.import_state.fields["leaf_area_index"] = MakeField("runtime_lai", input.lai);
        states.import_state.fields["par_direct"] = MakeField("runtime_par_direct", input.par_direct_wm2);
        states.import_state.fields["par_diffuse"] = MakeField("runtime_par_diffuse", input.par_diffuse_wm2);
        states.import_state.fields["solar_cosine"] = MakeField("runtime_solar_cosine", input.solar_cosine);
        if (include_previous_lai) {
            states.import_state.fields["leaf_area_index_prev"] = MakeField("runtime_lai_prev", input.lai_prev);
        }
        states.export_state.fields[OutputFieldName()] = MakeField("runtime_isoprene_output", 0.0);
        return states;
    }

    static std::string RuntimeConfig(bool apply_co2_inhibition = true) {
        return std::string("megan_method: hemco_3_12_1\n") +
               "history_mode: fixed\n"
               "hemco_solar_angle_mode: supplied\n"
               "hemco_normalize_lai: false\n"
               "aef: 2.5e-9\n"
               "export_field_name: runtime_isoprene\n"
               "hemco_co2_ppm: 415.0\n"
               "hemco_co2_inhibition: " +
               (apply_co2_inhibition ? "true\n" : "false\n") +
               "hemco_par_direct_history_wm2: 31.234567891\n"
               "hemco_par_diffuse_history_wm2: 47.543210987\n"
               "hemco_temperature_history_k: 295.123456789\n"
               "hemco_day_of_year: 200\n";
    }

    static std::string ReplaceSetting(std::string yaml, const std::string& current, const std::string& replacement) {
        const std::size_t position = yaml.find(current);
        if (position == std::string::npos) {
            throw std::runtime_error("test configuration setting not found: " + current);
        }
        yaml.replace(position, current.size(), replacement);
        return yaml;
    }

    static MeganInputs ScalarInputs(const CellInputs& input, bool apply_co2_inhibition = true) {
        MeganInputs scalar;
        scalar.T_K = input.temperature_k;
        scalar.lai = input.lai;
        scalar.lai_prev = input.lai_prev;
        scalar.pardr_Wm2 = input.par_direct_wm2;
        scalar.pardf_Wm2 = input.par_diffuse_wm2;
        scalar.suncos = input.solar_cosine;
        scalar.co2_ppm = kRuntimeCO2Ppm;
        scalar.apply_co2_inhibition = apply_co2_inhibition;
        scalar.pardr_history_Wm2 = kRuntimeParDirectHistoryWm2;
        scalar.pardf_history_Wm2 = kRuntimeParDiffuseHistoryWm2;
        scalar.temperature_history_K = kRuntimeTemperatureHistoryK;
        scalar.days_between_lai = kDaysBetweenLai;
        scalar.doy = kRuntimeDoy;
        return scalar;
    }

    static double ReadOutput(OneCellStates& states) {
        auto& output = states.export_state.fields.at(OutputFieldName());
        output.sync_host();
        return output.view_host()(0, 0, 0);
    }

    static void ExpectScalarMatch(double runtime_value, double scalar_value) {
        EXPECT_NEAR(runtime_value, scalar_value, std::max(std::abs(scalar_value) * kTol, 1.0e-30));
    }
};

TEST_F(HEMCO3121MeganRuntime, KokkosRunUsesExactEffectivePreviousLai) {
    const CellInputs input;
    auto states = MakeStates(input);
    auto config = conf::Config::from_string(RuntimeConfig());

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    scheme.Run(states.import_state, states.export_state);

    const double expected = kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(input));
    ExpectScalarMatch(ReadOutput(states), expected);

    const double projected_previous_lai = static_cast<double>(static_cast<float>(input.lai_prev));
    EXPECT_NE(input.lai_prev, projected_previous_lai);
    MeganInputs projected = ScalarInputs(input);
    projected.lai_prev = projected_previous_lai;
    const double projected_expected = kRuntimeAef * IsopreneEmissionFactor(projected);
    EXPECT_NE(expected, projected_expected);
}

TEST_F(HEMCO3121MeganRuntime, EachRunOverwritesOutputAndZeroLaiClearsStaleFlux) {
    const CellInputs input;
    auto states = MakeStates(input);
    auto& output = states.export_state.fields.at(OutputFieldName());
    Kokkos::deep_copy(output.view_host(), 123.0);
    output.modify_host();
    output.sync_device();
    auto config = conf::Config::from_string(RuntimeConfig());

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    scheme.Run(states.import_state, states.export_state);

    const double expected = kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(input));
    ExpectScalarMatch(ReadOutput(states), expected);

    scheme.Run(states.import_state, states.export_state);
    ExpectScalarMatch(ReadOutput(states), expected);

    auto& lai = states.import_state.fields.at("leaf_area_index");
    Kokkos::deep_copy(lai.view_host(), 0.0);
    lai.modify_host();
    lai.sync_device();
    scheme.Run(states.import_state, states.export_state);
    EXPECT_DOUBLE_EQ(ReadOutput(states), 0.0);
}

TEST_F(HEMCO3121MeganRuntime, MissingPreviousLaiFailsClosed) {
    const CellInputs input;
    auto states = MakeStates(input, false);
    auto config = conf::Config::from_string(RuntimeConfig());

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    EXPECT_THROW(scheme.Run(states.import_state, states.export_state), std::runtime_error);
}

TEST_F(HEMCO3121MeganRuntime, ConfiguredHistoriesRetainDoublePrecision) {
    const CellInputs input;
    auto states = MakeStates(input);
    auto config = conf::Config::from_string(RuntimeConfig());

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    scheme.Run(states.import_state, states.export_state);

    const double runtime_value = ReadOutput(states);
    const double expected = kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(input));
    ExpectScalarMatch(runtime_value, expected);

    MeganInputs projected = ScalarInputs(input);
    projected.pardr_history_Wm2 = static_cast<double>(static_cast<float>(kRuntimeParDirectHistoryWm2));
    projected.pardf_history_Wm2 = static_cast<double>(static_cast<float>(kRuntimeParDiffuseHistoryWm2));
    projected.temperature_history_K = static_cast<double>(static_cast<float>(kRuntimeTemperatureHistoryK));
    const double projected_expected = kRuntimeAef * IsopreneEmissionFactor(projected);
    EXPECT_NE(expected, projected_expected);
}

TEST_F(HEMCO3121MeganRuntime, EvolvingHistoryColdStartsAndUpdatesAfterEmission) {
    CellInputs input;
    input.temperature_k = 310.0;
    input.lai_prev = input.lai;
    const double initial_lai = input.lai;
    auto states = MakeStates(input, false);
    std::string evolving_config = ReplaceSetting(RuntimeConfig(), "history_mode: fixed", "history_mode: evolving");
    evolving_config = ReplaceSetting(evolving_config, "hemco_day_of_year: 200\n", "");
    auto config = conf::Config::from_string(evolving_config);

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    SchemeRunContext context;
    context.dt_seconds = 3600;
    context.elapsed_seconds = 3600;
    context.day_of_year = kRuntimeDoy + 1;
    scheme.Run(states.import_state, states.export_state, context);

    MeganInputs cold_start = ScalarInputs(input);
    cold_start.lai_prev = input.lai;
    cold_start.temperature_history_K = kRuntimeTemperatureHistoryK;
    cold_start.pardr_history_Wm2 = kRuntimeParDirectHistoryWm2;
    cold_start.pardf_history_Wm2 = kRuntimeParDiffuseHistoryWm2;
    cold_start.doy = context.day_of_year;
    const double first_expected = kRuntimeAef * IsopreneEmissionFactor(cold_start);
    SCOPED_TRACE("cold-start emission");
    ExpectScalarMatch(ReadOutput(states), first_expected);

    input.lai = 5.0;
    auto& lai_field = states.import_state.fields.at("leaf_area_index");
    Kokkos::deep_copy(lai_field.view_host(), input.lai);
    lai_field.modify_host();
    lai_field.sync_device();
    context.elapsed_seconds = 7200;
    scheme.Run(states.import_state, states.export_state, context);

    const double day_fraction = 3600.0 / (5.0 * 24.0 * 3600.0);
    MeganInputs updated = cold_start;
    updated.temperature_history_K = (1.0 - day_fraction) * kRuntimeTemperatureHistoryK + day_fraction * input.temperature_k;
    updated.pardr_history_Wm2 = (1.0 - day_fraction) * kRuntimeParDirectHistoryWm2 + day_fraction * input.par_direct_wm2;
    updated.pardf_history_Wm2 = (1.0 - day_fraction) * kRuntimeParDiffuseHistoryWm2 + day_fraction * input.par_diffuse_wm2;
    updated.lai = input.lai;
    updated.lai_prev = initial_lai;
    const double second_expected = kRuntimeAef * IsopreneEmissionFactor(updated);
    SCOPED_TRACE("updated-history emission");
    ExpectScalarMatch(ReadOutput(states), second_expected);
    EXPECT_NE(first_expected, second_expected);

    const double short_fraction = 3600.0 / (12.0 * 3600.0);
    updated.temperature_history_K = (1.0 - day_fraction) * updated.temperature_history_K + day_fraction * input.temperature_k;
    updated.pardr_history_Wm2 = (1.0 - day_fraction) * updated.pardr_history_Wm2 + day_fraction * input.par_direct_wm2;
    updated.pardf_history_Wm2 = (1.0 - day_fraction) * updated.pardf_history_Wm2 + day_fraction * input.par_diffuse_wm2;
    updated.lai_prev = (1.0 - short_fraction) * initial_lai + short_fraction * input.lai;
    context.elapsed_seconds = 10800;
    scheme.Run(states.import_state, states.export_state, context);
    const double third_expected = kRuntimeAef * IsopreneEmissionFactor(updated);
    SCOPED_TRACE("updated-LAI-history emission");
    ExpectScalarMatch(ReadOutput(states), third_expected);
}

TEST_F(HEMCO3121MeganRuntime, EvolvingHistoryRequiresSchedulerClock) {
    auto states = MakeStates(CellInputs{}, false);
    auto config = conf::Config::from_string(ReplaceSetting(RuntimeConfig(), "history_mode: fixed", "history_mode: evolving"));

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    EXPECT_THROW(scheme.Run(states.import_state, states.export_state), std::runtime_error) << "no run context";

    SchemeRunContext context;
    context.dt_seconds = 3600;
    EXPECT_THROW(scheme.Run(states.import_state, states.export_state, context), std::runtime_error) << "missing day of year";

    context.day_of_year = kRuntimeDoy;
    context.dt_seconds = 0;
    EXPECT_THROW(scheme.Run(states.import_state, states.export_state, context), std::runtime_error) << "missing dt";
}

TEST_F(HEMCO3121MeganRuntime, EvolvingHistoryClampsLongStepsInsteadOfFailing) {
    CellInputs input;
    auto states = MakeStates(input, false);
    auto config = conf::Config::from_string(ReplaceSetting(RuntimeConfig(), "history_mode: fixed", "history_mode: evolving"));
    const auto set_lai = [&states](double value) {
        auto& field = states.import_state.fields.at("leaf_area_index");
        Kokkos::deep_copy(field.view_host(), value);
        field.modify_host();
        field.sync_device();
    };

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    SchemeRunContext context;
    context.day_of_year = kRuntimeDoy;

    context.dt_seconds = 3600;
    scheme.Run(states.import_state, states.export_state, context);

    constexpr double kLaiB = 5.0;
    set_lai(kLaiB);
    context.dt_seconds = 86400;  // twice the 12-hour e-folding time
    EXPECT_NO_THROW(scheme.Run(states.import_state, states.export_state, context));

    input.lai = 3.0;
    set_lai(input.lai);
    context.dt_seconds = 3600;
    scheme.Run(states.import_state, states.export_state, context);

    // The 86400 s update clamps its weight at 1, so the 12-hour LAI history is exactly the previous
    // sample; the 5-day histories use the unclamped 0.2 weight.
    const auto roll = [](double initial, double sample) {
        const double first = 3600.0 / (5.0 * 86400.0);
        const double second = 86400.0 / (5.0 * 86400.0);
        const double after_first = (1.0 - first) * initial + first * sample;
        return (1.0 - second) * after_first + second * sample;
    };
    MeganInputs expected = ScalarInputs(input);
    expected.lai_prev = kLaiB;
    expected.temperature_history_K = roll(kRuntimeTemperatureHistoryK, input.temperature_k);
    expected.pardr_history_Wm2 = roll(kRuntimeParDirectHistoryWm2, input.par_direct_wm2);
    expected.pardf_history_Wm2 = roll(kRuntimeParDiffuseHistoryWm2, input.par_diffuse_wm2);
    ExpectScalarMatch(ReadOutput(states), kRuntimeAef * IsopreneEmissionFactor(expected));
}

TEST_F(HEMCO3121MeganRuntime, CO2ToggleReachesKokkosKernel) {
    const CellInputs input;
    auto inhibited_states = MakeStates(input);
    auto uninhibited_states = MakeStates(input);
    auto inhibited_config = conf::Config::from_string(RuntimeConfig(true));
    auto uninhibited_config = conf::Config::from_string(RuntimeConfig(false));

    MeganScheme inhibited_scheme;
    inhibited_scheme.Initialize(inhibited_config.root(), nullptr);
    inhibited_scheme.Run(inhibited_states.import_state, inhibited_states.export_state);

    MeganScheme uninhibited_scheme;
    uninhibited_scheme.Initialize(uninhibited_config.root(), nullptr);
    uninhibited_scheme.Run(uninhibited_states.import_state, uninhibited_states.export_state);

    const double inhibited_expected = kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(input, true));
    const double uninhibited_expected = kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(input, false));
    const double inhibited_runtime = ReadOutput(inhibited_states);
    const double uninhibited_runtime = ReadOutput(uninhibited_states);
    ExpectScalarMatch(inhibited_runtime, inhibited_expected);
    ExpectScalarMatch(uninhibited_runtime, uninhibited_expected);
    EXPECT_GT(uninhibited_runtime, inhibited_runtime);
}

TEST_F(HEMCO3121MeganRuntime, RejectsInvalidConfiguration) {
    const std::vector<std::pair<std::string, std::string>> invalid_configs = {
        {"unknown method", "megan_method: unknown\n"},
        {"unknown history mode", ReplaceSetting(RuntimeConfig(), "history_mode: fixed", "history_mode: unsupported")},
        {"CO2 below supported range", ReplaceSetting(RuntimeConfig(), "hemco_co2_ppm: 415.0", "hemco_co2_ppm: 149.0")},
        {"negative direct PAR history",
         ReplaceSetting(RuntimeConfig(), "hemco_par_direct_history_wm2: 31.234567891", "hemco_par_direct_history_wm2: -1.0")},
        {"negative diffuse PAR history",
         ReplaceSetting(RuntimeConfig(), "hemco_par_diffuse_history_wm2: 47.543210987", "hemco_par_diffuse_history_wm2: -1.0")},
        {"nonpositive temperature history",
         ReplaceSetting(RuntimeConfig(), "hemco_temperature_history_k: 295.123456789", "hemco_temperature_history_k: 0.0")},
        {"invalid day of year", ReplaceSetting(RuntimeConfig(), "hemco_day_of_year: 200", "hemco_day_of_year: 367")},
        {"negative AEF", ReplaceSetting(RuntimeConfig(), "aef: 2.5e-9", "aef: -1.0")},
        {"non-isoprene species", RuntimeConfig() + "species_name: monoterpene\n"},
    };

    for (const auto& [description, yaml] : invalid_configs) {
        SCOPED_TRACE(description);
        auto config = conf::Config::from_string(yaml);
        MeganScheme scheme;
        EXPECT_THROW(scheme.Initialize(config.root(), nullptr), std::invalid_argument);
    }
}

TEST_F(HEMCO3121MeganRuntime, ExplicitNumericAndBooleanSettingsRejectMalformedValues) {
    const std::vector<std::pair<std::string, std::string>> settings = {
        {"aef", "2.5e-9"},
        {"hemco_day_of_year", "200"},
        {"hemco_co2_inhibition", "true"},
        {"hemco_normalize_lai", "false"},
        {"hemco_co2_ppm", "415.0"},
        {"hemco_par_direct_history_wm2", "31.234567891"},
        {"hemco_par_diffuse_history_wm2", "47.543210987"},
        {"hemco_temperature_history_k", "295.123456789"},
    };
    for (const auto& [key, valid_value] : settings) {
        for (const std::string malformed_value : {"not-a-value", "null", "{value: 1}", "[1, 2]"}) {
            SCOPED_TRACE(key + ": " + malformed_value);
            const std::string yaml = ReplaceSetting(RuntimeConfig(), key + ": " + valid_value, key + ": " + malformed_value);
            auto config = conf::Config::from_string(yaml);
            MeganScheme scheme;
            EXPECT_THROW(scheme.Initialize(config.root(), nullptr), conf::Conf_Error);
        }
    }
}

TEST_F(HEMCO3121MeganRuntime, ExplicitStringSettingsRejectNonscalarValues) {
    const std::vector<std::pair<std::string, std::string>> settings = {
        {"megan_method", "hemco_3_12_1"},
        {"species_name", "isoprene"},
        {"export_field_name", "runtime_isoprene"},
    };
    for (const auto& [key, valid_value] : settings) {
        for (const std::string malformed_value : {"null", "{value: isoprene}", "[isoprene]"}) {
            SCOPED_TRACE(key + ": " + malformed_value);
            const std::string yaml =
                ReplaceSetting(RuntimeConfig() + "species_name: isoprene\n", key + ": " + valid_value, key + ": " + malformed_value);
            auto config = conf::Config::from_string(yaml);
            MeganScheme scheme;
            EXPECT_THROW(scheme.Initialize(config.root(), nullptr), conf::Conf_Error);
        }
    }
}

TEST_F(HEMCO3121MeganRuntime, DayAndSwitchRequireTheirDeclaredTypes) {
    const std::vector<std::pair<std::string, std::string>> invalid_configs = {
        {"fractional day", ReplaceSetting(RuntimeConfig(), "hemco_day_of_year: 200", "hemco_day_of_year: 200.5")},
        {"numeric switch", ReplaceSetting(RuntimeConfig(), "hemco_co2_inhibition: true", "hemco_co2_inhibition: 1")},
    };
    for (const auto& [description, yaml] : invalid_configs) {
        SCOPED_TRACE(description);
        auto config = conf::Config::from_string(yaml);
        MeganScheme scheme;
        EXPECT_THROW(scheme.Initialize(config.root(), nullptr), conf::Conf_Error);
    }
}

TEST_F(HEMCO3121MeganRuntime, SelectedAliasesAndPrimariesRejectMalformedValues) {
    const std::vector<std::pair<std::string, std::string>> aliases = {{"aef", "aef_isop"}, {"hemco_co2_ppm", "co2_concentration"}};
    for (const auto& [primary, alias] : aliases) {
        const std::string valid_value = primary == "aef" ? "2.5e-9" : "415.0";
        for (const std::string malformed_value : {"not-a-value", "null", "{value: 1}", "[1, 2]"}) {
            SCOPED_TRACE(primary + " / " + alias + ": " + malformed_value);
            const std::vector<std::string> invalid_configs = {
                ReplaceSetting(RuntimeConfig(), primary + ": " + valid_value, alias + ": " + malformed_value),
                ReplaceSetting(RuntimeConfig(), primary + ": " + valid_value, primary + ": " + malformed_value) + alias + ": " + valid_value + "\n",
            };
            for (const std::string& yaml : invalid_configs) {
                SCOPED_TRACE(yaml);
                auto config = conf::Config::from_string(yaml);
                MeganScheme scheme;
                EXPECT_THROW(scheme.Initialize(config.root(), nullptr), conf::Conf_Error);
            }
        }
    }
}

TEST_F(HEMCO3121MeganRuntime, DisabledCO2StillRejectsMalformedExplicitConcentration) {
    for (const std::string key : {"hemco_co2_ppm", "co2_concentration"}) {
        for (const std::string malformed_value : {"not-a-value", "null", "{value: 1}", "[1, 2]"}) {
            SCOPED_TRACE(key + ": " + malformed_value);
            const std::string yaml = ReplaceSetting(RuntimeConfig(false), "hemco_co2_ppm: 415.0", key + ": " + malformed_value);
            auto config = conf::Config::from_string(yaml);
            MeganScheme scheme;
            EXPECT_THROW(scheme.Initialize(config.root(), nullptr), conf::Conf_Error);
        }
    }
}

TEST_F(HEMCO3121MeganRuntime, ValidAliasesAndPrimaryPrecedencePreserveConfiguredValues) {
    const std::string aliases_only = ReplaceSetting(ReplaceSetting(RuntimeConfig(), "aef:", "aef_isop:"), "hemco_co2_ppm:", "co2_concentration:");
    const std::vector<std::pair<std::string, std::string>> valid_configs = {
        {"aliases only", aliases_only},
        {"primary values take precedence", RuntimeConfig() + "aef_isop: 1.0e-9\nco2_concentration: 700.0\n"},
        {"unselected aliases are ignored", RuntimeConfig() + "aef_isop: null\nco2_concentration: {value: 700.0}\n"},
        {"ISOP species alias", RuntimeConfig() + "species_name: ISOP\n"},
    };
    const CellInputs input;
    const double expected = kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(input));
    for (const auto& [description, yaml] : valid_configs) {
        SCOPED_TRACE(description);
        auto config = conf::Config::from_string(yaml);
        auto states = MakeStates(input);
        MeganScheme scheme;
        scheme.Initialize(config.root(), nullptr);
        scheme.Run(states.import_state, states.export_state);
        ExpectScalarMatch(ReadOutput(states), expected);
    }
}

TEST_F(HEMCO3121MeganRuntime, QuotedConvertibleScalarsPreserveConfiguredValues) {
    const std::string yaml =
        "megan_method: 'hemco_3_12_1'\n"
        "history_mode: 'fixed'\n"
        "hemco_solar_angle_mode: 'supplied'\n"
        "hemco_normalize_lai: 'false'\n"
        "aef: '2.5e-9'\n"
        "export_field_name: 'runtime_isoprene'\n"
        "hemco_co2_ppm: '415.0'\n"
        "hemco_co2_inhibition: 'true'\n"
        "hemco_par_direct_history_wm2: '31.234567891'\n"
        "hemco_par_diffuse_history_wm2: '47.543210987'\n"
        "hemco_temperature_history_k: '295.123456789'\n"
        "hemco_day_of_year: '200'\n";
    auto config = conf::Config::from_string(yaml);
    const CellInputs input;
    auto states = MakeStates(input);
    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    scheme.Run(states.import_state, states.export_state);
    ExpectScalarMatch(ReadOutput(states), kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(input)));
}

TEST_F(HEMCO3121MeganRuntime, AbsentOptionalSettingsRetainColdStartDefaults) {
    // Evolving is the default, so no explicit history or day-of-year settings are needed.
    auto config = conf::Config::from_string(
        "megan_method: hemco_3_12_1\nhemco_solar_angle_mode: supplied\nhemco_normalize_lai: false\naef: 2.5e-9\nhemco_co2_inhibition: false\n");
    const CellInputs input;
    auto states = MakeStates(input, false);
    auto& output = states.export_state.fields["isoprene_emissions"];
    output = MakeField("default_isoprene_output", 0.0);
    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    SchemeRunContext context;
    context.dt_seconds = 3600;
    context.day_of_year = kRuntimeDoy;
    scheme.Run(states.import_state, states.export_state, context);

    MeganInputs scalar = ScalarInputs(input, false);
    scalar.co2_ppm = 390.0;
    scalar.lai_prev = input.lai;
    scalar.pardr_history_Wm2 = kParDirectHistoryWm2;
    scalar.pardf_history_Wm2 = kParDiffuseHistoryWm2;
    scalar.temperature_history_K = kTemperatureHistoryK;
    output.sync_host();
    ExpectScalarMatch(output.view_host()(0, 0, 0), kRuntimeAef * IsopreneEmissionFactor(scalar));
    EXPECT_DOUBLE_EQ(ReadOutput(states), 0.0) << "The absent export field setting must select isoprene_emissions";
}

TEST_F(HEMCO3121MeganRuntime, RejectsObsoleteHistoryKeys) {
    const std::vector<std::string> obsolete_keys = {"hemco_par_avg_umol", "hemco_t_avg_15_k"};
    for (const std::string& key : obsolete_keys) {
        SCOPED_TRACE(key);
        auto config = conf::Config::from_string("megan_method: hemco_3_12_1\n" + key + ": 400.0\n");
        MeganScheme scheme;
        EXPECT_THROW(scheme.Initialize(config.root(), nullptr), std::invalid_argument);
    }
}

TEST_F(HEMCO3121MeganRuntime, RequiredSourceContractSettingsFailClosed) {
    const std::vector<std::pair<std::string, std::string>> incomplete_configs = {
        {"effective AEF", "megan_method: hemco_3_12_1\nhemco_day_of_year: 171\nhemco_co2_inhibition: false\n"},
        {"CO2 switch", "megan_method: hemco_3_12_1\naef: 1.0e-9\nhemco_day_of_year: 171\n"},
        {"CO2 concentration", "megan_method: hemco_3_12_1\naef: 1.0e-9\nhemco_day_of_year: 171\nhemco_co2_inhibition: true\n"},
    };

    for (const auto& [description, yaml] : incomplete_configs) {
        SCOPED_TRACE(description);
        auto config = conf::Config::from_string(yaml);
        MeganScheme scheme;
        EXPECT_THROW(scheme.Initialize(config.root(), nullptr), std::invalid_argument);
    }

    auto fixed_without_day = conf::Config::from_string("megan_method: hemco_3_12_1\nhistory_mode: fixed\naef: 1.0e-9\nhemco_co2_inhibition: false\n");
    MeganScheme fixed_scheme;
    EXPECT_THROW(fixed_scheme.Initialize(fixed_without_day.root(), nullptr), std::invalid_argument);

    auto disabled_config =
        conf::Config::from_string("megan_method: hemco_3_12_1\naef: 1.0e-9\nhemco_day_of_year: 171\nhemco_co2_inhibition: false\n");
    MeganScheme disabled_scheme;
    EXPECT_NO_THROW(disabled_scheme.Initialize(disabled_config.root(), nullptr));
}

TEST_F(HEMCO3121MeganRuntime, MissingRequiredFieldsFailClosed) {
    struct RequiredField {
        std::string name;
        bool is_export;
    };
    const std::vector<RequiredField> required_fields = {
        {"temperature", false}, {"leaf_area_index", false}, {"leaf_area_index_prev", false}, {"par_direct", false},
        {"par_diffuse", false}, {"solar_cosine", false},    {OutputFieldName(), true},
    };
    auto config = conf::Config::from_string(RuntimeConfig());

    for (const auto& field : required_fields) {
        SCOPED_TRACE(field.name);
        auto states = MakeStates(CellInputs{});
        if (field.is_export) {
            states.export_state.fields.erase(field.name);
        } else {
            states.import_state.fields.erase(field.name);
        }

        MeganScheme scheme;
        scheme.Initialize(config.root(), nullptr);
        EXPECT_THROW(scheme.Run(states.import_state, states.export_state), std::runtime_error);
    }
}

TEST_F(HEMCO3121MeganRuntime, IncompatibleFieldShapesFailClosed) {
    struct RuntimeField {
        std::string name;
        bool is_export;
    };
    const std::vector<RuntimeField> fields = {
        {"temperature", false}, {"leaf_area_index", false}, {"leaf_area_index_prev", false}, {"par_direct", false},
        {"par_diffuse", false}, {"solar_cosine", false},    {OutputFieldName(), true},
    };
    auto config = conf::Config::from_string(RuntimeConfig());

    for (const auto& field : fields) {
        SCOPED_TRACE(field.name);
        auto states = MakeStates(CellInputs{});
        if (field.is_export) {
            states.export_state.fields[field.name] = MakeField("wrong_export_shape", 0.0, 1, 1, 2);
        } else {
            states.import_state.fields[field.name] = MakeField("wrong_import_shape", 1.0, 2, 1, 1);
        }

        MeganScheme scheme;
        scheme.Initialize(config.root(), nullptr);
        EXPECT_THROW(scheme.Run(states.import_state, states.export_state), std::runtime_error);
    }
}

TEST_F(HEMCO3121MeganRuntime, InvalidSolarCosineFailsClosed) {
    for (const double invalid_value : {-1.01, 1.01, std::numeric_limits<double>::quiet_NaN()}) {
        SCOPED_TRACE(invalid_value);
        CellInputs input;
        input.solar_cosine = invalid_value;
        auto states = MakeStates(input);
        auto config = conf::Config::from_string(RuntimeConfig());

        MeganScheme scheme;
        scheme.Initialize(config.root(), nullptr);
        EXPECT_THROW(scheme.Run(states.import_state, states.export_state), std::runtime_error);
    }
}

TEST(HEMCO3121MeganSolarAngle, MatchesHemcoFormula) {
    // Independent evaluation of HEMCO's SOLAR_ANGLE for 20 June, latitude 40 N.
    const double lat = 40.0 * std::numbers::pi / 180.0;
    const double sin_delta = -std::sin(0.40907) * std::cos(6.28 * (171.0 + 10.0) / 365.0);
    const double cos_delta = std::sqrt(1.0 - sin_delta * sin_delta);
    for (const double hour : {0.0, 6.0, 12.0, 15.5, 23.0}) {
        const double expected = std::sin(lat) * sin_delta + std::cos(lat) * cos_delta * std::cos(2.0 * std::numbers::pi * (hour - 12.0) / 24.0);
        EXPECT_NEAR(SolarAngle(171, hour, 40.0), expected, 1.0e-12) << "hour " << hour;
    }
    EXPECT_GT(SolarAngle(171, 12.0, 40.0), 0.9) << "near-solstice noon sun is high";
    EXPECT_LT(SolarAngle(171, 0.0, 40.0), 0.0) << "local midnight is below the horizon";
}

TEST(HEMCO3121MeganSolarAngle, LongitudeZoneOffsetUsesHemcoFloorBins) {
    // HcoClock_GetLocal: IX = FLOOR((lon + 180) / 15) + 1 with index 13 = UTC, so offset = FLOOR(lon / 15) hours.
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(0.0), 0);
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(14.9), 0);
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(15.0), 3600);
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(-0.1), -3600);
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(-90.0), -6 * 3600);
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(-97.4), -7 * 3600);
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(7.6), 0);
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(179.0), 11 * 3600);
    // Exactly +180 maps to the first bin (UTC-12), like -180.
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(180.0), -12 * 3600);
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(-180.0), -12 * 3600);
    // Longitudes outside [-180, 180] wrap first.
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(262.6), -7 * 3600);   // same as -97.4
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(-200.0), 10 * 3600);  // same as +160
    EXPECT_EQ(LongitudeTimeZoneOffsetSeconds(360.0), 0);
}

TEST_F(HEMCO3121MeganRuntime, ClockSolarAngleUsesLocalHourFromLongitudeZone) {
    const CellInputs input;
    auto states = MakeStates(input);
    auto config = conf::Config::from_string(ReplaceSetting(RuntimeConfig(), "hemco_solar_angle_mode: supplied", "hemco_solar_angle_mode: clock"));

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    SchemeRunContext context;
    context.dt_seconds = 3600;
    context.day_of_year = 171;
    context.utc_epoch_seconds = 1687284000;  // 2023-06-20 18:00 UTC, i.e. 12:00 local at 90 W
    context.latitude_degrees = MakeCoordinate(40.0);
    context.longitude_degrees = MakeCoordinate(-90.0);
    scheme.Run(states.import_state, states.export_state, context);

    // Fixed-history mode keeps the configured day of year for the other gammas; only the solar angle follows the clock.
    MeganInputs expected = ScalarInputs(input);
    expected.suncos = SolarAngle(171, 12.0, 40.0);
    ExpectScalarMatch(ReadOutput(states), kRuntimeAef * IsopreneEmissionFactor(expected));
    const double noon_value = ReadOutput(states);

    context.utc_epoch_seconds += 6 * 3600;  // 18:00 local
    scheme.Run(states.import_state, states.export_state, context);
    expected.suncos = SolarAngle(171, 18.0, 40.0);
    ExpectScalarMatch(ReadOutput(states), kRuntimeAef * IsopreneEmissionFactor(expected));
    EXPECT_NE(ReadOutput(states), noon_value);
}

TEST_F(HEMCO3121MeganRuntime, ClockSolarAngleIsComputedPerCell) {
    // Two cells at the same latitude but 45 degrees apart: local noon (lon -90) versus 15:00 (lon -45).
    CellInputs input;
    auto states = MakeStates(input);
    for (const char* name : {"temperature", "leaf_area_index", "par_direct", "par_diffuse", "solar_cosine", "leaf_area_index_prev"}) {
        auto& field = states.import_state.fields.at(name);
        field = MakeField(std::string("runtime_two_") + name, field.view_host()(0, 0, 0), 2, 1, 1);
    }
    states.export_state.fields[OutputFieldName()] = MakeField("runtime_two_output", 0.0, 2, 1, 1);
    auto config = conf::Config::from_string(ReplaceSetting(RuntimeConfig(), "hemco_solar_angle_mode: supplied", "hemco_solar_angle_mode: clock"));

    Kokkos::View<double**, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace> latitude("runtime_two_latitude", 2, 1);
    Kokkos::View<double**, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace> longitude("runtime_two_longitude", 2, 1);
    auto latitude_host = Kokkos::create_mirror_view(latitude);
    auto longitude_host = Kokkos::create_mirror_view(longitude);
    latitude_host(0, 0) = latitude_host(1, 0) = 40.0;
    longitude_host(0, 0) = -90.0;
    longitude_host(1, 0) = -45.0;
    Kokkos::deep_copy(latitude, latitude_host);
    Kokkos::deep_copy(longitude, longitude_host);

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    SchemeRunContext context;
    context.dt_seconds = 3600;
    context.day_of_year = 171;
    context.utc_epoch_seconds = 1687284000;  // 18:00 UTC
    context.latitude_degrees = latitude;
    context.longitude_degrees = longitude;
    scheme.Run(states.import_state, states.export_state, context);

    auto& output = states.export_state.fields.at(OutputFieldName());
    output.sync_host();
    for (const auto& [cell, local_hour] : {std::pair{0, 12.0}, std::pair{1, 15.0}}) {
        SCOPED_TRACE(cell);
        MeganInputs expected = ScalarInputs(input);
        expected.suncos = SolarAngle(171, local_hour, 40.0);
        ExpectScalarMatch(output.view_host()(cell, 0, 0), kRuntimeAef * IsopreneEmissionFactor(expected));
    }
    EXPECT_NE(output.view_host()(0, 0, 0), output.view_host()(1, 0, 0));
}

namespace {
/// Provider that places every point in a fixed UTC offset, independent of longitude.
class FixedOffsetProvider final : public ::cece::IUtcOffsetProvider {
   public:
    explicit FixedOffsetProvider(std::int32_t seconds) : seconds_(seconds) {}
    std::int32_t offsetSecondsAt(double, double, std::int64_t) const override {
        return seconds_;
    }

   private:
    std::int32_t seconds_;
};
}  // namespace

TEST_F(HEMCO3121MeganRuntime, ClockSolarAngleUsesLocalTimeServiceOffsetsWhenEnabled) {
    // Longitude 90 E would be 00:00 local by 15-degree bins at 18:00 UTC; the service says UTC-6, i.e. local noon.
    const CellInputs input;
    auto states = MakeStates(input);
    auto config = conf::Config::from_string(ReplaceSetting(RuntimeConfig(), "hemco_solar_angle_mode: supplied", "hemco_solar_angle_mode: clock"));
    auto service = ::cece::LocalTimeService::Create(std::make_unique<FixedOffsetProvider>(-6 * 3600), {90.0}, {40.0}, 1, 0, 1, 1687284000);
    ASSERT_NE(service, nullptr);
    ASSERT_FALSE(service->UtcFallback());

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    SchemeRunContext context;
    context.dt_seconds = 3600;
    context.day_of_year = 171;
    context.utc_epoch_seconds = 1687284000;
    context.latitude_degrees = MakeCoordinate(40.0);
    context.longitude_degrees = MakeCoordinate(90.0);
    context.local_time = service.get();
    scheme.Run(states.import_state, states.export_state, context);

    MeganInputs expected = ScalarInputs(input);
    expected.suncos = SolarAngle(171, 12.0, 40.0);
    ExpectScalarMatch(ReadOutput(states), kRuntimeAef * IsopreneEmissionFactor(expected));
    EXPECT_GT(ReadOutput(states), 0.0);
}

TEST_F(HEMCO3121MeganRuntime, ClockSolarAngleKeepsSuppliedCosineAsDayNightGate) {
    CellInputs input;
    input.solar_cosine = -0.1;
    auto states = MakeStates(input);
    auto config = conf::Config::from_string(ReplaceSetting(RuntimeConfig(), "hemco_solar_angle_mode: supplied", "hemco_solar_angle_mode: clock"));

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    SchemeRunContext context;
    context.dt_seconds = 3600;
    context.day_of_year = 171;
    context.utc_epoch_seconds = 1687284000;  // local noon: the clock alone would say the sun is up
    context.latitude_degrees = MakeCoordinate(40.0);
    context.longitude_degrees = MakeCoordinate(-90.0);
    scheme.Run(states.import_state, states.export_state, context);

    MeganInputs expected = ScalarInputs(input);
    expected.suncos = 0.0;
    ExpectScalarMatch(ReadOutput(states), kRuntimeAef * IsopreneEmissionFactor(expected));
}

TEST_F(HEMCO3121MeganRuntime, ClockSolarAngleRequiresClockAndGridCoordinates) {
    auto config = conf::Config::from_string(ReplaceSetting(RuntimeConfig(), "hemco_solar_angle_mode: supplied", "hemco_solar_angle_mode: clock"));
    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    auto states = MakeStates(CellInputs{});

    SchemeRunContext context;
    context.dt_seconds = 3600;
    context.day_of_year = 171;
    EXPECT_THROW(scheme.Run(states.import_state, states.export_state, context), std::runtime_error) << "missing coordinates";

    context.latitude_degrees = MakeCoordinate(40.0);
    context.longitude_degrees = MakeCoordinate(-90.0);
    context.day_of_year = 0;
    EXPECT_THROW(scheme.Run(states.import_state, states.export_state, context), std::runtime_error) << "missing day of year";

    auto bad_mode = conf::Config::from_string(ReplaceSetting(RuntimeConfig(), "hemco_solar_angle_mode: supplied", "hemco_solar_angle_mode: bogus"));
    MeganScheme bad_scheme;
    EXPECT_THROW(bad_scheme.Initialize(bad_mode.root(), nullptr), std::invalid_argument);
}

TEST_F(HEMCO3121MeganRuntime, GriddedAefAndIsopreneScalingApplyPerCell) {
    const CellInputs input;
    auto states = MakeStates(input);
    states.import_state.fields["aef_isoprene"] = MakeField("runtime_aef", 3.0e-9);
    std::string yaml = ReplaceSetting(RuntimeConfig(), "aef: 2.5e-9", "hemco_aef_source: gridded\nhemco_isoprene_scaling: 1.5");
    auto config = conf::Config::from_string(yaml);

    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    scheme.Run(states.import_state, states.export_state);
    ExpectScalarMatch(ReadOutput(states), 1.5 * 3.0e-9 * IsopreneEmissionFactor(ScalarInputs(input)));

    // HEMCO zeroes the cell when LAI * AEF is not positive.
    auto& aef_field = states.import_state.fields.at("aef_isoprene");
    Kokkos::deep_copy(aef_field.view_host(), 0.0);
    aef_field.modify_host();
    aef_field.sync_device();
    scheme.Run(states.import_state, states.export_state);
    EXPECT_DOUBLE_EQ(ReadOutput(states), 0.0);
}

TEST_F(HEMCO3121MeganRuntime, GriddedAefFailsClosed) {
    auto config = conf::Config::from_string(ReplaceSetting(RuntimeConfig(), "aef: 2.5e-9", "hemco_aef_source: gridded"));
    // Schemes cache resolved fields, so each case gets its own instance.
    const auto run_throws = [&config](OneCellStates& states) {
        MeganScheme scheme;
        scheme.Initialize(config.root(), nullptr);
        try {
            scheme.Run(states.import_state, states.export_state);
        } catch (const std::runtime_error&) {
            return true;
        }
        return false;
    };

    auto missing = MakeStates(CellInputs{});
    EXPECT_TRUE(run_throws(missing)) << "missing aef_isoprene";

    for (const double invalid_value : {-1.0e-9, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        SCOPED_TRACE(invalid_value);
        auto states = MakeStates(CellInputs{});
        states.import_state.fields["aef_isoprene"] = MakeField("runtime_aef", invalid_value);
        EXPECT_TRUE(run_throws(states));
    }

    auto wrong_shape = MakeStates(CellInputs{});
    wrong_shape.import_state.fields["aef_isoprene"] = MakeField("runtime_aef", 1.0e-9, 2, 1, 1);
    EXPECT_TRUE(run_throws(wrong_shape));

    auto valid = MakeStates(CellInputs{});
    valid.import_state.fields["aef_isoprene"] = MakeField("runtime_aef", 1.0e-9);
    EXPECT_FALSE(run_throws(valid));

    auto conflicting = conf::Config::from_string(RuntimeConfig() + "hemco_aef_source: gridded\n");
    MeganScheme conflicting_scheme;
    EXPECT_THROW(conflicting_scheme.Initialize(conflicting.root(), nullptr), std::invalid_argument) << "scalar aef with gridded source";

    auto bad_source = conf::Config::from_string(RuntimeConfig() + "hemco_aef_source: bogus\n");
    MeganScheme bad_scheme;
    EXPECT_THROW(bad_scheme.Initialize(bad_source.root(), nullptr), std::invalid_argument);
}

TEST_F(HEMCO3121MeganRuntime, LaiNormalizationDividesByVegetatedPftSumAndCaps) {
    const auto normalized_config = ReplaceSetting(RuntimeConfig(), "hemco_normalize_lai: false", "hemco_normalize_lai: true");
    const auto run = [&normalized_config](const CellInputs& input, double pft_fraction_each) {
        auto states = MakeStates(input);
        for (const char* name : kVegetatedPftFields) {
            states.import_state.fields[name] = MakeField(std::string("runtime_") + name, pft_fraction_each);
        }
        auto config = conf::Config::from_string(normalized_config);
        MeganScheme scheme;
        scheme.Initialize(config.root(), nullptr);
        scheme.Run(states.import_state, states.export_state);
        return ReadOutput(states);
    };

    // Sum of fractions is 0.6: current LAI 1.5 -> 2.5 and previous LAI 0.9 -> 1.5.
    CellInputs input;
    input.lai = 1.5;
    input.lai_prev = 0.9;
    CellInputs normalized = input;
    normalized.lai = 1.5 / 0.6;
    normalized.lai_prev = 0.9 / 0.6;
    ExpectScalarMatch(run(input, 0.04), kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(normalized)));

    // LAI_MAX caps both values at 6.
    CellInputs large;
    large.lai = 4.0;
    large.lai_prev = 3.9;
    CellInputs capped = large;
    capped.lai = kLaiMax;
    capped.lai_prev = kLaiMax;
    ExpectScalarMatch(run(large, 0.02), kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(capped)));

    // A zero PFT sum leaves LAI unnormalized, as in HEMCO.
    ExpectScalarMatch(run(input, 0.0), kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(input)));
}

TEST_F(HEMCO3121MeganRuntime, LaiNormalizationRequiresPftFields) {
    auto config = conf::Config::from_string(ReplaceSetting(RuntimeConfig(), "hemco_normalize_lai: false", "hemco_normalize_lai: true"));
    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);

    auto states = MakeStates(CellInputs{});
    for (const char* name : kVegetatedPftFields) {
        states.import_state.fields[name] = MakeField(std::string("runtime_") + name, 0.04);
    }
    states.import_state.fields.erase("pft_c4_grss");
    EXPECT_THROW(scheme.Run(states.import_state, states.export_state), std::runtime_error);

    states.import_state.fields["pft_c4_grss"] = MakeField("runtime_c4", std::numeric_limits<double>::quiet_NaN());
    EXPECT_THROW(scheme.Run(states.import_state, states.export_state), std::runtime_error) << "non-finite PFT fraction";
}

TEST_F(HEMCO3121MeganRuntime, TerpeneSpeciesLumpCompoundsWithHemcoParametersAndPftAef) {
    const CellInputs input;
    auto states = MakeStates(input);
    constexpr double kPftFraction = 0.04;
    for (const char* name : kVegetatedPftFields) {
        states.import_state.fields[name] = MakeField(std::string("runtime_") + name, kPftFraction);
    }
    const std::map<std::string, double> file_aef = {{"bpin", 1.1e-12}, {"care", 2.2e-12}, {"limo", 3.3e-12}, {"ocim", 4.4e-12}, {"sabi", 5.5e-12}};
    for (const auto& [name, value] : file_aef) states.import_state.fields["aef_" + name] = MakeField("runtime_aef_" + name, value);
    for (const char* name : {"MEGAN_MTPA", "MEGAN_MTPO", "MEGAN_LIMO"}) states.export_state.fields[name] = MakeField(name, -1.0);

    // CO2 inhibition stays enabled in the config; HEMCO applies it to isoprene only.
    auto config = conf::Config::from_string(ReplaceSetting(RuntimeConfig(true), "aef: 2.5e-9", "hemco_species: [MTPA, MTPO, LIMO]"));
    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    scheme.Run(states.import_state, states.export_state);

    // CALC_AEF: sum over PFTs of fraction x Table 2 EF [ug m-2 h-1], then x 1e-9 / 3600.
    const double apin_aef = kPftFraction * 4618.0 * 1.0e-9 / 3600.0;
    const double myrc_aef = kPftFraction * 561.2 * 1.0e-9 / 3600.0;
    const double omon_aef = kPftFraction * 1720.0 * 1.0e-9 / 3600.0;
    const auto flux = [&](Compound compound, double aef) {
        return aef * CompoundEmissionFactor(ScalarInputs(input, false), kCompoundParams[static_cast<int>(compound)]);
    };
    const auto read = [&states](const char* name) {
        auto& field = states.export_state.fields.at(name);
        field.sync_host();
        return field.view_host()(0, 0, 0);
    };

    const double mtpa = flux(Compound::APIN, apin_aef) + flux(Compound::BPIN, file_aef.at("bpin")) + flux(Compound::SABI, file_aef.at("sabi")) +
                        flux(Compound::CARE, file_aef.at("care"));
    const double mtpo = flux(Compound::MYRC, myrc_aef) + flux(Compound::OCIM, file_aef.at("ocim")) + flux(Compound::OMON, omon_aef);
    ExpectScalarMatch(read("MEGAN_MTPA"), mtpa);
    ExpectScalarMatch(read("MEGAN_MTPO"), mtpo);
    ExpectScalarMatch(read("MEGAN_LIMO"), flux(Compound::LIMO, file_aef.at("limo")));
    EXPECT_GT(read("MEGAN_MTPA"), 0.0);
    EXPECT_NE(read("MEGAN_LIMO"), read("MEGAN_MTPO"));
}

TEST_F(HEMCO3121MeganRuntime, IsopreneAndTerpenesShareOneHistoryUpdate) {
    CellInputs input;
    input.lai_prev = input.lai;
    auto states = MakeStates(input, false);
    states.import_state.fields["aef_limo"] = MakeField("runtime_aef_limo", 3.3e-12);
    states.export_state.fields["MEGAN_LIMO"] = MakeField("MEGAN_LIMO", 0.0);
    auto config = conf::Config::from_string(ReplaceSetting(ReplaceSetting(RuntimeConfig(), "history_mode: fixed", "history_mode: evolving"),
                                                           "hemco_day_of_year: 200\n", "hemco_species: [ISOP, LIMO]\n"));
    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    SchemeRunContext context;
    context.dt_seconds = 3600;
    context.day_of_year = kRuntimeDoy;
    scheme.Run(states.import_state, states.export_state, context);
    scheme.Run(states.import_state, states.export_state, context);

    // The second emission sees histories advanced by exactly one update (after run 1), however many species ran.
    const double weight = 3600.0 / (5.0 * 86400.0);
    const auto step = [weight](double history, double sample) { return (1.0 - weight) * history + weight * sample; };
    MeganInputs expected = ScalarInputs(input, true);
    expected.lai_prev = input.lai;
    expected.temperature_history_K = step(kRuntimeTemperatureHistoryK, input.temperature_k);
    expected.pardr_history_Wm2 = step(kRuntimeParDirectHistoryWm2, input.par_direct_wm2);
    expected.pardf_history_Wm2 = step(kRuntimeParDiffuseHistoryWm2, input.par_diffuse_wm2);
    expected.doy = kRuntimeDoy;
    ExpectScalarMatch(ReadOutput(states), kRuntimeAef * IsopreneEmissionFactor(expected));
}

TEST_F(HEMCO3121MeganRuntime, HemcoSpeciesSelectionFailsClosed) {
    const auto init_throws = [](const std::string& yaml) {
        auto config = conf::Config::from_string(yaml);
        MeganScheme scheme;
        try {
            scheme.Initialize(config.root(), nullptr);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    EXPECT_TRUE(init_throws(RuntimeConfig() + "hemco_species: [BOGUS]\n")) << "unknown species";
    EXPECT_TRUE(init_throws(RuntimeConfig() + "hemco_species: [ISOP, ISOP]\n")) << "duplicate species";
    EXPECT_TRUE(init_throws(RuntimeConfig() + "hemco_species: []\n")) << "empty list";
    EXPECT_FALSE(init_throws(RuntimeConfig() + "hemco_species: [ISOP, MTPA]\n"));
    // Without ISOP no isoprene AEF is needed.
    EXPECT_FALSE(init_throws(ReplaceSetting(RuntimeConfig(), "aef: 2.5e-9\n", "hemco_species: [LIMO]\n")));

    const auto run_throws = [](OneCellStates& states, const std::string& yaml) {
        auto config = conf::Config::from_string(yaml);
        MeganScheme scheme;
        scheme.Initialize(config.root(), nullptr);
        try {
            scheme.Run(states.import_state, states.export_state);
        } catch (const std::runtime_error&) {
            return true;
        }
        return false;
    };
    const std::string mtpa_config = ReplaceSetting(RuntimeConfig(), "aef: 2.5e-9", "hemco_species: [MTPA]");
    auto no_inputs = MakeStates(CellInputs{});
    no_inputs.export_state.fields["MEGAN_MTPA"] = MakeField("MEGAN_MTPA", 0.0);
    EXPECT_TRUE(run_throws(no_inputs, mtpa_config)) << "missing aef_bpin/aef_care/aef_sabi and PFT fields";

    auto complete = MakeStates(CellInputs{});
    complete.export_state.fields["MEGAN_MTPA"] = MakeField("MEGAN_MTPA", 0.0);
    for (const char* name : {"aef_bpin", "aef_care", "aef_sabi"}) complete.import_state.fields[name] = MakeField(name, 1.0e-12);
    EXPECT_TRUE(run_throws(complete, mtpa_config)) << "PFT fractions are required for the PFT-derived alpha-pinene AEF";
    for (const char* name : kVegetatedPftFields) complete.import_state.fields[name] = MakeField(std::string("runtime_") + name, 0.04);
    EXPECT_FALSE(run_throws(complete, mtpa_config));

    auto no_output = MakeStates(CellInputs{});
    for (const char* name : {"aef_bpin", "aef_care", "aef_sabi"}) no_output.import_state.fields[name] = MakeField(name, 1.0e-12);
    for (const char* name : kVegetatedPftFields) no_output.import_state.fields[name] = MakeField(std::string("runtime_") + name, 0.04);
    EXPECT_TRUE(run_throws(no_output, mtpa_config)) << "missing MEGAN_MTPA export";
}

TEST_F(HEMCO3121MeganRuntime, Megan21SelectorsRetainMissingFieldNoOp) {
    for (const std::string selector : {"", "megan_method: native\n", "megan_method: megan21\n"}) {
        SCOPED_TRACE(selector);
        auto config = conf::Config::from_string(selector + "export_field_name: runtime_isoprene\n");
        auto states = MakeStates(CellInputs{});
        states.import_state.fields.erase("par_diffuse");

        MeganScheme scheme;
        scheme.Initialize(config.root(), nullptr);
        EXPECT_NO_THROW(scheme.Run(states.import_state, states.export_state));
        EXPECT_DOUBLE_EQ(ReadOutput(states), 0.0);
    }
}

TEST_F(HEMCO3121MeganRuntime, Megan21NativeAliasAndOmittedSelectorMatchExactlyAcrossGridAndRepeatedRuns) {
    const std::vector<CellInputs> cells = {
        {307.0, 4.123456789, 2.234567891, 240.0, 65.0, 0.78},
        {293.0, 2.5, 3.0, 80.0, 20.0, 0.35},
        {280.0, 0.0, 1.0, 0.0, 0.0, -0.2},
        {303.0, 4.0, 4.0, 0.0, 0.0, 0.0},
        {313.0, 6.0, 3.0, 320.0, 85.0, 0.90},
        {300.0, 1.0, 1.0, 120.0, 30.0, 0.6},
    };
    constexpr int nx = 2;
    constexpr int ny = 3;
    const std::vector<std::pair<std::string, double CellInputs::*>> fields = {
        {"temperature", &CellInputs::temperature_k}, {"leaf_area_index", &CellInputs::lai},         {"leaf_area_index_prev", &CellInputs::lai_prev},
        {"par_direct", &CellInputs::par_direct_wm2}, {"par_diffuse", &CellInputs::par_diffuse_wm2}, {"solar_cosine", &CellInputs::solar_cosine},
    };
    const auto run_selector = [&](const std::string& selector, const std::string& settings) {
        OneCellStates states;
        for (const auto& [name, member] : fields) {
            auto field = MakeField(name, 0.0, nx, ny);
            for (int j = 0; j < ny; ++j) {
                for (int i = 0; i < nx; ++i) {
                    field.view_host()(i, j, 0) = cells[i + nx * j].*member;
                }
            }
            field.modify_host();
            field.sync_device();
            states.import_state.fields[name] = field;
        }
        // Nonzero initial output detects accidental replacement of additive behavior.
        states.export_state.fields[OutputFieldName()] = MakeField("selector_output", 1.0e-12, nx, ny);
        auto config = conf::Config::from_string(selector + "export_field_name: runtime_isoprene\n" + settings);
        MeganScheme scheme;
        scheme.Initialize(config.root(), nullptr);
        std::vector<std::vector<double>> results;
        for (int step = 0; step < 3; ++step) {
            scheme.Run(states.import_state, states.export_state);
            auto& output = states.export_state.fields.at(OutputFieldName());
            output.sync_host();
            std::vector<double> values;
            for (int j = 0; j < ny; ++j) {
                for (int i = 0; i < nx; ++i) values.push_back(output.view_host()(i, j, 0));
            }
            results.push_back(values);
        }
        return results;
    };
    const std::vector<std::string> configurations = {
        "",
        "aef: 2.5e-9\nco2_concentration: 415.0\ntemperature_history_k: 288.15\npar_history_wm2: 78.0\n"
        "days_between_lai: 1.0\nday_of_year: 171\nleaf_age_uses_temperature_history: true\n",
    };
    for (const std::string& settings : configurations) {
        SCOPED_TRACE(settings);
        const auto implicit_results = run_selector("", settings);
        const auto legacy_results = run_selector("megan_method: native\n", settings);
        const auto preferred_results = run_selector("megan_method: megan21\n", settings);
        EXPECT_EQ(implicit_results, legacy_results);
        EXPECT_EQ(preferred_results, legacy_results);
        EXPECT_GT(preferred_results.front()[0], 1.0e-12);
        EXPECT_GT(preferred_results.back()[0], preferred_results.front()[0]);
        for (const auto& step : preferred_results) {
            EXPECT_EQ(step[2], 1.0e-12) << "Zero-LAI cells retain preexisting output";
            EXPECT_EQ(step[3], 1.0e-12) << "The default fully light-dependent calculation adds no nighttime flux";
        }
    }
}

TEST_F(HEMCO3121MeganRuntime, SourceMethodRemainsSeparateFromConfigurableMegan21Settings) {
    const CellInputs input;
    auto states = MakeStates(input);
    auto config = conf::Config::from_string(RuntimeConfig() + "ldf: 0.0\nptoa_coeff_1: 1234.0\npar_history_wm2: 900.0\n");
    MeganScheme scheme;
    scheme.Initialize(config.root(), nullptr);
    scheme.Run(states.import_state, states.export_state);
    ExpectScalarMatch(ReadOutput(states), kRuntimeAef * IsopreneEmissionFactor(ScalarInputs(input)));
}

class HEMCO3121MeganOracle : public ::testing::TestWithParam<OracleRow> {};

TEST(HEMCO3121MeganOracleContract, RegressionVectorsLoaded) {
    EXPECT_EQ(gOracleRows.size(), 16U);
}

TEST_P(HEMCO3121MeganOracle, MatchesSourceDerivedReference) {
    const OracleRow& row = GetParam();
    MeganInputs input;
    input.T_K = row.T_K;
    input.lai = row.lai;
    input.lai_prev = row.lai_prev;
    input.pardr_Wm2 = row.pardr_Wm2;
    input.pardf_Wm2 = row.pardf_Wm2;
    input.suncos = row.suncos;
    input.gwetroot = row.gwetroot;
    input.co2_ppm = row.co2_ppm;
    input.apply_co2_inhibition = true;

    const double got = IsopreneEmissionFactor(input);
    const double scale = std::max(std::abs(row.expected), 1.0e-30);
    EXPECT_NEAR(got, row.expected, kTol * scale) << "Case: " << row.case_id;
}

INSTANTIATE_TEST_SUITE_P(Oracle, HEMCO3121MeganOracle, ::testing::ValuesIn(gOracleRows), [](const ::testing::TestParamInfo<OracleRow>& info) {
    std::string name = info.param.case_id;
    std::replace(name.begin(), name.end(), ' ', '_');
    return name;
});

}  // namespace cece::hemco_megan::v3_12_1
