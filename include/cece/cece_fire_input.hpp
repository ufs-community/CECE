// SPDX-License-Identifier: Apache-2.0
/** @file cece_fire_input.hpp
 * @brief Fire product identities, inventories, decoding, and allocation.
 */
#pragma once

#include <array>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kokkos {
class HostSpace;
}
namespace axis::solver {
template <class MemorySpace>
class InterpolationMatrix;
enum class NormType : std::uint8_t;
}  // namespace axis::solver

namespace cece {

struct FireTargetSpecificInventory;

/** UTC timestamp with second precision. */
class FireUtcTime {
   public:
    /// Parse an ISO 8601 UTC timestamp.
    explicit FireUtcTime(std::string_view utc);
    /// Construct a timestamp from seconds since the Unix epoch.
    static FireUtcTime FromEpochSeconds(std::int64_t epoch_seconds);
    auto operator<=>(const FireUtcTime&) const = default;
    /// Return seconds since the Unix epoch.
    std::int64_t EpochSeconds() const;
    /// Format the timestamp in UTC.
    std::string ToString() const;

   private:
    explicit FireUtcTime(std::chrono::sys_seconds value) : value_(value) {}
    std::chrono::sys_seconds value_;
};

/// Policy for the latest permitted source availability time.
enum class FireCutoffMode { Unspecified, Fixed, HostSupplied };
/// Product ingestion or future FRP derivation.
enum class FireInputMode { Product, DeriveFrp };
/// Provider of prepared files or coupled host fields.
enum class FireInputProvider { Prepared, Coupled };
/// Temporal allocation of source interval mass.
enum class FireTimeAllocation { Uniform, SourceResolved, Profile };
/// Time basis used by a temporal allocation profile.
enum class FireTemporalProfileTimeBasis { Utc, LocalSolar };

/// Convention used by grid longitudes in degrees.
enum class FireLongitudeConvention { Unspecified, Minus180To180, ZeroTo360 };
/// Geometry used to compute grid cell areas.
enum class FireGridAreaModel { ConstantLatitudeEdges, GreatCircleEdges };

/// Grid coordinates, cell bounds, areas, and identity.
struct FireGridDefinition {
    std::string grid_id;
    std::string grid_sha256;
    std::size_t nx = 0;
    std::size_t ny = 0;
    std::vector<double> longitude_deg;
    std::vector<double> latitude_deg;
    std::vector<std::array<double, 4>> longitude_bounds_deg;
    std::vector<std::array<double, 4>> latitude_bounds_deg;
    std::vector<double> area_m2;
    std::string crs;
    FireLongitudeConvention longitude_convention = FireLongitudeConvention::Unspecified;
};

/// Versioned, content-hashed identity of a fire profile.
struct FireProfileIdentity {
    std::string id;
    std::string version;
    std::string content_sha256;
    bool operator==(const FireProfileIdentity&) const = default;
};

/// Constant temporal weight over a half-open offset interval.
struct FireTemporalWeightSegment {
    std::int64_t start_offset_seconds;
    std::int64_t end_offset_seconds;
    double weight_per_second;
};

/// Profile describing how source mass is allocated in time.
struct FireTemporalAllocationProfile {
    FireProfileIdentity identity;
    FireTemporalProfileTimeBasis time_basis = FireTemporalProfileTimeBasis::Utc;
    std::int64_t source_cadence_seconds = 0;
    std::vector<FireTemporalWeightSegment> segments;
};

/// Driver-provided file loader for a temporal allocation profile.
FireTemporalAllocationProfile LoadFireTemporalAllocationProfile(const std::string& path);

/// Validated, immutable fire grid.
class FireGrid {
   public:
    /// Validate and retain a grid definition.
    explicit FireGrid(FireGridDefinition definition);
    FireGrid(const FireGrid&) = default;
    FireGrid& operator=(const FireGrid&) = delete;
    FireGrid(FireGrid&&) = default;
    FireGrid& operator=(FireGrid&&) = delete;
    ~FireGrid() = default;
    /// Return the validated definition.
    const FireGridDefinition& Definition() const;
    /// Return the number of grid cells.
    std::size_t CellCount() const;

