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
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "axis/solver/interpolation_matrix.hpp"
#include "axis/solver/regrid_config.hpp"

namespace cece {

struct FireTargetSpecificInventory;

/** UTC timestamp with second precision. */
class FireUtcTime {
   public:
    /// Parse an ISO 8601 UTC timestamp.
    /// @param utc UTC timestamp to parse.
    explicit FireUtcTime(std::string_view utc);
    /// Construct a timestamp from seconds since the Unix epoch.
    /// @param epoch_seconds Seconds since the Unix epoch.
    /// @return The constructed UTC timestamp.
    static FireUtcTime FromEpochSeconds(std::int64_t epoch_seconds);
    /// Compare timestamps chronologically.
    /// @return The chronological ordering.
    auto operator<=>(const FireUtcTime&) const = default;
    /// Return seconds since the Unix epoch.
    /// @return Seconds since the Unix epoch.
    std::int64_t EpochSeconds() const;
    /// Format the timestamp in UTC.
    /// @return The UTC timestamp as a string.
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

/// Earth radius in meters used for fire grid cell areas.
inline constexpr double kFireEarthRadiusM = 6371008.8;

/// Grid coordinates, cell bounds, areas, and identity.
struct FireGridDefinition {
    /// Grid identifier.
    std::string grid_id;
    /// SHA-256 digest identifying the grid.
    std::string grid_sha256;
    /// Number of grid columns.
    std::size_t nx = 0;
    /// Number of grid rows.
    std::size_t ny = 0;
    /// Cell-center longitudes in degrees.
    std::vector<double> longitude_deg;
    /// Cell-center latitudes in degrees.
    std::vector<double> latitude_deg;
    /// Four longitude corners per cell, in degrees.
    std::vector<std::array<double, 4>> longitude_bounds_deg;
    /// Four latitude corners per cell, in degrees.
    std::vector<std::array<double, 4>> latitude_bounds_deg;
    /// Cell areas in square meters.
    std::vector<double> area_m2;
    /// Coordinate reference system.
    std::string crs;
    /// Convention used for longitude coordinates.
    FireLongitudeConvention longitude_convention = FireLongitudeConvention::Unspecified;
};

/// Versioned, content-hashed identity of a fire profile.
struct FireProfileIdentity {
    /// Identifier.
    std::string id;
    /// Version of the identified item.
    std::string version;
    /// SHA-256 digest of the identified content.
    std::string content_sha256;
    /// Compare profile identities.
    /// @return Whether the identities are equal.
    bool operator==(const FireProfileIdentity&) const = default;
};

/// Constant temporal weight over a half-open offset interval.
struct FireTemporalWeightSegment {
    /// Inclusive segment start offset in seconds.
    std::int64_t start_offset_seconds;
    /// Exclusive segment end offset in seconds.
    std::int64_t end_offset_seconds;
    /// Allocation weight per second over the segment.
    double weight_per_second;
};

/// Profile describing how source mass is allocated in time.
struct FireTemporalAllocationProfile {
    /// Identity and provenance.
    FireProfileIdentity identity;
    /// Time basis used for profile offsets.
    FireTemporalProfileTimeBasis time_basis = FireTemporalProfileTimeBasis::Utc;
    /// Duration covered by the profile, in seconds.
    std::int64_t source_cadence_seconds = 0;
    /// Temporal weight segments in profile order.
    std::vector<FireTemporalWeightSegment> segments;
};

/// Driver-provided file loader for a temporal allocation profile.
/// @param path Path to the temporal allocation profile.
/// @return The validated temporal allocation profile.
FireTemporalAllocationProfile LoadFireTemporalAllocationProfile(const std::string& path);

/// Validated, immutable fire grid.
class FireGrid {
   public:
    /// Validate and retain a grid definition.
    /// @param definition Grid definition to validate.
    explicit FireGrid(FireGridDefinition definition);
    /// Copy a validated grid.
    FireGrid(const FireGrid&) = default;
    FireGrid& operator=(const FireGrid&) = delete;
    /// Move a validated grid.
    FireGrid(FireGrid&&) = default;
    FireGrid& operator=(FireGrid&&) = delete;
    ~FireGrid() = default;
    /// Return the validated definition.
    /// @return The grid definition.
    const FireGridDefinition& Definition() const;
    /// Return the number of grid cells.
    /// @return The number of grid cells.
    std::size_t CellCount() const;

