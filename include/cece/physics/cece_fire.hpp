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
    /// Target species name.
    std::string name;
    /// Molecular weight in grams per mole, if supplied.
    std::optional<double> molecular_weight_g_mol;
};

/// Mapping of one bulk source to a target, optionally composition-specific.
struct FireTypedMapping {
    /// Bulk species used by the mapping.
    FireBulkSpecies source_species;
    /// Target mechanism species name.
    std::string target_species;
    /// Quantity basis for this mapping.
    FireMappingBasis basis;
    /// Mapping coefficient.
    double factor;
    /// Unit of the mapped output.
    std::string output_unit;
    /// Optional composition constraint for the mapping.
    std::optional<FireProfileIdentity> composition_profile;
};

/// Factors required for non-mass quantity conversions.
struct FireConversionFactors {
    /// Source molecular weights in grams per mole.
    std::map<FireBulkSpecies, double> source_molecular_weights_g_mol;
    /// Target molecular weights in grams per mole.
    std::map<std::string, double> target_molecular_weights_g_mol;
    /// Carbon numbers by bulk source species.
    std::map<FireBulkSpecies, double> source_carbon_numbers;
    /// Carbon numbers by target species.
    std::map<std::string, double> target_carbon_numbers;
    /// Target-specific aerosol conversion factors.
    std::map<std::string, double> aerosol_factors;
};

/// Declared NOx reference basis and NO/NO2 partition.
struct FireNoxPartition {
    /// Reference basis for bulk NOx.
    FireNoxReferenceBasis reference_basis;
    /// Fraction assigned to NO.
    double no_mass_fraction;
    /// Fraction assigned to NO2.
    double no2_mass_fraction;
    /// Target species receiving NO.
    std::string no_target_species;
    /// Target species receiving NO2.
    std::string no2_target_species;
    /// Basis used to interpret the partition fractions.
    FireNoxPartitionBasis partition_basis = FireNoxPartitionBasis::Mass;
};

/// Organic-carbon conversion policy and organic-matter multiplier.
struct FireOcOmPolicy {
    /// Organic-carbon conversion policy.
    FireOcOmPolicyKind kind;
    /// Organic-matter mass per unit organic-carbon mass.
    double om_per_oc;
};

/// Disposition and explanation for a bulk source species.
struct FireSourceDisposition {
    /// Treatment of the source species.
    FireSourceDispositionKind kind;
    /// Explanation of the disposition.
    std::string reason;
};

/// Relative and absolute budget tolerances declared by a target profile.
struct FireBudgetTolerances {
    /// Relative budget tolerance.
    double relative;
    /// Absolute budget tolerance.
    double absolute;
};

/// Hash-pinned chemistry mappings and metadata for a target mechanism.
struct FireTargetProfile {
    /// Identity and provenance.
    FireProfileIdentity identity;
    /// Target mechanism identifier.
    std::string target_id;
    /// Target mechanism version.
    std::string target_version;
    /// Whether the profile is eligible for production use.
    bool production_eligible;
    /// Interpretation of the mapping coefficients.
    FireMappingFactorSemantics mapping_factor_semantics = FireMappingFactorSemantics::Partition;
    /// Asset names and their SHA-256 digests.
    std::map<std::string, std::string> asset_hashes;
    /// Species defined by the target mechanism.
    std::vector<FireTargetSpecies> mechanism_species;
    /// Bulk-to-target mappings.
    std::vector<FireTypedMapping> mappings;
    /// Factors for non-mass quantity conversions.
    FireConversionFactors conversion_factors;
    /// Optional NOx partition.
    std::optional<FireNoxPartition> nox_partition;
    /// Organic-carbon to organic-matter policy.
    FireOcOmPolicy oc_om_policy;
    /// Declared treatment of each bulk species.
    std::map<FireBulkSpecies, FireSourceDisposition> dispositions;
    /// Allowed budget differences.
    FireBudgetTolerances budget_tolerances;
};

/// Target species name and its mapped quantity unit.
struct FireMappedField {
    /// Target mechanism species name.
    std::string target_species;
    /// Unit of the field or output quantity.
    std::string unit;
};