   private:
    FireGridDefinition definition_;
};

/// Construct a rectilinear grid from coordinate centers and an area model.
std::shared_ptr<const FireGrid> MakeRectilinearFireGrid(int nx, int ny, const std::vector<double>& longitude_deg,
                                                        const std::vector<double>& latitude_deg,
                                                        FireGridAreaModel area_model = FireGridAreaModel::ConstantLatitudeEdges);
/// Compute the spherical area in square meters of a four-corner polygon.
double FireGreatCirclePolygonArea(const std::array<double, 4>& longitude_deg, const std::array<double, 4>& latitude_deg);

/** Approximate pixel areas using a local spherical Jacobian of swath centers.
 * This is not polygon overlap or a certified VIIRS footprint; deleted pixels
 * receive zero area.
 */
std::vector<double> FireApproximateSwathPixelAreas(std::size_t nx, std::size_t ny, const std::vector<double>& longitude_deg,
                                                   const std::vector<double>& latitude_deg, const std::vector<std::uint8_t>& deleted);

/// Source, availability, time interval, and grid provenance.
struct FireIdentityMetadata {
    int schema_version = 0;
    std::string source_id;
    std::string product_version;
    std::string algorithm_version;
    std::string delivery_id;
    std::string content_sha256;
    FireUtcTime interval_start;
    FireUtcTime interval_end;
    FireUtcTime acquired_at;
    FireUtcTime available_at;
    FireUtcTime availability_cutoff;
    FireCutoffMode cutoff_mode = FireCutoffMode::Unspecified;
    std::shared_ptr<const FireGrid> grid_definition;
};

/// Validated provenance and optional temporal profile of an inventory.
class FireInputIdentity {
   public:
    /// Construct an identity from source metadata and an optional profile.
    explicit FireInputIdentity(FireIdentityMetadata metadata, std::optional<FireProfileIdentity> applied_temporal_profile = std::nullopt);
    /// Return source metadata.
    const FireIdentityMetadata& Metadata() const;
    /// Return the applied temporal profile identity, if present.
    const std::optional<FireProfileIdentity>& AppliedTemporalProfile() const;
    /// Return the source interval duration in seconds.
    std::int64_t DurationSeconds() const;
    /// Return the observation age at the availability cutoff in seconds.
    std::int64_t ObservationAgeSeconds() const;

