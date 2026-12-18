/**
 * @file cece_megan3.cpp
 * @brief MEGAN3-class biogenic emissions and chemical mechanism speciation.
 *
 * Implements the Megan3Scheme orchestrator that computes emissions for the
 * MEGAN3 emission classes (19 lumped classes plus explicit MEGANv2.1 terpenoids) using bulk vegetation activity factors and chemical
 * mechanism speciation. Multilayer canopy helpers are not used by this kernel.
 *
 * Registered as "megan3" via PhysicsRegistration. The existing "megan" scheme
 * remains unchanged for backward compatibility.
 *
 * @author CECE Team
 * @date 2024
 */

#include "cece/physics/cece_megan3.hpp"

#include <Kokkos_Core.hpp>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "cece/cece_logger.hpp"
#include "cece/cece_physics_factory.hpp"
#include "cece/physics/cece_canopy_model.hpp"
#include "cece/physics/cece_emission_activity.hpp"
#include "cece/physics/cece_megan.hpp"
#include "cece/physics/cece_speciation_config.hpp"
#include "cece/physics/cece_speciation_engine.hpp"

namespace cece {

/// @brief Self-registration for the MEGAN3 biogenic emission scheme.
static PhysicsRegistration<Megan3Scheme> reg("megan3");

// ============================================================================
// Default AEF amount fluxes [kmol class m-2 s-1]
//
// Explicit MEGANv2.1 classes (APIN..FARN) use the arithmetic mean of the 15
// plant-functional-type emission factors in Guenther et al. (2012), Table 2
// [ug compound m-2 h-1], converted with 1e-9 kg ug-1 / 3600 s h-1 and divided
// by 136.23 kg kmol-1 (C10H16) or 204.36 kg kmol-1 (alpha-farnesene, C15H24).
// ============================================================================
static constexpr double kDefaultAef[kNumEmissionClasses] = {
    1.0e-9,                  // ISOP
    2.0e-10,                 // MBO
    3.0e-10,                 // MT_PINE
    3.0e-10,                 // MT_ACYC
    3.0e-10,                 // MT_CAMP
    3.0e-10,                 // MT_SABI
    3.0e-10,                 // MT_AROM
    0.0,                     // NO (soil NO comes from export state)
    1.0e-10,                 // SQT_HR
    1.0e-10,                 // SQT_LR
    5.0e-10,                 // MEOH
    2.0e-10,                 // ACTO
    2.0e-10,                 // ETOH
    1.0e-10,                 // ACID
    1.0e-10,                 // LVOC
    1.0e-10,                 // OXPROD
    1.0e-10,                 // STRESS
    1.0e-10,                 // OTHER
    3.0e-10,                 // CO
    6.277509984476146e-13,   // APIN: 307.87 ug m-2 h-1
    2.427811353892247e-13,   // BPIN: 119.07 ug m-2 h-1
    9.009817275250736e-14,   // SABI:  44.19 ug m-2 h-1
    9.939617368230743e-14,   // CARE:  48.75 ug m-2 h-1
    1.2951952172388203e-13,  // LIMO:  63.52 ug m-2 h-1
    7.628710704391537e-14,   // MYRC:  37.41 ug m-2 h-1
    1.6285095195760983e-13,  // OCIM:  79.87 ug m-2 h-1
    2.3380938010608427e-13,  // OMON: 114.67 ug m-2 h-1
    4.4674249508855105e-14   // FARN:  32.87 ug m-2 h-1
};

// ============================================================================
// Initialize
// ============================================================================

void Megan3Scheme::Initialize(const conf::Value& config, CeceDiagnosticManager* diag_manager) {
    // Call base class to parse input_mapping, output_mapping, diagnostics
    BasePhysicsScheme::Initialize(config, diag_manager);
    history_ = MeganHistory::FromConfig(config);
    const std::string history_mode = config["history_mode"].string_or("evolving");
    if (history_mode != "evolving" && history_mode != "fixed") {
        throw std::invalid_argument("Megan3Scheme: history_mode must be 'evolving' or 'fixed'");
    }
    history_evolving_ = history_mode == "evolving";
    if (history_evolving_) {
        for (const char* key : {"day_of_year", "days_between_lai", "leaf_age_uses_temperature_history"}) {
            if (config[key].is_defined()) {
                CECE_LOG_WARNING(std::string("Megan3Scheme: ") + key +
                                 " is ignored with history_mode: evolving (the CECE clock and HEMCO leaf-age convention are used)");
            }
        }
    }
    evolving_temperature_init_k_ = config["temperature_history_k"].is_defined() ? history_.temperature_k : hemco_megan::v3_12_1::kTemperatureHistoryK;
    if (config["par_history_wm2"].is_defined()) {
        evolving_par_direct_init_wm2_ = 0.0;
        evolving_par_diffuse_init_wm2_ = history_.par_wm2;
    } else {
        evolving_par_direct_init_wm2_ = hemco_megan::v3_12_1::kParDirectHistoryWm2;
        evolving_par_diffuse_init_wm2_ = hemco_megan::v3_12_1::kParDiffuseHistoryWm2;
    }
    history_state_ = MeganHistoryState{};

    // ---- Load speciation configuration ----
    fs::path mechanism_path = "data/speciation/spc_cb6.yaml";
    fs::path speciation_path = "data/speciation/map_cb6.yaml";
    std::string speciation_dataset = "MEGAN";

    if (config["mechanism_file"]) {
        mechanism_path = config["mechanism_file"].as_string();
    }
    if (config["speciation_file"]) {
        speciation_path = config["speciation_file"].as_string();
    }
    if (config["speciation_dataset"]) {
        speciation_dataset = config["speciation_dataset"].as_string();
    }

    SpeciationConfig spec_config = config_loader_.Load(mechanism_path, speciation_path, speciation_dataset);

    // ---- Initialize sub-components ----
    canopy_model_.Initialize(config);
    activity_calc_.Initialize(config);
    speciation_engine_.Initialize(spec_config);

    // ---- Read per-class default AEF values from YAML ----
    default_aef_ = Kokkos::View<double[NUM_CLASSES], Kokkos::DefaultExecutionSpace>("megan3_default_aef");
    auto h_default_aef = Kokkos::create_mirror_view(default_aef_);

    for (int i = 0; i < NUM_CLASSES; ++i) {
        h_default_aef(i) = kDefaultAef[i];
    }

    if (config["emission_classes"]) {
        const auto& classes_node = config["emission_classes"];
        for (const auto& class_name : classes_node.keys()) {
            auto class_config = classes_node[class_name];

            EmissionClass ec;
            if (!StringToEmissionClass(class_name, ec)) {
                continue;
            }
            int idx = static_cast<int>(ec);

            if (class_config["default_aef"]) {
                h_default_aef(idx) = class_config["default_aef"].as_double();
            }
        }
    }

    Kokkos::deep_copy(default_aef_, h_default_aef);

    // ---- Only classes referenced by the speciation mapping are computed ----
    class_active_ = Kokkos::View<bool[NUM_CLASSES], Kokkos::DefaultExecutionSpace>("megan3_class_active");
    auto h_class_active = Kokkos::create_mirror_view(class_active_);
    for (int i = 0; i < NUM_CLASSES; ++i) {
        host_class_active_[i] = false;
    }
    for (const auto& mapping : spec_config.mappings) {
        host_class_active_[static_cast<int>(mapping.emission_class)] = true;
    }
    int num_active = 0;
    for (int i = 0; i < NUM_CLASSES; ++i) {
        h_class_active(i) = host_class_active_[i];
        num_active += host_class_active_[i] ? 1 : 0;
    }
    Kokkos::deep_copy(class_active_, h_class_active);

    // ---- Register dynamic export fields with "MEGAN_" prefix ----
    const auto& mech_species = speciation_engine_.GetMechanismSpeciesNames();
    export_field_names_.clear();
    export_field_names_.reserve(mech_species.size());
    for (const auto& sp_name : mech_species) {
        export_field_names_.push_back("MEGAN_" + sp_name);
    }

    CECE_LOG_INFO("Megan3Scheme: Initialized with " + std::to_string(num_active) + " of " + std::to_string(NUM_CLASSES) +
                  " emission classes active, " + std::to_string(export_field_names_.size()) + " mechanism species output fields");
}

// ============================================================================
// Run
// ============================================================================

void Megan3Scheme::Run(CeceImportState& import_state, CeceExportState& export_state) {
    Run(import_state, export_state, SchemeRunContext{});
}

void Megan3Scheme::Run(CeceImportState& import_state, CeceExportState& export_state, const SchemeRunContext& context) {
    // ---- Resolve required import fields ----
    auto temp = ResolveImport("temperature", import_state);
    auto lai = ResolveImport("leaf_area_index", import_state);
    auto lai_prev = ResolveImport("leaf_area_index_prev", import_state);
    auto par_direct = ResolveImport("par_direct", import_state);
    auto par_diffuse = ResolveImport("par_diffuse", import_state);
    auto suncos = ResolveImport("solar_cosine", import_state);
    auto soil_moisture = ResolveImport("soil_moisture_root", import_state);
    auto wind_speed = ResolveImport("wind_speed", import_state);

    std::vector<std::string> missing_required_fields;
    if (temp.data() == nullptr) missing_required_fields.push_back("temperature");
    if (lai.data() == nullptr) missing_required_fields.push_back("leaf_area_index");
    if (par_direct.data() == nullptr) missing_required_fields.push_back("par_direct");
    if (par_diffuse.data() == nullptr) missing_required_fields.push_back("par_diffuse");
    if (suncos.data() == nullptr) missing_required_fields.push_back("solar_cosine");
    if (!missing_required_fields.empty()) {
        std::string message = "Megan3Scheme: missing required import field(s): ";
        for (std::size_t idx = 0; idx < missing_required_fields.size(); ++idx) {
            if (idx > 0) message += ", ";
            message += missing_required_fields[idx];
        }
        CECE_LOG_ERROR(message + "; skipping MEGAN3 emission update for this timestep.");
        return;
    }

    // Determine grid dimensions from the first available export field
    int nx = 0;
    int ny = 0;
    if (!export_field_names_.empty()) {
        auto first_export = ResolveExport(export_field_names_[0], export_state);
        if (first_export.data() != nullptr) {
            nx = static_cast<int>(first_export.extent(0));
            ny = static_cast<int>(first_export.extent(1));
        }
    }
    // Fallback: use temperature field dimensions
    if (nx == 0 || ny == 0) {
        nx = static_cast<int>(temp.extent(0));
        ny = static_cast<int>(temp.extent(1));
    }

    int num_cells = nx * ny;
    if (history_evolving_) {
        MeganHistoryState::RequireClock("Megan3Scheme", context.dt_seconds, context.day_of_year);
        history_state_.InitializeIfNeeded(nx, ny, lai, evolving_temperature_init_k_, hemco_megan::v3_12_1::kTemperatureHistoryK,
                                          evolving_par_direct_init_wm2_, evolving_par_diffuse_init_wm2_);
    }

    // ---- Resolve per-class AEF fields from import state ----
    // Try to find AEF_<CLASS_NAME> in import state; use default_aef_ if missing
    Kokkos::View<double**, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace> aef_grid("megan3_aef_grid", NUM_CLASSES, num_cells);
    Kokkos::deep_copy(aef_grid, 0.0);

    // Track which classes have gridded AEF fields
    bool has_aef_field[NUM_CLASSES] = {false};

    for (int c = 0; c < NUM_CLASSES; ++c) {
        if (!host_class_active_[c]) {
            continue;
        }
        std::string aef_field_name = std::string("AEF_") + CLASS_NAMES[c];
        auto aef_view = ResolveImport(aef_field_name, import_state);
        if (aef_view.data() != nullptr) {
            has_aef_field[c] = true;
            int class_idx = c;
            Kokkos::parallel_for(
                "CopyAEF_" + std::string(CLASS_NAMES[c]), Kokkos::MDRangePolicy<Kokkos::DefaultExecutionSpace, Kokkos::Rank<2>>({0, 0}, {nx, ny}),
                KOKKOS_LAMBDA(int i, int j) {
                    int cell = i + j * nx;
                    aef_grid(class_idx, cell) = aef_view(i, j, 0);
                });
        }
    }
    Kokkos::fence();

    // Fill missing AEF fields with default values
    auto d_default_aef = default_aef_;
    for (int c = 0; c < NUM_CLASSES; ++c) {
        if (host_class_active_[c] && !has_aef_field[c]) {
            int class_idx = c;
            Kokkos::parallel_for(
                "FillDefaultAEF", Kokkos::RangePolicy<Kokkos::DefaultExecutionSpace>(0, num_cells),
                KOKKOS_LAMBDA(int cell) { aef_grid(class_idx, cell) = d_default_aef(class_idx); });
        }
    }
    Kokkos::fence();

    // ---- Read soil_nox_emissions from export state for NO class ----
    auto soil_nox_view = ResolveExport("soil_nox_emissions", export_state);
    bool has_soil_nox = (soil_nox_view.data() != nullptr);
    if (!has_soil_nox && host_class_active_[static_cast<int>(EmissionClass::NO)]) {
        CECE_LOG_WARNING(
            "Megan3Scheme: soil_nox_emissions not found in export state, "
            "setting soil NO contribution to zero");
    }

    // ---- Allocate class_totals_ (NUM_CLASSES x num_cells) ----
    class_totals_ = Kokkos::View<double**, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace>("megan3_class_totals", NUM_CLASSES, num_cells);
    Kokkos::deep_copy(class_totals_, 0.0);

    // ---- Capture sub-component data for the kernel ----
    auto d_ldf = activity_calc_.coefficients_.ldf;
    auto d_ct1 = activity_calc_.coefficients_.ct1;
    auto d_cleo = activity_calc_.coefficients_.cleo;
    auto d_beta = activity_calc_.coefficients_.beta;
    auto d_anew = activity_calc_.coefficients_.anew;
    auto d_agro = activity_calc_.coefficients_.agro;
    auto d_amat = activity_calc_.coefficients_.amat;
    auto d_aold = activity_calc_.coefficients_.aold;
    auto d_bidir = activity_calc_.bidirectional_;
    auto d_class_active = class_active_;
    double gamma_co2_val = activity_calc_.gamma_co2_;
    bool enable_wind_stress = activity_calc_.enable_wind_stress_;
    bool enable_temp_stress = activity_calc_.enable_temp_stress_;

    const auto history = history_;
    const bool evolving_history = history_evolving_;
    const auto temperature_history_view = history_state_.temperature_5day;
    const auto par_direct_history_view = history_state_.par_direct_5day;
    const auto par_diffuse_history_view = history_state_.par_diffuse_5day;
    const auto lai_previous_view = history_state_.lai_12hour;
    const double fixed_temperature_history = history.temperature_k;
    const double fixed_par_history = history.par_wm2;
    const double fixed_days_between_lai = history.days_between_lai;
    const int history_doy = history_evolving_ ? context.day_of_year : history.day_of_year;

    // Standard constants (matching MeganScheme)
    constexpr double NORM_FAC = 1.0 / 1.0101081;
    constexpr double LAI_C1 = 0.49;
    constexpr double LAI_C2 = 0.2;
    constexpr double STD_TEMP = 303.0;
    constexpr double GAS_CONSTANT = 8.3144598e-3;
    constexpr double CT2_CONST = 200.0;
    constexpr double T_OPT_C1 = 313.0;
    constexpr double T_OPT_C2 = 0.6;
    constexpr double E_OPT_COEFF = 0.08;
    constexpr double WM2_TO_UMOL = 4.766;
    constexpr double PTOA_C1 = 3000.0;
    constexpr double PTOA_C2 = 99.0;
    constexpr double GP_C1 = 1.0;
    constexpr double GP_C2 = 0.0005;
    constexpr double GP_C3 = 2.46;
    constexpr double GP_C4 = 0.9;
    constexpr int NO_CLASS_IDX = static_cast<int>(EmissionClass::NO);

    bool has_lai_prev = (lai_prev.data() != nullptr);
    bool has_soil_moist = (soil_moisture.data() != nullptr);
    bool has_wind = (wind_speed.data() != nullptr);

    auto d_class_totals = class_totals_;
    int local_nx = nx;

    // ---- Main Kokkos kernel: compute active class totals ----
    Kokkos::parallel_for(
        "Megan3Kernel", Kokkos::MDRangePolicy<Kokkos::DefaultExecutionSpace, Kokkos::Rank<2>>({0, 0}, {nx, ny}), KOKKOS_LAMBDA(int i, int j) {
            double T = temp(i, j, 0);
            double L = lai(i, j, 0);
            double sc = suncos(i, j, 0);
            double pdr = par_direct(i, j, 0);
            double pdf = par_diffuse(i, j, 0);

            int cell = i + j * local_nx;

            // The speciation engine expects class totals on an amount basis and
            // applies the target-species molecular weight. Soil NO arrives from
            // BDSNP as a mass flux, so convert it before the generic speciation
            // step. Soil emissions are independent of the vegetation LAI gate.
            d_class_totals(NO_CLASS_IDX, cell) = has_soil_nox ? SoilNoMassToAmountFlux(soil_nox_view(i, j, 0)) : 0.0;

            if (L <= 0.0) {
                return;
            }

            const double T_AVG_15 = evolving_history ? temperature_history_view(i, j, 0) : fixed_temperature_history;
            const double PAR_AVG = evolving_history ? par_direct_history_view(i, j, 0) + par_diffuse_history_view(i, j, 0) : fixed_par_history;
            const int doy = history_doy;
            const double dbtwn = evolving_history ? hemco_megan::v3_12_1::kDaysBetweenLai : fixed_days_between_lai;
            const double age_temperature = evolving_history ? T_AVG_15 : (history.leaf_age_uses_history ? T_AVG_15 : T);

            double L_prev = evolving_history ? lai_previous_view(i, j, 0) : (has_lai_prev ? lai_prev(i, j, 0) : L);
            double gwet = has_soil_moist ? soil_moisture(i, j, 0) : 1.0;
            double ws = has_wind ? wind_speed(i, j, 0) : 0.0;

            // Compute shared gamma factors
            double g_lai = get_gamma_lai(L, LAI_C1, LAI_C2, false);
            double g_age = get_gamma_age(L, L_prev, dbtwn, age_temperature, 1.0, 1.0, 1.0, 1.0);
            double g_sm = get_gamma_sm(gwet, false);
            double g_par = get_gamma_par_pceea(pdr, pdf, PAR_AVG, sc, doy, WM2_TO_UMOL, PTOA_C1, PTOA_C2, GP_C1, GP_C2, GP_C3, GP_C4);

            // Compute per-class emissions
            for (int c = 0; c < NUM_CLASSES; ++c) {
                if (c == NO_CLASS_IDX || !d_class_active(c)) {
                    continue;
                }

                double ldf = d_ldf(c);
                double ct1 = d_ct1(c);
                double cleo = d_cleo(c);
                double beta = d_beta(c);
                double anew = d_anew(c);
                double agro = d_agro(c);
                double amat = d_amat(c);
                double aold = d_aold(c);
                bool bidir = d_bidir(c);

                // Per-class gamma factors
                double g_lai_c = get_gamma_lai(L, LAI_C1, LAI_C2, bidir);
                double g_age_c = get_gamma_age(L, L_prev, dbtwn, age_temperature, anew, agro, amat, aold);
                double g_t_li = get_gamma_t_li(T, beta, STD_TEMP);
                double g_t_ld = get_gamma_t_ld(T, T_AVG_15, ct1, cleo, GAS_CONSTANT, CT2_CONST, T_OPT_C1, T_OPT_C2, E_OPT_COEFF);

                // LDF partitioning: (1-LDF)*gamma_t_li + LDF*gamma_par*gamma_t_ld
                double ldf_combined = (1.0 - ldf) * g_t_li + ldf * g_par * g_t_ld;

                // Stress factors
                double g_stress = 1.0;
                if (enable_wind_stress) {
                    g_stress *= get_gamma_wind_stress(ws);
                }
                if (enable_temp_stress) {
                    g_stress *= get_gamma_temp_stress(T);
                }

                // AEF for this class and cell
                double aef = aef_grid(c, cell);

                // Combined emission for this class
                double emission = NORM_FAC * aef * g_lai_c * g_age_c * g_sm * gamma_co2_val * ldf_combined * g_stress;

                d_class_totals(c, cell) = emission;
            }
        });

    Kokkos::fence();

    // ---- Run speciation engine to convert class totals to mechanism species ----
    auto const_class_totals = Kokkos::View<const double**, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace>(class_totals_);
    speciation_engine_.Run(const_class_totals, export_state, nx, ny);

    Kokkos::fence();
    if (history_evolving_) {
        history_state_.Update(temp, par_direct, par_diffuse, lai, context.dt_seconds);
    }

    // ---- Mark all export fields as modified ----
    for (const auto& field_name : export_field_names_) {
        MarkModified(field_name, export_state);
    }
}

}  // namespace cece