   private:
    FireGridDefinition definition_;
};

/// Construct a rectilinear grid from coordinate centers and an area model.
/// @param nx Number of grid columns.
/// @param ny Number of grid rows.
/// @param longitude_deg Longitude coordinates in degrees.
/// @param latitude_deg Latitude coordinates in degrees.
/// @param area_model Area model used to construct the grid.
/// @return The constructed immutable grid.
std::shared_ptr<const FireGrid> MakeRectilinearFireGrid(int nx, int ny, const std::vector<double>& longitude_deg,
                                                        const std::vector<double>& latitude_deg,
                                                        FireGridAreaModel area_model = FireGridAreaModel::ConstantLatitudeEdges);
/// Compute the spherical area in square meters of a four-corner polygon.
/// @param longitude_deg Longitude coordinates in degrees.
/// @param latitude_deg Latitude coordinates in degrees.
/// @return Polygon area in square meters.
double FireGreatCirclePolygonArea(const std::array<double, 4>& longitude_deg, const std::array<double, 4>& latitude_deg);

/// Source, availability, time interval, and grid provenance.
struct FireIdentityMetadata {
    /// Source metadata schema version.
    int schema_version = 0;
    /// Source identifier.
    std::string source_id;
    /// Source product version.
    std::string product_version;
    /// Source algorithm version.
    std::string algorithm_version;
    /// Source delivery identifier.
    std::string delivery_id;
    /// SHA-256 digest of the identified content.
    std::string content_sha256;
    /// Inclusive start of the source interval.
    FireUtcTime interval_start;
    /// Exclusive end of the source interval.
    FireUtcTime interval_end;
    /// Source acquisition time in UTC.
    FireUtcTime acquired_at;
    /// Time the source became available.
    FireUtcTime available_at;
    /// Latest allowed source availability time.
    FireUtcTime availability_cutoff;
    /// Policy for selecting the availability cutoff.
    FireCutoffMode cutoff_mode = FireCutoffMode::Unspecified;
    /// Source grid definition.
    std::shared_ptr<const FireGrid> grid_definition;
};

/// Validated provenance and optional temporal profile of an inventory.
class FireInputIdentity {
   public:
    /// Construct an identity from source metadata and an optional profile.
    /// @param metadata Source identity metadata.
    /// @param applied_temporal_profile Optional applied temporal profile identity.
    explicit FireInputIdentity(FireIdentityMetadata metadata, std::optional<FireProfileIdentity> applied_temporal_profile = std::nullopt);
    /// Return source metadata.
    /// @return The source metadata.
    const FireIdentityMetadata& Metadata() const;
    /// Return the applied temporal profile identity, if present.
    /// @return The applied profile identity, if present.
    const std::optional<FireProfileIdentity>& AppliedTemporalProfile() const;
    /// Return the source interval duration in seconds.
    /// @return The interval duration in seconds.
    std::int64_t DurationSeconds() const;
    /// Return the observation age at the availability cutoff in seconds.
    /// @return The observation age in seconds.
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
/// @param name Canonical species name.
/// @return The canonical bulk species.
FireBulkSpecies FireSpeciesFromName(std::string_view name);
/// Return the canonical name of a bulk species.
/// @param species Bulk species to inspect or require.
/// @return The canonical species name.
std::string_view FireSpeciesName(FireBulkSpecies species);

/// Biome and composition identities attached to a component.
struct FireComponentProfile {
    /// Biome profile identity.
    FireProfileIdentity biome;
    /// Composition profile identity.
    FireProfileIdentity composition;
};

/// Definitions describing overlap among particulate species.
struct FireParticulateOverlap {
    /// Identity of the particulate overlap definition.
    FireProfileIdentity definition;
    /// Particulate pool definitions by species.
    std::map<FireBulkSpecies, std::string> pool_definitions;
};

/// Component-resolved bulk masses, quality, coverage, and provenance.
struct FireBulkInventoryData {
    /// Identity and provenance.
    FireInputIdentity identity;
    /// Bulk species represented by the data.
    std::vector<FireBulkSpecies> species;
    /// Component identifiers in storage order.
    std::vector<std::string> component_ids;
    /// Profiles keyed by component identifier.
    std::map<std::string, FireComponentProfile> component_profiles;
    /// Mass in kilograms in component, species, cell order.
    std::vector<double> mass_kg;
    /// Availability and provenance state for each value.
    std::vector<FireQualityState> quality_state;
    /// Fraction of each value supported by source coverage.
    std::vector<double> coverage_fraction;
    /// Digests of accepted input sources.
    std::vector<std::string> accepted_source_sha256;
    /// Reference basis for bulk NOx, if known.
    std::optional<FireNoxReferenceBasis> nox_reference_basis;
    /// Optional VOC profile identity.
    std::optional<FireProfileIdentity> voc_profile;
    /// Optional particulate overlap definition.
    std::optional<FireParticulateOverlap> particulate_overlap;
    /// Optional fire radiative energy in megajoules.
    std::optional<std::vector<double>> fre_mj;
    /// Optional dry-matter mass in kilograms.
    std::optional<std::vector<double>> dry_matter_kg;
    /// Component identifiers without composition profiles.
    std::vector<std::string> unprofiled_component_ids;
    /// Product-basis species reserved for diagnostics, not chemistry mapping.
    std::vector<FireBulkSpecies> native_diagnostic_species;
};

/// Validated immutable bulk inventory.
class FireBulkInventory {
   public:
    /// Validate and retain bulk inventory data.
    /// @param data Data to validate and retain.
    explicit FireBulkInventory(FireBulkInventoryData data);
    /// Return the underlying validated data.
    /// @return The validated data.
    const FireBulkInventoryData& Data() const;
    /// Return a component's mass in kilograms for one species and cell.
    /// @param component Component index.
    /// @param species Bulk species to inspect or require.
    /// @param cell Grid cell index.
    /// @return The component mass in kilograms.
    double ComponentMassKg(std::size_t component, FireBulkSpecies species, std::size_t cell) const;
    /// Return total mass in kilograms across components for one species and cell.
    /// @param species Bulk species to inspect or require.
    /// @param cell Grid cell index.
    /// @return The total component mass in kilograms.
    double BulkMassKg(FireBulkSpecies species, std::size_t cell) const;
    /// Return total mass in kilograms for a species across the inventory.
    /// @param species Bulk species to inspect or require.
    /// @return The species budget in kilograms.
    double SpeciesBudgetKg(FireBulkSpecies species) const;

