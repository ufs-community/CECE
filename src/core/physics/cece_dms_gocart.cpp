/**
 * @file cece_dms_gocart.cpp
 * @brief Native Kokkos implementation of the GOCART2G DMS emission scheme.
 *
 * Replicates DMSemission from GOCART2G_Process.F90: the ocean-to-atmosphere
 * DMS transfer is a function of surface temperature and 10-m wind speed.
 *  - Schmidt number of CO2 is assumed to be 600.
 *  - Schmidt number of DMS follows Saltzman et al. (1993), with the temperature
 *    capped at 28 C (the fit breaks down for high SST).
 *  - Transfer velocity follows Liss and Merlivat (1986).
 *  - Only ocean cells (LWI == 0) with temperature >= -20 C emit.
 *
 * GOCART evaluates the temperature at the lowest model layer (k = km, as its
 * vertical index is top-down); CECE uses level 0 of the surface import. The
 * mixing-ratio update (dms += src*cdt*grav/delp) is left to the host model, so
 * only the flux (SU_emis(:,:,nDMS)) is exported.
 *
 * Registered as "dms_gocart" (always compiled; no Fortran dependency).
 */

#include "cece/physics/cece_dms_gocart.hpp"

#include <Kokkos_Core.hpp>
#include <stdexcept>
#include <string>

#include "cece/cece_logger.hpp"
#include "cece/cece_physics_factory.hpp"
#include "cece/physics/cece_speciation_config.hpp"

namespace {

constexpr double kOcean = 0.0;  // GOCART LWI flag for ocean (LAND = 1, SEA_ICE = 2)
constexpr double kSchmidtCO2 = 600.0;

/// @brief GOCART2G DMS surface flux [kg m-2 s-1] for one ocean cell.
/// @param tmpu Surface-layer temperature [K]
/// @param w10m 10-m wind speed [m s-1]
/// @param dmso_conc Seawater DMS concentration [nmol L-1]
/// @param fmass_dms DMS molecular weight [g mol-1]
KOKKOS_INLINE_FUNCTION
double dms_gocart_flux(double tmpu, double w10m, double dmso_conc, double fmass_dms) {
    double sst = tmpu - 273.15;
    if (sst > 28.0) sst = 28.0;
    if (sst < -20.0) return 0.0;

    // Retain GOCART2G's 2764.0 constant verbatim for parity (Saltzman et al. 1993
    // reports 2674.0, which CECE's separate HEMCO-based "dms" scheme uses); the
    // golden regression in test_dms_gocart_runtime.cpp locks this value.
    double schmidt = 2764.0 - 147.12 * sst + 3.726 * (sst * sst) - 0.038 * (sst * sst * sst);
    double akw;
    if (w10m <= 3.6) {
        akw = 0.17 * w10m * Kokkos::pow(kSchmidtCO2 / schmidt, 0.667);
    } else if (w10m <= 13.0) {
        akw = (2.85 * w10m - 9.65) * Kokkos::sqrt(kSchmidtCO2 / schmidt);
    } else {
        akw = (5.90 * w10m - 49.3) * Kokkos::sqrt(kSchmidtCO2 / schmidt);
    }
    // akw is in cm hr-1 -> m s-1
    akw = akw / 100.0 / 3600.0;
    // nmol L-1 -> mol m-3 (1e-9 / 1e-3), g mol-1 -> kg mol-1
    return akw * (fmass_dms / 1000.0) * (dmso_conc * 1.0e-9 / 1.0e-3);
}

}  // namespace