/// Aggregate mapped output quantity for one target and unit.
struct FireMappedQuantityBudget {
    /// Target mechanism species name.
    std::string target_species;
    /// Unit of the field or output quantity.
    std::string unit;
    /// Aggregate mapped output quantity.
    double output_quantity;
};

/// Component-resolved mapped quantities and their target budgets.
struct FireMappedInventory {
    /// Source inventory identity and provenance.
    FireInputIdentity source_identity;
    /// Identity of the applied target profile.
    FireProfileIdentity target_profile_identity;
    /// Component identifiers in storage order.
    std::vector<std::string> component_ids;
    /// Profiles keyed by component identifier.
    std::map<std::string, FireComponentProfile> component_profiles;
    /// Output field descriptors in storage order.
    std::vector<FireMappedField> fields;
    /// Mapped values in component, target field, cell order, in each field's unit.
    std::vector<double> values;
    /// Aggregate budgets for mapped targets.
    std::vector<FireMappedQuantityBudget> budgets;
    /// Component identifiers without composition profiles.
    std::vector<std::string> unprofiled_component_ids;
};

/// Already-speciated product mass for a particular target mechanism.
struct FireTargetSpecificInventory {
    /// Source inventory identity and provenance.
    FireInputIdentity source_identity;
    /// Target mechanism identifier.
    std::string target_id;
    /// Target mechanism version.
    std::string target_version;
    /// Output field descriptors in storage order.
    std::vector<FireMappedField> fields;
    /// Extensive mass in kilograms in target field, cell order.
    std::vector<double> mass_kg;
};

/// Fire physics scheme consuming staged inventories and exporting surface flux.
class FireScheme final : public BasePhysicsScheme {
   public:
    /// Initialize scheme options and diagnostic declarations.
    /// @param config Configuration for the operation.
    /// @param diag_manager Diagnostic manager for the scheme.
    void Initialize(const conf::Value& config, CeceDiagnosticManager* diag_manager) override;
    /// Attach the initialized component's runtime adapter and cutoff policy.
    /// @param adapter Initialized runtime adapter.
    /// @param config Configuration for the operation.
    void ConfigureRuntime(FireRuntimeAdapter& adapter, const FireConfig& config);
    /// Prepare and stage the inventory for a clock interval.
    /// @param context Clock and timing context for the step.
    void PrepareStep(const PhysicsStepContext& context) override;
    /// Commit the successfully exported interval.
    void CommitStep() override;
    /// Abort a prepared interval without advancing its watermark.
    void AbortStep() noexcept override;
    /// Map the staged inventory and write surface fluxes.
    /// @param import_state Component input state.
    /// @param export_state Component output state.
    void Run(CeceImportState& import_state, CeceExportState& export_state) override;

    /// Return mapped export field names and requested native diagnostics.
    /// @return The names of mapped and diagnostic export fields.
    std::vector<std::string> ExportFieldNames() const;
    /// Stage an owned bulk inventory for the next run.
    /// @param inventory Bulk inventory to stage.
    void StageBulkInventory(FireBulkInventory inventory);
    /// Stage an owned target-specific inventory for the next run.
    /// @param inventory Target-specific inventory to stage.
    void StageTargetSpecificInventory(FireTargetSpecificInventory inventory);
    /// Borrow a bulk inventory until it is consumed or discarded.
    /// @param inventory Bulk inventory to borrow.
    void StageBorrowedBulkInventory(const FireBulkInventory& inventory);
    /// Borrow a target-specific inventory until it is consumed or discarded.
    /// @param inventory Target-specific inventory to borrow.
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
 * @param path Path to the target profile.
 * @param expected_target_id Expected target mechanism identifier.
 * @param expected_target_version Expected target mechanism version.
 * @return The loaded target profile.
 */
FireTargetProfile LoadFireTargetProfile(const std::string& path, const std::string& expected_target_id, const std::string& expected_target_version);

/// Map required bulk species to target quantities while retaining provenance.
/// @param inventory Bulk inventory to map.
/// @param profile Target profile used for mapping.
/// @param required_species Bulk species required for mapping.
/// @return Mapped quantities and budgets.
FireMappedInventory MapFireBulkInventory(const FireBulkInventory& inventory, const FireTargetProfile& profile,
                                         const std::vector<FireBulkSpecies>& required_species);

}  // namespace cece