   private:
    FireIdentityMetadata metadata_;
    std::optional<FireProfileIdentity> applied_temporal_profile_;
};

/// Canonical bulk species carried by supported fire products.
enum class FireBulkSpecies { CO2, CO, CH4, PM25, TPM, SO2, OC, BC, NOX, NH3, VOC };
/// Canonical species in inventory order.
inline constexpr std::array kFireBulkSpecies = {FireBulkSpecies::CO2, FireBulkSpecies::CO,  FireBulkSpecies::CH4, FireBulkSpecies::PM25,
                                                FireBulkSpecies::TPM, FireBulkSpecies::SO2, FireBulkSpecies::OC,  FireBulkSpecies::BC,
                                                FireBulkSpecies::NOX, FireBulkSpecies::NH3, FireBulkSpecies::VOC};
/// Provenance or availability state of an inventory value.
enum class FireQualityState { Unknown, Observed, Reconstructed, ValidZero, Unavailable };
/// Molecular reference basis for bulk NOx.
enum class FireNoxReferenceBasis { Unspecified, NO, NO2 };

/// Parse a canonical bulk species name.
FireBulkSpecies FireSpeciesFromName(std::string_view name);
/// Return the canonical name of a bulk species.
std::string_view FireSpeciesName(FireBulkSpecies species);

/// Biome and composition identities attached to a component.
struct FireComponentProfile {
    FireProfileIdentity biome;
    FireProfileIdentity composition;
};

/// Definitions describing overlap among particulate species.
struct FireParticulateOverlap {
    FireProfileIdentity definition;
    std::map<FireBulkSpecies, std::string> pool_definitions;
};

/// Component-resolved bulk masses, quality, coverage, and provenance.
struct FireBulkInventoryData {
    FireInputIdentity identity;
    std::vector<FireBulkSpecies> species;
    std::vector<std::string> component_ids;
    std::map<std::string, FireComponentProfile> component_profiles;
    // Component, species, cell order; retain components until their coefficients apply.
    std::vector<double> mass_kg;
    std::vector<FireQualityState> quality_state;
    std::vector<double> coverage_fraction;
    std::vector<std::string> accepted_source_sha256;
    std::optional<FireNoxReferenceBasis> nox_reference_basis;
    std::optional<FireProfileIdentity> voc_profile;
    std::optional<FireParticulateOverlap> particulate_overlap;
    std::optional<std::vector<double>> fre_mj;
    std::optional<std::vector<double>> dry_matter_kg;
    std::vector<std::string> unprofiled_component_ids;
    // Product-basis diagnostics are never valid chemistry-mapping inputs.
    std::vector<FireBulkSpecies> native_diagnostic_species;
};

/// Validated immutable bulk inventory.
class FireBulkInventory {
   public:
    /// Validate and retain bulk inventory data.
    explicit FireBulkInventory(FireBulkInventoryData data);
    /// Return the underlying validated data.
    const FireBulkInventoryData& Data() const;
    /// Return a component's mass in kilograms for one species and cell.
    double ComponentMassKg(std::size_t component, FireBulkSpecies species, std::size_t cell) const;
    /// Return total mass in kilograms across components for one species and cell.
    double BulkMassKg(FireBulkSpecies species, std::size_t cell) const;
    /// Return total mass in kilograms for a species across the inventory.
    double SpeciesBudgetKg(FireBulkSpecies species) const;

   private:
    FireBulkInventoryData data_;
};

/// Experimental IGBP class grid and its source identity.
struct FireIgbpGrid {
    std::string source_grid_sha256;
    FireProfileIdentity identity;
    std::vector<int> classes;
};

/// Candidate RAVE biome classes.
enum class FireRaveBiome { Forest, Shrubland, Savanna, Grassland, Cropland };

/// Candidate crosswalk for verified VIIRS IGBP17 input, not a deployed RAVE map.
FireRaveBiome FireRaveBiomeFromViirsIgbp17(int category);

/** Split a product into experimental IGBP-based components.
 * Profiles are ordered forest, grassland/savanna, cropland. IGBP17 water cells
 * require zero mass for every selected species and receive no component.
 */
FireBulkInventory SplitFireProductByIgbp(const FireBulkInventory& inventory, const FireIgbpGrid& igbp,
                                         const std::array<FireComponentProfile, 3>& profiles);

/// Physical interpretation of source product values.
enum class FireProductQuantityKind { IntervalMass, MeanRate, Flux };
/// Whether a species is available in the source product.
enum class FireProductSpeciesAvailability { Available, Unavailable };
/// Whether source fields are bulk or already target-specific.
enum class FireProductChemistryState { Bulk, TargetSpecific };
/// Whether product scaling has been applied.
enum class FireProductScalingKind { Unscaled, Applied };
/// Interpretation of fill-valued product cells.
enum class FireProductFillPolicy { Unavailable, AssumeZero };

/// Product identity and common input provenance.
struct FireProductIdentity {
    std::string product_id;
    std::string version;
    std::string variant;
    FireInputIdentity common_identity;
};

/// Quantity kind and units of a product field.
struct FireProductQuantitySemantics {
    FireProductQuantityKind kind;
    std::string units;
};

/// Target mechanism identity for an already-speciated product.
struct FireProductTargetIdentity {
    std::string id;
    std::string version;
};

/// Scaling state and identity of the applied profile, if any.
struct FireProductScalingState {
    FireProductScalingKind kind = FireProductScalingKind::Unscaled;
    std::optional<FireProfileIdentity> profile;
};

/// Optional source diagnostics retained alongside emissions.
struct FireProductDiagnostics {
    std::optional<std::vector<double>> frp_mw;
    std::optional<std::vector<double>> fre_mj;
    std::optional<std::vector<double>> dry_matter_kg;
};

/// Name and unit of a target-specific product field.
struct FireProductTargetField {
    std::string target_species;
    std::string unit;
};

/// Decoded product fields, normalized masses, and provenance for an interval.
struct FireProductEmissionsIntervalData {
    /// Initialize an interval with its product identity.
    explicit FireProductEmissionsIntervalData(FireProductIdentity identity) : product_identity(std::move(identity)) {}