namespace cece {

/// @brief Self-registration for the native GOCART2G DMS scheme.
static PhysicsRegistration<DmsGocartScheme> register_scheme("dms_gocart");

void DmsGocartScheme::Initialize(const conf::Value& config, CeceDiagnosticManager* diag_manager) {
    BasePhysicsScheme::Initialize(config, diag_manager);

    std::string mechanism_file = "data/speciation/spc_gocart.yaml";
    std::string speciation_file = "data/speciation/map_gocart.yaml";
    std::string dataset = "DMS";
    if (config["mechanism_file"].is_defined()) mechanism_file = config["mechanism_file"].as_string();
    if (config["speciation_file"].is_defined()) speciation_file = config["speciation_file"].as_string();
    if (config["speciation_dataset"].is_defined()) dataset = config["speciation_dataset"].as_string();

    // The map dataset selects the emitted species (GOCART nDMS) via an identity
    // mapping; the mechanism provides its molecular weight (GOCART fMassDMS).
    SpeciationConfigLoader loader;
    const SpeciationConfig spec = loader.Load(mechanism_file, speciation_file, dataset);
    if (spec.mappings.size() != 1 || spec.mappings.front().emission_class != EmissionClass::COUNT) {
        throw std::invalid_argument("DmsGocartScheme: dataset '" + dataset + "' must contain exactly one identity mapping (e.g. DMS: {DMS: 1.0})");
    }
    const SpeciationMapping& mapping = spec.mappings.front();
    const std::string& species_name = mapping.mechanism_species;
    scale_factor_ = mapping.scale_factor;
    for (const auto& sp : spec.species) {
        if (sp.name == species_name) {
            molecular_weight_ = sp.molecular_weight;
            break;
        }
    }

    CECE_LOG_INFO("DmsGocartScheme: Initialized species '" + species_name + "' (molecular weight " + std::to_string(molecular_weight_) +
                  " g/mol, scale " + std::to_string(scale_factor_) + ") from '" + mechanism_file + "' + '" + speciation_file + "' (dataset " +
                  dataset + "). Export field: dms_emis");
}

void DmsGocartScheme::Run(CeceImportState& import_state, CeceExportState& export_state) {
    auto tmpu = ResolveImport("tmpu", import_state);
    auto u10m = ResolveImport("u10m", import_state);
    auto v10m = ResolveImport("v10m", import_state);
    auto lwi = ResolveImport("lwi", import_state);
    auto dmso_conc = ResolveImport("dmso_conc", import_state);
    auto dms_emis = ResolveExport("dms_emis", export_state);

    if (tmpu.data() == nullptr || u10m.data() == nullptr || v10m.data() == nullptr || lwi.data() == nullptr || dmso_conc.data() == nullptr ||
        dms_emis.data() == nullptr) {
        return;
    }

    const int nx = static_cast<int>(dms_emis.extent(0));
    const int ny = static_cast<int>(dms_emis.extent(1));

    // Every field is indexed at level 0 over the export's (nx, ny); reject
    // mismatched shapes rather than reading out of bounds on the device.
    auto require_shape = [nx, ny](const auto& view, const std::string& name) {
        if (static_cast<int>(view.extent(0)) != nx || static_cast<int>(view.extent(1)) != ny || view.extent(2) < 1) {
            throw std::invalid_argument("DmsGocartScheme: field '" + name + "' has incompatible shape (expected " + std::to_string(nx) + "x" +
                                        std::to_string(ny) + "x>=1)");
        }
    };
    require_shape(tmpu, "tmpu");
    require_shape(u10m, "u10m");
    require_shape(v10m, "v10m");
    require_shape(lwi, "lwi");
    require_shape(dmso_conc, "dmso_conc");
    require_shape(dms_emis, "dms_emis");

    const double fmass_dms = molecular_weight_;
    const double scale = scale_factor_;

    Kokkos::parallel_for(
        "DmsGocartKernel", Kokkos::MDRangePolicy<Kokkos::DefaultExecutionSpace, Kokkos::Rank<2>>({0, 0}, {nx, ny}), KOKKOS_LAMBDA(int i, int j) {
            // GOCART assigns (not accumulates) SU_emis, with zero outside the ocean.
            double src = 0.0;
            if (lwi(i, j, 0) == kOcean) {
                double w10m = Kokkos::sqrt(u10m(i, j, 0) * u10m(i, j, 0) + v10m(i, j, 0) * v10m(i, j, 0));
                src = scale * dms_gocart_flux(tmpu(i, j, 0), w10m, dmso_conc(i, j, 0), fmass_dms);
            }
            dms_emis(i, j, 0) = src;
        });
    Kokkos::fence();
    MarkModified("dms_emis", export_state);
}

}  // namespace cece
