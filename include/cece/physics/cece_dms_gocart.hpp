#ifndef CECE_DMS_GOCART_HPP
#define CECE_DMS_GOCART_HPP

/**
 * @file cece_dms_gocart.hpp
 * @brief Native Kokkos header for the GOCART2G DMS emission scheme.
 *
 * Declares DmsGocartScheme, a GPU-portable replica of GOCART2G's DMSemission
 * (GOCART2G_Process.F90): Saltzman et al. (1993) Schmidt number with the SST
 * capped at 28 C and Liss & Merlivat (1986) piecewise transfer velocity, applied
 * over ocean cells (LWI == 0) to the seawater DMS climatology. The emitted
 * species is selected by an identity mapping in the shared speciation map, and
 * its molecular weight comes from the MICM mechanism file (mechanism_file /
 * speciation_file / speciation_dataset), as for sea_salt_geos12.
 *
 * Only the surface flux (GOCART's SU_emis(:,:,nDMS), kg m-2 s-1) is exported;
 * the host model applies it to its DMS tracer.
 *
 * Registered as "dms_gocart" (always compiled; no Fortran dependency).
 */

#include <string>

#include "cece/physics_scheme.hpp"

namespace cece {

/**
 * @class DmsGocartScheme
 * @brief GPU-portable Kokkos implementation of the GOCART2G DMS emission scheme.
 */
class DmsGocartScheme : public BasePhysicsScheme {
   public:
    DmsGocartScheme() = default;
    ~DmsGocartScheme() override = default;

    void Initialize(const conf::Value& config, CeceDiagnosticManager* diag_manager) override;
    void Run(CeceImportState& import_state, CeceExportState& export_state) override;

   private:
    std::string species_name_;       ///< emitted mechanism species selected by the map dataset (GOCART nDMS)
    double molecular_weight_ = 0.0;  ///< species molecular weight [g/mol] (GOCART fMassDMS)
    double scale_factor_ = 1.0;      ///< emission scale from the map's identity mapping
};

}  // namespace cece

#endif  // CECE_DMS_GOCART_HPP