    FireProductIdentity product_identity;
    std::vector<FireBulkSpecies> species;
    std::map<FireBulkSpecies, FireProductSpeciesAvailability> species_availability;
    std::map<FireBulkSpecies, FireProductQuantitySemantics> quantity_semantics;
    // Product species, cell order, retaining the original declared units.
    std::vector<double> source_values;
    // Product species, cell order, normalized to kg/cell/interval.
    std::vector<double> mass_kg;
    std::vector<FireQualityState> quality_state;
    std::vector<double> coverage_fraction;
    FireProductDiagnostics optional_diagnostics;
    FireProductChemistryState chemistry_state = FireProductChemistryState::Bulk;
    std::optional<FireProductTargetIdentity> target_identity;
    std::vector<FireProductTargetField> target_fields;
    // Target field, cell order, extensive masses in kg.
    std::vector<double> target_mass_kg;
    FireProductScalingState scaling_state;
    FireProductFillPolicy fill_policy = FireProductFillPolicy::Unavailable;
};

/// Validated decoded product emissions for one interval.
class FireProductEmissionsInterval {
   public:
    /// Validate and retain interval data.
    explicit FireProductEmissionsInterval(FireProductEmissionsIntervalData data);
    /// Return the validated interval data.
    const FireProductEmissionsIntervalData& Data() const;
    /// Return normalized bulk masses in kilograms.
    const std::vector<double>& MassKg() const;
    /// Reject missing or unavailable required species.
    void RequireSpecies(const std::vector<FireBulkSpecies>& species) const;
    /// Validate scaling against the requested profile.
    void ValidateScaling(const std::optional<FireProfileIdentity>& requested_profile) const;
    /// Extract target-specific fields for the requested mechanism.
    FireTargetSpecificInventory ToTargetSpecificInventory(std::string_view target_id, std::string_view target_version) const;

