// SPDX-License-Identifier: Apache-2.0
/** @file cece_fire.hpp
 * @brief Fire physics scheme, chemistry profiles, and mapping.
 */
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "cece/cece_fire_input.hpp"
#include "cece/physics_scheme.hpp"

namespace cece {

class FireRuntimeAdapter;
struct FireConfig;

/// Quantity basis used by a mapping from a bulk species.
enum class FireMappingBasis { Mass, Molar, CarbonMolar, Number };
/// Whether mapping factors form a partition or independent coefficients.
enum class FireMappingFactorSemantics { Partition, IndependentCoefficients };
/// Treatment of a source species by a target profile.
enum class FireSourceDispositionKind { Mapped, DiagnosticOnly, Excluded };
/// Policy for converting organic carbon to organic matter.
enum class FireOcOmPolicyKind { PreserveOc, ConvertWithFactor };
/// Basis on which the NOx partition is specified.
enum class FireNoxPartitionBasis { Mass, MolarEquivalent };

/// Target mechanism species and optional molecular weight.
struct FireTargetSpecies {
    std::string name;
    std::optional<double> molecular_weight_g_mol;
};

/// Mapping of one bulk source to a target, optionally composition-specific.
struct FireTypedMapping {
    FireBulkSpecies source_species;
    std::string target_species;
    FireMappingBasis basis;
    double factor;
    std::string output_unit;
    std::optional<FireProfileIdentity> composition_profile;
};

/// Factors required for non-mass quantity conversions.
struct FireConversionFactors {
    std::map<FireBulkSpecies, double> source_molecular_weights_g_mol;
    std::map<std::string, double> target_molecular_weights_g_mol;
    std::map<FireBulkSpecies, double> source_carbon_numbers;
    std::map<std::string, double> target_carbon_numbers;
    std::map<std::string, double> aerosol_factors;
};

/// Declared NOx reference basis and NO/NO2 partition.
struct FireNoxPartition {
    FireNoxReferenceBasis reference_basis;
    double no_mass_fraction;
    double no2_mass_fraction;
    std::string no_target_species;
    std::string no2_target_species;
    FireNoxPartitionBasis partition_basis = FireNoxPartitionBasis::Mass;
};

/// Organic-carbon conversion policy and organic-matter multiplier.
struct FireOcOmPolicy {
    FireOcOmPolicyKind kind;
    double om_per_oc;
};

/// Disposition and explanation for a bulk source species.
struct FireSourceDisposition {
    FireSourceDispositionKind kind;
    std::string reason;
};

/// Relative and absolute budget tolerances declared by a target profile.
struct FireBudgetTolerances {
    double relative;
    double absolute;
};

/// Hash-pinned chemistry mappings and metadata for a target mechanism.
struct FireTargetProfile {
    FireProfileIdentity identity;
    std::string target_id;
    std::string target_version;
    bool production_eligible;
    FireMappingFactorSemantics mapping_factor_semantics = FireMappingFactorSemantics::Partition;
    std::map<std::string, std::string> asset_hashes;
    std::vector<FireTargetSpecies> mechanism_species;
    std::vector<FireTypedMapping> mappings;
    FireConversionFactors conversion_factors;
    std::optional<FireNoxPartition> nox_partition;
    FireOcOmPolicy oc_om_policy;
    std::map<FireBulkSpecies, FireSourceDisposition> dispositions;
    FireBudgetTolerances budget_tolerances;
};

/// Target species name and its mapped quantity unit.
struct FireMappedField {
    std::string target_species;
    std::string unit;
};

/// Aggregate mapped output quantity for one target and unit.
struct FireMappedQuantityBudget {
    std::string target_species;
    std::string unit;
    double output_quantity;
};

/// Component-resolved mapped quantities and their target budgets.
struct FireMappedInventory {
    FireInputIdentity source_identity;
    FireProfileIdentity target_profile_identity;
    std::vector<std::string> component_ids;
    std::map<std::string, FireComponentProfile> component_profiles;
    std::vector<FireMappedField> fields;
    // Component, target field, cell order; each field retains its declared unit.
    std::vector<double> values;
    std::vector<FireMappedQuantityBudget> budgets;
    std::vector<std::string> unprofiled_component_ids;
};

/// Already-speciated product mass for a particular target mechanism.
struct FireTargetSpecificInventory {
    FireInputIdentity source_identity;
    std::string target_id;
    std::string target_version;
    std::vector<FireMappedField> fields;
    // Target field, cell order. Values are extensive masses in kilograms.
    std::vector<double> mass_kg;
};

/// Fire physics scheme consuming staged inventories and exporting surface flux.
class FireScheme final : public BasePhysicsScheme {
   public:
    /// Initialize scheme options and diagnostic declarations.
    void Initialize(const conf::Value& config, CeceDiagnosticManager* diag_manager) override;
    /// Attach the initialized component's runtime adapter and cutoff policy.
    void ConfigureRuntime(FireRuntimeAdapter& adapter, const FireConfig& config);
    /// Prepare and stage the inventory for a clock interval.
    void PrepareStep(const PhysicsStepContext& context) override;
    /// Commit the successfully exported interval.
    void CommitStep() override;
    /// Abort a prepared interval without advancing its watermark.
    void AbortStep() noexcept override;
    /// Map the staged inventory and write surface fluxes.
    void Run(CeceImportState& import_state, CeceExportState& export_state) override;