   private:
    FireBulkInventoryData data_;
};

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
    /// Product identifier.
    std::string product_id;
    /// Version of the identified item.
    std::string version;
    /// Product variant.
    std::string variant;
    /// Shared source and interval provenance.
    FireInputIdentity common_identity;
};

/// Quantity kind and units of a product field.
struct FireProductQuantitySemantics {
    /// Physical interpretation of product values.
    FireProductQuantityKind kind;
    /// Units of the source quantity.
    std::string units;
};

/// Target mechanism identity for an already-speciated product.
struct FireProductTargetIdentity {
    /// Identifier.
    std::string id;
    /// Version of the identified item.
    std::string version;
};

/// Scaling state and identity of the applied profile, if any.
struct FireProductScalingState {
    /// Scaling state of the product.
    FireProductScalingKind kind = FireProductScalingKind::Unscaled;
    /// Identity of the applied profile, if any.
    std::optional<FireProfileIdentity> profile;
};

/// Optional source diagnostics retained alongside emissions.
struct FireProductDiagnostics {
    /// Optional fire radiative power in megawatts.
    std::optional<std::vector<double>> frp_mw;
    /// Optional fire radiative energy in megajoules.
    std::optional<std::vector<double>> fre_mj;
    /// Optional dry-matter mass in kilograms.
    std::optional<std::vector<double>> dry_matter_kg;
};

/// Name and unit of a target-specific product field.
struct FireProductTargetField {
    /// Target mechanism species name.
    std::string target_species;
    /// Unit of the field or output quantity.
    std::string unit;
};

/// Decoded product fields, normalized masses, and provenance for an interval.
struct FireProductEmissionsIntervalData {
    /// Initialize an interval with its product identity.
    /// @param identity Product identity and provenance.
    explicit FireProductEmissionsIntervalData(FireProductIdentity identity) : product_identity(std::move(identity)) {}