   private:
    FireProductEmissionsIntervalData data_;
};

/// Metadata to include in a normalized product file.
struct FireNormalizedProductWriteOptions {
    std::string source_id;
    std::string time_allocation;
    std::optional<FireProfileIdentity> time_profile;
};

/// Write a normalized product interval to a file.
void WriteNormalizedFireProductFile(const FireProductEmissionsInterval& product, const FireNormalizedProductWriteOptions& options,
                                    const std::string& path);

/// Rectangular product-grid window to decode.
struct FireProductDecodeWindow {
    std::size_t x_start = 0;
    std::size_t y_start = 0;
    std::size_t width = 0;
    std::size_t height = 0;
};

/// Scaling, spatial window, cutoff, and fill-policy options for decoding.
struct FireProductDecodeOptions {
    FireProductScalingKind scaling = FireProductScalingKind::Unscaled;
    std::optional<FireProductDecodeWindow> window;
    std::optional<FireUtcTime> availability_cutoff;
    FireCutoffMode cutoff_mode = FireCutoffMode::Fixed;
    FireProductFillPolicy fill_policy = FireProductFillPolicy::Unavailable;
};

/// Decode a supported RAVE product file.
FireProductEmissionsInterval DecodeRaveProductFile(const std::string& path, const FireProductDecodeOptions& options = {});
/// Decode a supported GBBEPx product file.
FireProductEmissionsInterval DecodeGbbepxProductFile(const std::string& path, const FireProductDecodeOptions& options = {});

/// Reject overlapping intervals for the same product.
void ValidateFireProductIntervalSet(const std::vector<std::reference_wrapper<const FireProductEmissionsInterval>>& intervals);

/// Compute the SHA-256 digest of an in-memory byte sequence.
std::string FireContentSha256(std::string_view bytes);
/// Driver-provided bounded file checksum.
std::string FireFileSha256(const std::string& path);

/// Configuration identities contributing to a provider cache key.
struct FireCacheContext {
    FireInputMode mode;
    FireProfileIdentity quality_rules;
    std::optional<FireProfileIdentity> scientific_profile;
    std::optional<FireProfileIdentity> scaling_profile;
    FireProfileIdentity target_profile;
    std::optional<std::string> source_manifest_sha256;
    std::optional<std::string> cutoff_schedule_sha256;
    std::optional<FireTimeAllocation> product_time_allocation;
    std::optional<FireProfileIdentity> product_time_profile;
};

/// Logical bounds on provider slots and interval contents.
struct FireProviderLimits {
    std::size_t slots;
    std::size_t cells_per_interval;
    std::size_t components_per_interval;
    std::size_t metadata_bytes_per_interval;
};

/// Run and revision identity used for replay protection.
struct FireRevisionIdentity {
    std::string run;
    std::string revision;
    bool operator==(const FireRevisionIdentity&) const = default;
};

/// Lifecycle state of a provider slot.
enum class FireIntervalState { Ready, Rejected, Consumed, Evicted };

/// Lifecycle state and provenance of a provider slot.
struct FireIntervalStatus {
    FireIntervalState state = FireIntervalState::Evicted;
    std::string cache_identity;
    std::string rejection_reason;
    std::optional<FireUtcTime> interval_start;
    std::optional<FireUtcTime> interval_end;
    std::optional<FireUtcTime> availability_cutoff;
};

/// Committed provider watermark for restart and replay protection.
struct FireProviderCheckpoint {
    FireRevisionIdentity identity;
    std::optional<FireUtcTime> committed_end;
    std::optional<FireUtcTime> committed_cutoff;
};

/**
 * Host-side, rank-local normalized-input window, with fixed logical bounds.
 * The decoder/host must bind inventory values to the supplied payload bytes.
 * Borrowed Ready() references expire on restage, Consume() or Evict().
 * Call Consume() only after output succeeds; persist Checkpoint() with that
 * output and restore it on restart to retain replay protection.
 * This class is not thread-safe.
 */
class FireIntervalProvider {
   public:
    /// Construct a bounded provider, optionally restoring its checkpoint.
    FireIntervalProvider(FireInputProvider provider, FireProviderLimits limits, FireRevisionIdentity identity,
                         std::optional<FireProviderCheckpoint> checkpoint = std::nullopt);
    FireIntervalProvider(const FireIntervalProvider&) = delete;
    FireIntervalProvider& operator=(const FireIntervalProvider&) = delete;
    ~FireIntervalProvider() = default;
    /// Stage a normalized file payload; paths never refer to raw archives.
    void StagePrepared(std::size_t slot, FireBulkInventory inventory, const FireCacheContext& context, const std::string& path);
    /// Stage a coupled payload and its decoded inventory.
    void StageCoupled(std::size_t slot, FireBulkInventory inventory, const FireCacheContext& context, std::string_view bytes);
    /// Borrow the ready inventory in a slot.
    const FireBulkInventory& Ready(std::size_t slot) const;
    /// Return the status of a slot.
    const FireIntervalStatus& Status(std::size_t slot) const;
    /// Commit consumption of the expected cache identity.
    void Consume(std::size_t slot, std::string_view expected_cache_identity);
    /// Evict a slot and its inventory.
    void Evict(std::size_t slot);
    /// Return the number of bounded slots.
    std::size_t SlotCount() const;
    /// Return the committed watermark for restart.
    FireProviderCheckpoint Checkpoint() const;