    /// Return mapped export field names and requested native diagnostics.
    std::vector<std::string> ExportFieldNames() const;
    /// Stage an owned bulk inventory for the next run.
    void StageBulkInventory(FireBulkInventory inventory);
    /// Stage an owned target-specific inventory for the next run.
    void StageTargetSpecificInventory(FireTargetSpecificInventory inventory);
    /// Borrow a bulk inventory until it is consumed or discarded.
    void StageBorrowedBulkInventory(const FireBulkInventory& inventory);
    /// Borrow a target-specific inventory until it is consumed or discarded.
    void StageBorrowedTargetSpecificInventory(const FireTargetSpecificInventory& inventory);
    /// Discard any staged inventory without consuming it.
    void DiscardStagedInventory() noexcept;
    /// Release staged inventories and detach the runtime adapter.
    void Finalize() override;

   private:
    void ExportMassFlux(const FireInputIdentity& identity, const std::vector<FireMappedField>& fields, const std::vector<double>& mass_kg,
                        CeceExportState& export_state);

    std::string target_id_;
    std::string target_version_;
    std::optional<FireTargetProfile> profile_;
    std::vector<FireBulkSpecies> requested_species_;
    std::vector<FireBulkSpecies> native_diagnostic_species_;
    std::optional<FireBulkInventory> staged_bulk_;
    std::optional<FireTargetSpecificInventory> staged_target_specific_;
    const FireBulkInventory* staged_bulk_view_ = nullptr;
    const FireTargetSpecificInventory* staged_target_specific_view_ = nullptr;
    FireRuntimeAdapter* runtime_adapter_ = nullptr;
    std::optional<FireCutoffMode> cutoff_mode_;
    std::optional<FireUtcTime> availability_cutoff_;
    std::int64_t last_committed_elapsed_seconds_ = 0;
    std::int64_t pending_elapsed_seconds_ = 0;
    bool interval_pending_ = false;
};

/**
 * Driver-provided loader for a hash-pinned target profile.
 *
 * This loader verifies every referenced asset's bytes but deliberately accepts
 * only test-only profiles. Scientific certification and production eligibility
 * require the separate reviewed asset registry and remain unavailable here.
 */
FireTargetProfile LoadFireTargetProfile(const std::string& path, const std::string& expected_target_id, const std::string& expected_target_version);

/// Map required bulk species to target quantities while retaining provenance.
FireMappedInventory MapFireBulkInventory(const FireBulkInventory& inventory, const FireTargetProfile& profile,
                                         const std::vector<FireBulkSpecies>& required_species);

}  // namespace cece