    /// Product identity and provenance.
    FireProductIdentity product_identity;
    /// Bulk species represented by the data.
    std::vector<FireBulkSpecies> species;
    /// Availability by product species.
    std::map<FireBulkSpecies, FireProductSpeciesAvailability> species_availability;
    /// Quantity kind and units by product species.
    std::map<FireBulkSpecies, FireProductQuantitySemantics> quantity_semantics;
    /// Original values in declared units, in product species, cell order.
    std::vector<double> source_values;
    /// Normalized mass in kg/cell/interval, in product species, cell order.
    std::vector<double> mass_kg;
    /// Availability and provenance state for each value.
    std::vector<FireQualityState> quality_state;
    /// Fraction of each value supported by source coverage.
    std::vector<double> coverage_fraction;
    /// Optional product diagnostics.
    FireProductDiagnostics optional_diagnostics;
    /// Whether product fields are bulk or target-specific.
    FireProductChemistryState chemistry_state = FireProductChemistryState::Bulk;
    /// Target mechanism identity for target-specific products.
    std::optional<FireProductTargetIdentity> target_identity;
    /// Target-specific product fields in storage order.
    std::vector<FireProductTargetField> target_fields;
    /// Extensive masses in kilograms in target field, cell order.
    std::vector<double> target_mass_kg;
    /// Scaling already applied to the product.
    FireProductScalingState scaling_state;
    /// Interpretation of product fill values.
    FireProductFillPolicy fill_policy = FireProductFillPolicy::Unavailable;
};

/// Validated decoded product emissions for one interval.
class FireProductEmissionsInterval {
   public:
    /// Validate and retain interval data.
    /// @param data Data to validate and retain.
    explicit FireProductEmissionsInterval(FireProductEmissionsIntervalData data);
    /// Return the validated interval data.
    /// @return The validated data.
    const FireProductEmissionsIntervalData& Data() const;
    /// Return normalized bulk masses in kilograms.
    /// @return The normalized bulk masses in kilograms.
    const std::vector<double>& MassKg() const;
    /// Reject missing or unavailable required species.
    /// @param species Bulk species to inspect or require.
    void RequireSpecies(const std::vector<FireBulkSpecies>& species) const;
    /// Validate scaling against the requested profile.
    /// @param requested_profile Scaling profile expected by the caller.
    void ValidateScaling(const std::optional<FireProfileIdentity>& requested_profile) const;
    /// Extract target-specific fields for the requested mechanism.
    /// @param target_id Target mechanism identifier.
    /// @param target_version Target mechanism version.
    /// @return The target-specific inventory.
    FireTargetSpecificInventory ToTargetSpecificInventory(std::string_view target_id, std::string_view target_version) const;