   private:
    struct Slot {
        FireIntervalStatus status;
        std::optional<FireBulkInventory> inventory;
    };
    void Stage(std::size_t slot, FireBulkInventory inventory, const FireCacheContext& context, FireInputProvider source,
               const std::function<std::string()>& content_sha256);
    std::string CacheIdentity(const FireBulkInventory& inventory, const FireCacheContext& context) const;
    void ValidateForward(const FireIdentityMetadata& metadata) const;
    FireInputProvider provider_;
    FireProviderLimits limits_;
    FireProviderCheckpoint checkpoint_;
    std::vector<Slot> slots_;
};

/// Mass conservation budget in kilograms for a species or component.
struct FireMassBudgetKg {
    FireBulkSpecies species;
    std::optional<std::string> component_id;
    double input_kg;
    double supported_input_kg;
    double output_kg;
};

/// Energy conservation budget in megajoules.
struct FireEnergyBudgetMj {
    double input_mj;
    double supported_input_mj;
    double output_mj;
};

/// Dry-matter conservation budget in kilograms.
struct FireDryMatterBudgetKg {
    double input_kg;
    double supported_input_kg;
    double output_kg;
};

/// Temporally allocated and spatially remapped inventory and budgets.
struct FireAllocatedMass {
    FireInputIdentity source_identity;
    std::shared_ptr<const FireGrid> target_grid;
    FireUtcTime requested_start;
    FireUtcTime requested_end;
    std::int64_t overlap_seconds;
    std::vector<FireBulkSpecies> species;
    std::vector<std::string> component_ids;
    std::map<std::string, FireComponentProfile> component_profiles;
    std::vector<double> mass_kg;
    std::vector<double> coverage_fraction;
    std::vector<FireQualityState> quality_state;
    std::vector<FireMassBudgetKg> component_budgets;
    std::vector<FireMassBudgetKg> species_budgets;
    std::vector<std::string> accepted_source_sha256;
    std::optional<FireNoxReferenceBasis> nox_reference_basis;
    std::optional<FireProfileIdentity> voc_profile;
    std::optional<FireParticulateOverlap> particulate_overlap;
    std::optional<std::vector<double>> fre_mj;
    std::optional<std::vector<double>> dry_matter_kg;
    std::optional<FireEnergyBudgetMj> fre_budget;
    std::optional<FireDryMatterBudgetKg> dry_matter_budget;
    FireTimeAllocation time_allocation = FireTimeAllocation::Uniform;
    std::optional<FireProfileIdentity> time_profile;
    std::vector<std::string> unprofiled_component_ids;
    std::vector<FireBulkSpecies> native_diagnostic_species;
};

/// Return overlap in seconds between two half-open UTC intervals.
std::int64_t FireIntervalOverlapSeconds(const FireUtcTime& first_start, const FireUtcTime& first_end, const FireUtcTime& second_start,
                                        const FireUtcTime& second_end);

/**
 * Temporal allocation within one supplied source interval, retaining components.
 * The caller must generate the first-order AXIS operator from these exact grids;
 * source/destination physical areas must share its area metric up to one scale.
 * Profile weights are nonnegative per-second values covering and integrating to
 * one over the source interval. Local-solar profiles use UTC plus longitude/15
 * and currently require one complete 24-hour source interval.
 * Coverage is never renormalized and no geometric extrapolation is applied.
 * Zero support is unavailable, never evidence of valid zero fire.
 */
FireAllocatedMass FireAllocateConservativeMass(const FireBulkInventory& inventory, std::shared_ptr<const FireGrid> target_grid,
                                               const axis::solver::InterpolationMatrix<Kokkos::HostSpace>& matrix,
                                               axis::solver::NormType normalization, const FireUtcTime& requested_start,
                                               const FireUtcTime& requested_end, FireTimeAllocation time_allocation = FireTimeAllocation::Uniform,
                                               std::optional<FireTemporalAllocationProfile> time_profile = std::nullopt);

}  // namespace cece