   private:
    FireProductEmissionsIntervalData data_;
};

/// Metadata to include in a normalized product file.
struct FireNormalizedProductWriteOptions {
    /// Source identifier.
    std::string source_id;
    /// Temporal allocation method.
    std::string time_allocation;
    /// Temporal allocation profile identity, if applied.
    std::optional<FireProfileIdentity> time_profile;
};

/// Write a normalized product interval to a file.
/// @param product Decoded product interval.
/// @param options Metadata to include in the normalized output.
/// @param path Destination file path.
void WriteNormalizedFireProductFile(const FireProductEmissionsInterval& product, const FireNormalizedProductWriteOptions& options,
                                    const std::string& path);

/// Rectangular product-grid window to decode.
struct FireProductDecodeWindow {
    /// First grid column to decode.
    std::size_t x_start = 0;
    /// First grid row to decode.
    std::size_t y_start = 0;
    /// Number of columns in the window.
    std::size_t width = 0;
    /// Number of rows in the window.
    std::size_t height = 0;
};

/// Scaling, spatial window, cutoff, and fill-policy options for decoding.
struct FireProductDecodeOptions {
    /// Requested product scaling state.
    FireProductScalingKind scaling = FireProductScalingKind::Unscaled;
    /// Optional spatial decode window.
    std::optional<FireProductDecodeWindow> window;
    /// Latest allowed source availability time.
    std::optional<FireUtcTime> availability_cutoff;
    /// Policy for selecting the availability cutoff.
    FireCutoffMode cutoff_mode = FireCutoffMode::Fixed;
    /// Interpretation of product fill values.
    FireProductFillPolicy fill_policy = FireProductFillPolicy::Unavailable;
};

/// Decode a supported RAVE product file.
/// @param path Path to the RAVE product.
/// @param options Product decode options.
/// @return The decoded RAVE interval.
FireProductEmissionsInterval DecodeRaveProductFile(const std::string& path, const FireProductDecodeOptions& options = {});
/// Decode a supported GBBEPx product file.
/// @param path Path to the GBBEPx product.
/// @param options Product decode options.
/// @return The decoded GBBEPx interval.
FireProductEmissionsInterval DecodeGbbepxProductFile(const std::string& path, const FireProductDecodeOptions& options = {});

/// Compute a collision-resistant SHA-256 identity for an in-memory byte sequence.
/// This binds derived grid/profile identities to their serialized content; it
/// is not used as a network-authentication or cryptographic-signature mechanism.
/// @param bytes Byte sequence to hash.
/// @return The lowercase hexadecimal digest.
std::string FireContentSha256(std::string_view bytes);
/// Compute a bounded, collision-resistant SHA-256 identity for a file.
/// SHA-256 is stronger than a length or simple additive/CRC-style checksum for
/// distinguishing independent configuration, profile and product-file contents
/// while providing a stable 64-character portable identity.
/// @param path Path to the file to hash.
/// @return The lowercase hexadecimal digest.
std::string FireFileSha256(const std::string& path);

/// Mass conservation budget in kilograms for a species or component.
struct FireMassBudgetKg {
    /// Species represented by this mass budget.
    FireBulkSpecies species;
    /// Component identifier, if the budget is component-specific.
    std::optional<std::string> component_id;
    /// Input mass in kilograms.
    double input_kg;
    /// Input mass supported by the target grid, in kilograms.
    double supported_input_kg;
    /// Output mass in kilograms.
    double output_kg;
};

/// Energy conservation budget in megajoules.
struct FireEnergyBudgetMj {
    /// Input energy in megajoules.
    double input_mj;
    /// Input energy supported by the target grid, in megajoules.
    double supported_input_mj;
    /// Output energy in megajoules.
    double output_mj;
};

/// Dry-matter conservation budget in kilograms.
struct FireDryMatterBudgetKg {
    /// Input mass in kilograms.
    double input_kg;
    /// Input mass supported by the target grid, in kilograms.
    double supported_input_kg;
    /// Output mass in kilograms.
    double output_kg;
};

/// Temporally allocated and spatially remapped inventory and budgets.
struct FireAllocatedMass {
    /// Source inventory identity and provenance.
    FireInputIdentity source_identity;
    /// Grid receiving the allocated inventory.
    std::shared_ptr<const FireGrid> target_grid;
    /// Inclusive start of the requested allocation interval.
    FireUtcTime requested_start;
    /// Exclusive end of the requested allocation interval.
    FireUtcTime requested_end;
    /// Duration overlapping the source interval, in seconds.
    std::int64_t overlap_seconds;
    /// Bulk species represented by the data.
    std::vector<FireBulkSpecies> species;
    /// Component identifiers in storage order.
    std::vector<std::string> component_ids;
    /// Profiles keyed by component identifier.
    std::map<std::string, FireComponentProfile> component_profiles;
    /// Mass values in kilograms.
    std::vector<double> mass_kg;
    /// Fraction of each value supported by source coverage.
    std::vector<double> coverage_fraction;
    /// Availability and provenance state for each value.
    std::vector<FireQualityState> quality_state;
    /// Mass budgets by component and species.
    std::vector<FireMassBudgetKg> component_budgets;
    /// Mass budgets aggregated by species.
    std::vector<FireMassBudgetKg> species_budgets;
    /// Digests of accepted input sources.
    std::vector<std::string> accepted_source_sha256;
    /// Reference basis for bulk NOx, if known.
    std::optional<FireNoxReferenceBasis> nox_reference_basis;
    /// Optional VOC profile identity.
    std::optional<FireProfileIdentity> voc_profile;
    /// Optional particulate overlap definition.
    std::optional<FireParticulateOverlap> particulate_overlap;
    /// Optional fire radiative energy in megajoules.
    std::optional<std::vector<double>> fre_mj;
    /// Optional dry-matter mass in kilograms.
    std::optional<std::vector<double>> dry_matter_kg;
    /// Fire radiative energy allocation budget, when available.
    std::optional<FireEnergyBudgetMj> fre_budget;
    /// Dry-matter allocation budget, when available.
    std::optional<FireDryMatterBudgetKg> dry_matter_budget;
    /// Temporal allocation method.
    FireTimeAllocation time_allocation = FireTimeAllocation::Uniform;
    /// Temporal allocation profile identity, if applied.
    std::optional<FireProfileIdentity> time_profile;
    /// Component identifiers without composition profiles.
    std::vector<std::string> unprofiled_component_ids;
    /// Product-basis species reserved for diagnostics.
    std::vector<FireBulkSpecies> native_diagnostic_species;
};

/// Return overlap in seconds between two half-open UTC intervals.
/// @param first_start Inclusive start of the first interval.
/// @param first_end Exclusive end of the first interval.
/// @param second_start Inclusive start of the second interval.
/// @param second_end Exclusive end of the second interval.
/// @return The overlap duration in seconds.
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
 * @param inventory Source inventory to allocate.
 * @param target_grid Grid receiving the allocated inventory.
 * @param matrix Interpolation matrix generated for the source and target grids.
 * @param normalization Normalization used by the interpolation matrix.
 * @param requested_start Inclusive start of the requested interval.
 * @param requested_end Exclusive end of the requested interval.
 * @param time_allocation Temporal allocation method.
 * @param time_profile Optional temporal allocation profile.
 * @return Allocated masses and conservation budgets.
 */
FireAllocatedMass FireAllocateConservativeMass(const FireBulkInventory& inventory, std::shared_ptr<const FireGrid> target_grid,
                                               const axis::solver::InterpolationMatrix<Kokkos::HostSpace>& matrix,
                                               axis::solver::NormType normalization, const FireUtcTime& requested_start,
                                               const FireUtcTime& requested_end, FireTimeAllocation time_allocation = FireTimeAllocation::Uniform,
                                               std::optional<FireTemporalAllocationProfile> time_profile = std::nullopt);

}  // namespace cece
