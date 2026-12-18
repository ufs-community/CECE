// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>
#include <netcdf.h>

#include <Kokkos_Core.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cece/cece_fire_io.hpp"
#include "cece/cece_fire_runtime.hpp"
#include "cece/physics/cece_fire.hpp"
#include "support/cece_fire_product_samples.hpp"

namespace {

std::shared_ptr<const cece::FireGrid> ProductGrid(double area_m2 = 100.0) {
    return std::make_shared<const cece::FireGrid>(cece::FireGridDefinition{"synthetic-product-grid",
                                                                           std::string(64, 'b'),
                                                                           1,
                                                                           1,
                                                                           {0},
                                                                           {0},
                                                                           {{{-1, 1, 1, -1}}},
                                                                           {{{-1, -1, 1, 1}}},
                                                                           {area_m2},
                                                                           "EPSG:4326",
                                                                           cece::FireLongitudeConvention::Minus180To180});
}

cece::FireProductEmissionsInterval ProductInterval(const std::string& start, const std::string& end, cece::FireProductQuantityKind kind,
                                                   std::string units, std::vector<double> values,
                                                   cece::FireCutoffMode cutoff_mode = cece::FireCutoffMode::Fixed) {
    const cece::FireUtcTime interval_start(start), interval_end(end);
    auto grid = ProductGrid();
    cece::FireIdentityMetadata metadata{1,
                                        "GBBEPx",
                                        "product-v1",
                                        "decoder-v1",
                                        "delivery-a",
                                        std::string(64, 'a'),
                                        interval_start,
                                        interval_end,
                                        interval_start,
                                        interval_start,
                                        cece::FireUtcTime("2022-07-03T00:00:00Z"),
                                        cutoff_mode,
                                        std::move(grid)};

    cece::FireProductEmissionsIntervalData data({"GBBEPx", "product-v1", "unscaled", cece::FireInputIdentity(std::move(metadata))});
    data.species = {cece::FireBulkSpecies::CO};
    for (const auto species : {cece::FireBulkSpecies::CO2, cece::FireBulkSpecies::CO, cece::FireBulkSpecies::CH4, cece::FireBulkSpecies::PM25,
                               cece::FireBulkSpecies::TPM, cece::FireBulkSpecies::SO2, cece::FireBulkSpecies::OC, cece::FireBulkSpecies::BC,
                               cece::FireBulkSpecies::NOX, cece::FireBulkSpecies::NH3, cece::FireBulkSpecies::VOC}) {
        data.species_availability.emplace(species, species == cece::FireBulkSpecies::CO ? cece::FireProductSpeciesAvailability::Available
                                                                                        : cece::FireProductSpeciesAvailability::Unavailable);
    }
    data.quantity_semantics.emplace(cece::FireBulkSpecies::CO, cece::FireProductQuantitySemantics{kind, std::move(units)});
    data.source_values = std::move(values);
    data.quality_state = {cece::FireQualityState::Observed};
    data.coverage_fraction = {1};
    return cece::FireProductEmissionsInterval(std::move(data));
}

std::string ProductFixturePath(std::string_view name) {
    return cece::test::fire::ProductSample(name).string();
}

cece::FireProductDecodeOptions ProductDecodeOptions(std::string_view cutoff) {
    cece::FireProductDecodeOptions options;
    options.availability_cutoff = cece::FireUtcTime(cutoff);
    options.cutoff_mode = cece::FireCutoffMode::Fixed;
    return options;
}

std::size_t SpeciesIndex(const cece::FireProductEmissionsInterval& product, cece::FireBulkSpecies species) {
    const auto& available = product.Data().species;
    const auto found = std::find(available.begin(), available.end(), species);
    if (found == available.end()) throw std::invalid_argument("test requested a species absent from decoded fixture");
    return static_cast<std::size_t>(std::distance(available.begin(), found));
}

TEST(test_fire_products, DailyMassAndHourlyRateNormalizeToCellIntervalKg) {
    const auto daily =
        ProductInterval("2022-07-01T00:00:00Z", "2022-07-02T00:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {86400});
    const auto hourly = ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::MeanRate, "kg s-1", {2});
    ASSERT_EQ(daily.MassKg().size(), 1);
    EXPECT_DOUBLE_EQ(daily.MassKg()[0], 86400);
    EXPECT_DOUBLE_EQ(hourly.MassKg()[0], 7200);
    EXPECT_EQ(daily.Data().product_identity.common_identity.DurationSeconds(), 86400);
    EXPECT_EQ(hourly.Data().product_identity.common_identity.DurationSeconds(), 3600);
}

TEST(test_fire_products, FluxUsesSuppliedSourceCellAreaAndIntervalDuration) {
    const auto flux = ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::Flux, "kg m-2 s-1", {0.1});
    EXPECT_DOUBLE_EQ(flux.MassKg()[0], 36000);
}

TEST(test_fire_products, AmbiguousUnitsAndInconsistentIdentityAreRejected) {
    auto invalid_units =
        ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {1}).Data();
    invalid_units.quantity_semantics.at(cece::FireBulkSpecies::CO).units = "kg";
    EXPECT_THROW(cece::FireProductEmissionsInterval(std::move(invalid_units)), std::invalid_argument);

    auto invalid_identity =
        ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {1}).Data();
    invalid_identity.product_identity.version = "different-version";
    EXPECT_THROW(cece::FireProductEmissionsInterval(std::move(invalid_identity)), std::invalid_argument);
}

TEST(test_fire_products, MissingSpeciesAreDistinctFromValidZero) {
    const auto product =
        ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {0});
    EXPECT_NO_THROW(product.RequireSpecies({cece::FireBulkSpecies::CO}));
    EXPECT_THROW(product.RequireSpecies({cece::FireBulkSpecies::NOX}), std::invalid_argument);
    EXPECT_DOUBLE_EQ(product.MassKg()[0], 0);
    EXPECT_EQ(product.Data().species_availability.at(cece::FireBulkSpecies::CO), cece::FireProductSpeciesAvailability::Available);
    EXPECT_EQ(product.Data().species_availability.at(cece::FireBulkSpecies::NOX), cece::FireProductSpeciesAvailability::Unavailable);
}

struct TemporaryProductFile {
    std::filesystem::path path;
    int file = -1;
    ~TemporaryProductFile() {
        if (file >= 0) nc_close(file);
        std::error_code error;
        std::filesystem::remove(path, error);
    }
};

struct TemporaryProductDirectory {
    std::filesystem::path path;
    TemporaryProductDirectory() {
        const auto pattern = (std::filesystem::temp_directory_path() / "cece-prepared-fire-XXXXXX").string();
        std::vector<char> buffer(pattern.begin(), pattern.end());
        buffer.push_back('\0');
        const auto* created = mkdtemp(buffer.data());
        if (!created) throw std::runtime_error("cannot create temporary fire product directory");
        path = created;
    }
    ~TemporaryProductDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

TEST(test_fire_products, NormalizedWriterPreservesTypedMetadataAndDimensions) {
    TemporaryProductDirectory temporary;
    const auto path = temporary.path / "interval.nc";
    const auto product =
        ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {5});
    cece::WriteNormalizedFireProductFile(product, {"0012", "uniform", std::nullopt}, path.string());

    int file = -1;
    ASSERT_EQ(nc_open(path.c_str(), NC_NOWRITE, &file), NC_NOERR);
    nc_type type = NC_NAT;
    std::size_t length = 0;
    ASSERT_EQ(nc_inq_att(file, NC_GLOBAL, "source_manifest_id", &type, &length), NC_NOERR);
    EXPECT_EQ(type, NC_CHAR);
    ASSERT_EQ(length, 4);
    std::string source(length, '\0');
    ASSERT_EQ(nc_get_att_text(file, NC_GLOBAL, "source_manifest_id", source.data()), NC_NOERR);
    EXPECT_EQ(source, "0012");
    ASSERT_EQ(nc_inq_att(file, NC_GLOBAL, "fire_normalized_schema_version", &type, &length), NC_NOERR);
    EXPECT_EQ(type, NC_INT);
    EXPECT_EQ(length, 1);
    int quality = -1;
    ASSERT_EQ(nc_inq_varid(file, "quality_state", &quality), NC_NOERR);
    ASSERT_EQ(nc_inq_att(file, quality, "flag_values", &type, &length), NC_NOERR);
    EXPECT_EQ(type, NC_BYTE);
    ASSERT_EQ(length, 4);
    std::array<signed char, 4> flags{};
    ASSERT_EQ(nc_get_att_schar(file, quality, "flag_values", flags.data()), NC_NOERR);
    EXPECT_EQ(flags, (std::array<signed char, 4>{0, 1, 2, 3}));
    int mass = -1;
    ASSERT_EQ(nc_inq_varid(file, "fire_mass_CO", &mass), NC_NOERR);
    std::array<int, 3> dims{};
    const std::array<const char*, 3> expected_dims{"time", "y", "x"};
    ASSERT_EQ(nc_inq_vardimid(file, mass, dims.data()), NC_NOERR);
    for (std::size_t i = 0; i < dims.size(); ++i) {
        std::array<char, NC_MAX_NAME + 1> name{};
        ASSERT_EQ(nc_inq_dimname(file, dims[i], name.data()), NC_NOERR);
        EXPECT_STREQ(name.data(), expected_dims[i]);
    }
    double value = 0;
    ASSERT_EQ(nc_get_var_double(file, mass, &value), NC_NOERR);
    EXPECT_DOUBLE_EQ(value, 5);
    ASSERT_EQ(nc_close(file), NC_NOERR);
}

TEST(test_fire_products, NormalizedWriterTilesLargeBounds) {
    constexpr std::size_t nx = 1025, ny = 513, cells = nx * ny;
    cece::FireGridDefinition grid{"large-grid", std::string(64, 'b'), nx, ny};
    grid.longitude_deg.assign(cells, 0);
    grid.latitude_deg.assign(cells, 0);
    grid.longitude_bounds_deg.resize(cells);
    grid.latitude_bounds_deg.assign(cells, {-1, -1, 1, 1});
    grid.area_m2.assign(cells, 100);
    grid.crs = "EPSG:4326";
    grid.longitude_convention = cece::FireLongitudeConvention::Minus180To180;
    for (std::size_t cell = 0; cell < cells; ++cell) {
        const auto value = static_cast<double>(cell / nx) / 10;
        grid.longitude_bounds_deg[cell] = {value, value + 1, value + 1, value};
    }
    auto product_data =
        ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {5})
            .Data();
    auto metadata = product_data.product_identity.common_identity.Metadata();
    metadata.grid_definition = std::make_shared<const cece::FireGrid>(std::move(grid));
    product_data.product_identity.common_identity = cece::FireInputIdentity(std::move(metadata));
    product_data.source_values.assign(cells, 5);
    product_data.mass_kg.clear();
    product_data.quality_state.assign(cells, cece::FireQualityState::Observed);
    product_data.coverage_fraction.assign(cells, 1);
    const cece::FireProductEmissionsInterval product(std::move(product_data));
    TemporaryProductDirectory temporary;
    const auto path = temporary.path / "large.nc";
    cece::WriteNormalizedFireProductFile(product, {"source", "uniform", std::nullopt}, path.string());

    int file = -1, variable = -1;
    ASSERT_EQ(nc_open(path.c_str(), NC_NOWRITE, &file), NC_NOERR);
    ASSERT_EQ(nc_inq_varid(file, "longitude_bounds", &variable), NC_NOERR);
    for (const std::size_t row : {std::size_t{0}, std::size_t{510}, std::size_t{511}, ny - 1}) {
        const std::array<std::size_t, 3> index{row, nx - 1, 1};
        double value = 0;
        ASSERT_EQ(nc_get_var1_double(file, variable, index.data(), &value), NC_NOERR);
        EXPECT_DOUBLE_EQ(value, static_cast<double>(row) / 10 + 1);
    }
    ASSERT_EQ(nc_close(file), NC_NOERR);
}

TEST(test_fire_products, WritesNormalizedRaveGridMassAndIntervalMetadata) {
    REQUIRE_FIRE_PRODUCT_SAMPLE("RAVE-v2r0-crop.nc");
    const auto product = cece::DecodeRaveProductFile(ProductFixturePath("RAVE-v2r0-crop.nc"), ProductDecodeOptions("2026-07-03T00:00:00Z"));
    const auto suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto path = std::filesystem::temp_directory_path() / ("cece-normalized-fire-" + suffix + ".nc");
    TemporaryProductFile temporary{path};
    cece::FireNormalizedProductWriteOptions options{"rave-reference", "source_resolved", std::nullopt};
    cece::WriteNormalizedFireProductFile(product, options, path.string());

    ASSERT_EQ(nc_open(path.c_str(), NC_NOWRITE, &temporary.file), NC_NOERR);
    int schema_version = 0;
    ASSERT_EQ(nc_get_att_int(temporary.file, NC_GLOBAL, "fire_normalized_schema_version", &schema_version), NC_NOERR);
    EXPECT_EQ(schema_version, 1);
    const auto& metadata = product.Data().product_identity.common_identity.Metadata();
    int source_schema_version = 0;
    ASSERT_EQ(nc_get_att_int(temporary.file, NC_GLOBAL, "source_identity_schema_version", &source_schema_version), NC_NOERR);
    EXPECT_EQ(source_schema_version, metadata.schema_version);
    for (const auto& [name, expected] : std::array<std::pair<const char*, std::string>, 3>{std::pair{"source_id", metadata.source_id},
                                                                                           std::pair{"source_manifest_id", options.source_id},
                                                                                           std::pair{"delivery_id", metadata.delivery_id}}) {
        std::size_t attribute_length = 0;
        ASSERT_EQ(nc_inq_attlen(temporary.file, NC_GLOBAL, name, &attribute_length), NC_NOERR);
        std::string value(attribute_length, '\0');
        ASSERT_EQ(nc_get_att_text(temporary.file, NC_GLOBAL, name, value.data()), NC_NOERR);
        EXPECT_EQ(value, expected);
    }
    std::size_t available_length = 0;
    ASSERT_EQ(nc_inq_attlen(temporary.file, NC_GLOBAL, "available_species", &available_length), NC_NOERR);
    std::string available_species(available_length, '\0');
    ASSERT_EQ(nc_get_att_text(temporary.file, NC_GLOBAL, "available_species", available_species.data()), NC_NOERR);
    EXPECT_NE(available_species.find("CO2"), std::string::npos);
    int mass_variable = -1;
    ASSERT_EQ(nc_inq_varid(temporary.file, "fire_mass_CO2", &mass_variable), NC_NOERR);
    std::array<double, 4> mass{};
    const std::array<std::size_t, 3> start{0, 0, 0};
    const std::array<std::size_t, 3> count{1, 2, 2};
    EXPECT_EQ(nc_get_vara_double(temporary.file, mass_variable, start.data(), count.data(), mass.data()), NC_NOERR);
    EXPECT_DOUBLE_EQ(mass[0], product.MassKg()[SpeciesIndex(product, cece::FireBulkSpecies::CO2) * 4]);
    std::size_t units_length = 0;
    ASSERT_EQ(nc_inq_attlen(temporary.file, mass_variable, "units", &units_length), NC_NOERR);
    std::string units(units_length, '\0');
    ASSERT_EQ(nc_get_att_text(temporary.file, mass_variable, "units", units.data()), NC_NOERR);
    EXPECT_EQ(units, "kg cell-1 interval-1");

    int time_bounds_variable = -1;
    ASSERT_EQ(nc_inq_varid(temporary.file, "time_bounds", &time_bounds_variable), NC_NOERR);
    std::array<double, 2> time_bounds{};
    EXPECT_EQ(nc_get_var_double(temporary.file, time_bounds_variable, time_bounds.data()), NC_NOERR);
    EXPECT_DOUBLE_EQ(time_bounds[0], static_cast<double>(metadata.interval_start.EpochSeconds()));
    EXPECT_DOUBLE_EQ(time_bounds[1], static_cast<double>(metadata.interval_end.EpochSeconds()));
}

TEST(test_fire_products, PreparedRuntimeCachesValidatedIntervalsAcrossSubsteps) {
    Kokkos::ScopeGuard kokkos;
    TemporaryProductDirectory temporary;
    const auto profile_path = temporary.path / "temporal_profile.yaml";
    {
        std::ofstream profile(profile_path);
        profile << "schema_version: 1\n"
                   "profile_id: runtime-profile\n"
                   "version: test-v1\n"
                   "time_basis: UTC\n"
                   "supported_source_cadence_seconds: 86400\n"
                   "weights:\n"
                   "  - {offset_seconds: 0, duration_seconds: 21600, weight_per_second: 0.00002314814814814815}\n"
                   "  - {offset_seconds: 21600, duration_seconds: 64800, weight_per_second: 0.00000771604938271605}\n";
        ASSERT_TRUE(profile.good());
    }
    const cece::FireProfileIdentity temporal_identity{"runtime-profile", "test-v1", cece::FireFileSha256(profile_path.string())};
    const auto product = ProductInterval("2022-07-01T00:00:00Z", "2022-07-02T00:00:00Z", cece::FireProductQuantityKind::IntervalMass,
                                         "kg/cell/interval", {5}, cece::FireCutoffMode::HostSupplied);
    const auto& source_metadata = product.Data().product_identity.common_identity.Metadata();
    const auto normalized_path = temporary.path / "interval.nc";
    cece::WriteNormalizedFireProductFile(product, {"synthetic-source", "profile", temporal_identity}, normalized_path.string());
    const auto normalized_hash = cece::FireFileSha256(normalized_path.string());
    const auto cutoff_schedule_path = temporary.path / "cutoff_schedule.yaml";
    {
        std::ofstream schedule(cutoff_schedule_path);
        schedule << "schema_version: 1\n"
                    "intervals:\n"
                    "  - {interval_start: 2022-07-01T00:00:00Z, interval_end: 2022-07-01T03:00:00Z, "
                    "availability_cutoff: 2022-07-03T00:00:00Z}\n"
                    "  - {interval_start: 2022-07-01T03:00:00Z, interval_end: 2022-07-01T06:00:00Z, "
                    "availability_cutoff: 2022-07-03T00:00:00Z}\n";
        ASSERT_TRUE(schedule.good());
    }
    const auto cutoff_schedule_hash = cece::FireFileSha256(cutoff_schedule_path.string());
    const auto manifest_path = temporary.path / "manifest.yaml";
    {
        std::ofstream manifest(manifest_path);
        manifest << "schema_version: 1\n"
                    "mode: product\n"
                    "product_adapter: rave-v2r0\n"
                    "product_time_allocation: profile\n"
                    "product_time_profile:\n"
                    "  profile_id: "
                 << temporal_identity.id << "\n"
                 << "  version: " << temporal_identity.version << "\n"
                 << "  content_sha256: " << temporal_identity.content_sha256
                 << "\n"
                    "chemistry_state: bulk\n"
                    "cutoff_mode: host_supplied\n"
                    "cutoff_schedule_sha256: "
                 << cutoff_schedule_hash
                 << "\n"
                    "sources:\n"
                    "  - source_id: synthetic-source\n"
                    "    fill_policy: unavailable\n"
                    "    acquired_at: 2022-07-01T00:00:00Z\n"
                    "    available_at: 2022-07-01T00:00:00Z\n"
                    "    content_sha256: "
                 << source_metadata.content_sha256
                 << "\n"
                    "intervals:\n"
                    "  - source_id: synthetic-source\n"
                    "    product_id: GBBEPx\n"
                    "    product_version: product-v1\n"
                    "    algorithm_version: decoder-v1\n"
                    "    variant: unscaled\n"
                    "    fill_policy: unavailable\n"
                    "    interval_start: 2022-07-01T00:00:00Z\n"
                    "    interval_end: 2022-07-02T00:00:00Z\n"
                    "    availability_cutoff: 2022-07-03T00:00:00Z\n"
                    "    cutoff_mode: host_supplied\n"
                    "    grid_sha256: "
                 << source_metadata.grid_definition->Definition().grid_sha256
                 << "\n"
                    "    source_content_sha256: "
                 << source_metadata.content_sha256
                 << "\n"
                    "    component_id: component-a\n"
                    "    path: interval.nc\n"
                    "    content_sha256: "
                 << normalized_hash << "\n";
        ASSERT_TRUE(manifest.good());
    }

    cece::FireConfig config{cece::FireInputMode::Product, cece::FireInputProvider::Prepared, cece::FireCutoffMode::HostSupplied};
    config.input_manifest = manifest_path.string();
    config.cutoff_schedule = cutoff_schedule_path.string();
    config.product_adapter = "rave-v2r0";
    config.product_time_allocation = cece::FireTimeAllocation::Profile;
    config.product_time_profile = profile_path.string();
    config.requested_species = {cece::FireBulkSpecies::CO};
    cece::RegisterPreparedFireRuntimeAdapter();
    auto adapter = cece::CreateFireRuntimeAdapter(cece::FireInputProvider::Prepared);
    ASSERT_NE(adapter, nullptr);
    adapter->SetTargetGrid(source_metadata.grid_definition);
    adapter->Initialize(config, 1, 1, 1);
    EXPECT_THROW(adapter->PrepareInterval({cece::FireUtcTime("2022-07-01T00:00:00Z"), cece::FireUtcTime("2022-07-01T03:00:00Z"),
                                           cece::FireUtcTime("2022-07-03T00:00:01Z"), 10800}),
                 std::invalid_argument);
    EXPECT_THROW(
        adapter->PrepareInterval({cece::FireUtcTime("2022-07-01T00:00:00Z"), cece::FireUtcTime("2022-07-01T02:59:59Z"), std::nullopt, 10799}),
        std::invalid_argument);
    const auto inventory_view =
        adapter->PrepareInterval({cece::FireUtcTime("2022-07-01T00:00:00Z"), cece::FireUtcTime("2022-07-01T03:00:00Z"), std::nullopt, 10800});
    ASSERT_TRUE(std::holds_alternative<std::reference_wrapper<const cece::FireBulkInventory>>(inventory_view));
    const auto& inventory = std::get<std::reference_wrapper<const cece::FireBulkInventory>>(inventory_view).get();
    ASSERT_EQ(inventory.Data().mass_kg.size(), 1);
    EXPECT_NEAR(inventory.Data().mass_kg.front(), 1.25, 1e-12);
    EXPECT_EQ(inventory.Data().component_ids, std::vector<std::string>{"component-a"});
    EXPECT_TRUE(inventory.Data().component_profiles.empty());
    EXPECT_EQ(inventory.Data().unprofiled_component_ids, std::vector<std::string>{"component-a"});
    ASSERT_TRUE(inventory.Data().identity.AppliedTemporalProfile());
    EXPECT_EQ(*inventory.Data().identity.AppliedTemporalProfile(), temporal_identity);
    const auto expected_subinterval_mass = inventory.Data().mass_kg.front();
    adapter->CommitInterval();

    config.native_diagnostic_species = {cece::FireBulkSpecies::NOX};
    auto missing_adapter = cece::CreateFireRuntimeAdapter(cece::FireInputProvider::Prepared);
    missing_adapter->SetTargetGrid(source_metadata.grid_definition);
    missing_adapter->Initialize(config, 1, 1, 1);
    EXPECT_THROW(
        missing_adapter->PrepareInterval({cece::FireUtcTime("2022-07-01T00:00:00Z"), cece::FireUtcTime("2022-07-01T03:00:00Z"), std::nullopt, 10800}),
        std::invalid_argument);
    missing_adapter->Finalize();

    std::ifstream original_input(manifest_path);
    std::string original_manifest((std::istreambuf_iterator<char>(original_input)), std::istreambuf_iterator<char>());
    original_input.close();
    auto mismatched_manifest = original_manifest;
    const auto policy_position = mismatched_manifest.find("fill_policy: unavailable");
    ASSERT_NE(policy_position, std::string::npos);
    mismatched_manifest.replace(policy_position, std::string("fill_policy: unavailable").size(), "fill_policy: assume_zero");
    std::ofstream(manifest_path) << mismatched_manifest;
    config.native_diagnostic_species.clear();
    auto source_mismatch_adapter = cece::CreateFireRuntimeAdapter(cece::FireInputProvider::Prepared);
    source_mismatch_adapter->SetTargetGrid(source_metadata.grid_definition);
    EXPECT_THROW(source_mismatch_adapter->Initialize(config, 1, 1, 1), std::invalid_argument);
    source_mismatch_adapter->Finalize();
    const auto interval_policy_position = mismatched_manifest.find("fill_policy: unavailable");
    ASSERT_NE(interval_policy_position, std::string::npos);
    mismatched_manifest.replace(interval_policy_position, std::string("fill_policy: unavailable").size(), "fill_policy: assume_zero");
    std::ofstream(manifest_path) << mismatched_manifest;
    auto mismatched_adapter = cece::CreateFireRuntimeAdapter(cece::FireInputProvider::Prepared);
    mismatched_adapter->SetTargetGrid(source_metadata.grid_definition);
    mismatched_adapter->Initialize(config, 1, 1, 1);
    EXPECT_THROW(
        mismatched_adapter->PrepareInterval({cece::FireUtcTime("2022-07-01T00:00:00Z"), cece::FireUtcTime("2022-07-01T03:00:00Z"), std::nullopt, 10800}),
        std::invalid_argument);
    mismatched_adapter->Finalize();
    std::ofstream(manifest_path) << original_manifest;

    int file = -1;
    ASSERT_EQ(nc_open(normalized_path.c_str(), NC_WRITE, &file), NC_NOERR);
    int mass_id = -1, time_id = -1, y_id = -1, oversized_id = -1, bad_mass_id = -1;
    ASSERT_EQ(nc_inq_varid(file, "fire_mass_CO", &mass_id), NC_NOERR);
    ASSERT_EQ(nc_inq_dimid(file, "time", &time_id), NC_NOERR);
    ASSERT_EQ(nc_inq_dimid(file, "y", &y_id), NC_NOERR);
    ASSERT_EQ(nc_redef(file), NC_NOERR);
    ASSERT_EQ(nc_rename_var(file, mass_id, "old_mass_CO"), NC_NOERR);
    ASSERT_EQ(nc_def_dim(file, "oversized_x", 2, &oversized_id), NC_NOERR);
    const std::array<int, 3> bad_dims{time_id, y_id, oversized_id};
    ASSERT_EQ(nc_def_var(file, "fire_mass_CO", NC_DOUBLE, 3, bad_dims.data(), &bad_mass_id), NC_NOERR);
    ASSERT_EQ(nc_enddef(file), NC_NOERR);
    ASSERT_EQ(nc_close(file), NC_NOERR);
    std::ifstream manifest_input(manifest_path);
    std::string manifest((std::istreambuf_iterator<char>(manifest_input)), std::istreambuf_iterator<char>());
    const auto hash_position = manifest.find(normalized_hash);
    ASSERT_NE(hash_position, std::string::npos);
    manifest.replace(hash_position, normalized_hash.size(), cece::FireFileSha256(normalized_path.string()));
    std::ofstream(manifest_path) << manifest;

    config.native_diagnostic_species.clear();
    auto invalid_adapter = cece::CreateFireRuntimeAdapter(cece::FireInputProvider::Prepared);
    invalid_adapter->SetTargetGrid(source_metadata.grid_definition);
    invalid_adapter->Initialize(config, 1, 1, 1);
    EXPECT_THROW(
        invalid_adapter->PrepareInterval({cece::FireUtcTime("2022-07-01T00:00:00Z"), cece::FireUtcTime("2022-07-01T03:00:00Z"), std::nullopt, 10800}),
        std::invalid_argument);
    invalid_adapter->Finalize();

    ASSERT_TRUE(std::filesystem::remove(normalized_path));
    ASSERT_TRUE(std::filesystem::remove(manifest_path));
    const auto second_inventory_view =
        adapter->PrepareInterval({cece::FireUtcTime("2022-07-01T03:00:00Z"), cece::FireUtcTime("2022-07-01T06:00:00Z"), std::nullopt, 21600});
    const auto& second_inventory = std::get<std::reference_wrapper<const cece::FireBulkInventory>>(second_inventory_view).get();
    ASSERT_EQ(second_inventory.Data().mass_kg.size(), 1);
    EXPECT_DOUBLE_EQ(second_inventory.Data().mass_kg.front(), expected_subinterval_mass);
    adapter->CommitInterval();
    adapter->Finalize();
}

TEST(test_fire_products, DecodesRaveV2r0SampleCropAndPreservesItsIntervalMasses) {
    REQUIRE_FIRE_PRODUCT_SAMPLE("RAVE-v2r0-crop.nc");
    auto options = ProductDecodeOptions("2026-07-03T00:00:00Z");
    const auto strict = cece::DecodeRaveProductFile(ProductFixturePath("RAVE-v2r0-crop.nc"), options);
    EXPECT_EQ(strict.Data().quality_state[1], cece::FireQualityState::Unavailable);
    EXPECT_DOUBLE_EQ(strict.Data().coverage_fraction[1], 0.0);
    options.fill_policy = cece::FireProductFillPolicy::AssumeZero;
    const auto product = cece::DecodeRaveProductFile(ProductFixturePath("RAVE-v2r0-crop.nc"), options);
    const auto& data = product.Data();
    const auto& metadata = data.product_identity.common_identity.Metadata();

    EXPECT_EQ(data.product_identity.product_id, "RAVE-HrlyEmiss-13km");
    EXPECT_EQ(data.product_identity.version, "v2r0");
    EXPECT_EQ(data.product_identity.variant, "unscaled");
    EXPECT_EQ(metadata.interval_start.ToString(), "2026-07-01T00:00:00Z");
    EXPECT_EQ(metadata.interval_end.ToString(), "2026-07-01T01:00:00Z");
    EXPECT_EQ(metadata.availability_cutoff.ToString(), "2026-07-03T00:00:00Z");
    EXPECT_EQ(metadata.cutoff_mode, cece::FireCutoffMode::Fixed);
    ASSERT_EQ(metadata.grid_definition->Definition().nx, 2);
    ASSERT_EQ(metadata.grid_definition->Definition().ny, 2);
    EXPECT_EQ(data.species.size(), 11);
    EXPECT_EQ(data.source_values.size(), 44);
    EXPECT_DOUBLE_EQ(data.source_values[SpeciesIndex(product, cece::FireBulkSpecies::CO2) * 4], 172479.125);
    EXPECT_DOUBLE_EQ(data.source_values[SpeciesIndex(product, cece::FireBulkSpecies::CO) * 4], 11099.603515625);
    EXPECT_DOUBLE_EQ(product.MassKg()[SpeciesIndex(product, cece::FireBulkSpecies::CO2) * 4], 172479.125);
    ASSERT_TRUE(data.optional_diagnostics.frp_mw);
    ASSERT_TRUE(data.optional_diagnostics.fre_mj);
    EXPECT_DOUBLE_EQ(data.optional_diagnostics.frp_mw->front(), 82.14042663574219);
    EXPECT_DOUBLE_EQ(data.optional_diagnostics.fre_mj->front(), 295705.53125);
    EXPECT_EQ(data.quality_state.front(), cece::FireQualityState::Observed);
    EXPECT_EQ(data.quality_state[1], cece::FireQualityState::ValidZero);
    EXPECT_DOUBLE_EQ(data.coverage_fraction[1], 1.0);
    EXPECT_EQ(data.species_availability.at(cece::FireBulkSpecies::VOC), cece::FireProductSpeciesAvailability::Available);
    EXPECT_EQ(data.species_availability.at(cece::FireBulkSpecies::PM25), cece::FireProductSpeciesAvailability::Available);
    EXPECT_EQ(data.quantity_semantics.at(cece::FireBulkSpecies::CO).kind, cece::FireProductQuantityKind::IntervalMass);
    EXPECT_EQ(data.quantity_semantics.at(cece::FireBulkSpecies::CO).units, "kg/cell/interval");
}

TEST(test_fire_products, DecodesTwentyFourConsecutiveRaveHoursWithStableGridAndReferenceMasses) {
    REQUIRE_FIRE_PRODUCT_SAMPLE("rave-24h/hour-00.nc");
    constexpr std::array<cece::FireBulkSpecies, 11> species{cece::FireBulkSpecies::CO2,  cece::FireBulkSpecies::CO,  cece::FireBulkSpecies::CH4,
                                                            cece::FireBulkSpecies::PM25, cece::FireBulkSpecies::OC,  cece::FireBulkSpecies::BC,
                                                            cece::FireBulkSpecies::SO2,  cece::FireBulkSpecies::TPM, cece::FireBulkSpecies::NH3,
                                                            cece::FireBulkSpecies::NOX,  cece::FireBulkSpecies::VOC};
    constexpr std::array<double, 11> expected_total_kg{1106144.125,        71184.0390625,      3977.9316101074219, 4368.7460021972656,
                                                       2470.5048522949219, 293.1107234954834,  558.30615997314453, 9002.6873779296875,
                                                       1514.4056396484375, 2170.4151000976562, 5303.9086608886719};
    const cece::FireUtcTime first_start("2026-07-01T00:00:00Z");
    const auto cutoff = ProductDecodeOptions("2026-07-03T00:00:00Z");
    std::array<double, 11> actual_total_kg{};
    std::set<std::string> content_hashes;
    std::string stable_grid_hash;
    cece::FireGridDefinition stable_grid;

    for (std::size_t hour = 0; hour < 24; ++hour) {
        const auto filename = std::string("rave-24h/hour-") + (hour < 10 ? "0" : "") + std::to_string(hour) + ".nc";
        const auto product = cece::DecodeRaveProductFile(ProductFixturePath(filename), cutoff);
        const auto& data = product.Data();
        const auto& metadata = data.product_identity.common_identity.Metadata();
        const auto expected_start = cece::FireUtcTime::FromEpochSeconds(first_start.EpochSeconds() + static_cast<std::int64_t>(hour) * 3600);
        const auto expected_end = cece::FireUtcTime::FromEpochSeconds(expected_start.EpochSeconds() + 3600);

        EXPECT_EQ(metadata.interval_start, expected_start);
        EXPECT_EQ(metadata.interval_end, expected_end);
        EXPECT_EQ(metadata.availability_cutoff, cutoff.availability_cutoff);
        ASSERT_EQ(data.species.size(), species.size());
        ASSERT_EQ(data.source_values.size(), species.size() * 4);
        ASSERT_TRUE(metadata.grid_definition);
        const auto& grid = metadata.grid_definition->Definition();
        if (hour == 0) {
            stable_grid_hash = grid.grid_sha256;
            stable_grid = grid;
        } else {
            EXPECT_EQ(grid.grid_sha256, stable_grid_hash);
            EXPECT_EQ(grid.longitude_deg, stable_grid.longitude_deg);
            EXPECT_EQ(grid.latitude_deg, stable_grid.latitude_deg);
            EXPECT_EQ(grid.longitude_bounds_deg, stable_grid.longitude_bounds_deg);
            EXPECT_EQ(grid.latitude_bounds_deg, stable_grid.latitude_bounds_deg);
            EXPECT_EQ(grid.area_m2, stable_grid.area_m2);
        }
        content_hashes.insert(metadata.content_sha256);

        const auto& masses = product.MassKg();
        for (std::size_t species_index = 0; species_index < species.size(); ++species_index) {
            ASSERT_EQ(data.species[species_index], species[species_index]);
            for (std::size_t cell = 0; cell < 4; ++cell) actual_total_kg[species_index] += masses[species_index * 4 + cell];
        }
    }

    EXPECT_EQ(content_hashes.size(), 24);
    for (std::size_t species_index = 0; species_index < species.size(); ++species_index) {
        EXPECT_NEAR(actual_total_kg[species_index], expected_total_kg[species_index], 1e-6);
    }
}

TEST(test_fire_products, DecodesRaveEmbeddedScaledVariantExactlyOnce) {
    REQUIRE_FIRE_PRODUCT_SAMPLE("RAVE-v2r0-crop.nc");
    auto options = ProductDecodeOptions("2026-07-03T00:00:00Z");
    options.scaling = cece::FireProductScalingKind::Applied;
    const auto scaled = cece::DecodeRaveProductFile(ProductFixturePath("RAVE-v2r0-crop.nc"), options);
    options.scaling = cece::FireProductScalingKind::Unscaled;
    const auto unscaled = cece::DecodeRaveProductFile(ProductFixturePath("RAVE-v2r0-crop.nc"), options);

    EXPECT_EQ(scaled.Data().product_identity.variant, "scaled");
    EXPECT_EQ(scaled.Data().scaling_state.kind, cece::FireProductScalingKind::Applied);
    ASSERT_TRUE(scaled.Data().scaling_state.profile);
    EXPECT_EQ(scaled.Data().scaling_state.profile->id, "RAVE-embedded-scaled-variant");
    const auto pm25_index = SpeciesIndex(scaled, cece::FireBulkSpecies::PM25) * 4;
    EXPECT_NE(scaled.Data().source_values[pm25_index], unscaled.Data().source_values[pm25_index]);
    EXPECT_DOUBLE_EQ(scaled.Data().source_values[pm25_index], 1226.1798095703125);
    EXPECT_THROW(scaled.ValidateScaling(scaled.Data().scaling_state.profile), std::invalid_argument);
}

TEST(test_fire_products, DecodesGbbepxV4r0FluxCropAndMarksReducedSpeciesSet) {
    REQUIRE_FIRE_PRODUCT_SAMPLE("GBBEPx-v4r0-crop.nc");
    auto options = ProductDecodeOptions("2023-02-26T00:00:00Z");
    const auto strict = cece::DecodeGbbepxProductFile(ProductFixturePath("GBBEPx-v4r0-crop.nc"), options);
    EXPECT_EQ(strict.Data().quality_state[1], cece::FireQualityState::Unavailable);
    EXPECT_DOUBLE_EQ(strict.Data().coverage_fraction[1], 0.0);
    options.fill_policy = cece::FireProductFillPolicy::AssumeZero;
    const auto product = cece::DecodeGbbepxProductFile(ProductFixturePath("GBBEPx-v4r0-crop.nc"), options);
    const auto& data = product.Data();
    const auto& metadata = data.product_identity.common_identity.Metadata();

    EXPECT_EQ(data.product_identity.product_id, "GBBEPx-all01GRID");
    EXPECT_EQ(data.product_identity.version, "v4r0");
    EXPECT_EQ(metadata.interval_start.ToString(), "2023-02-24T00:00:00Z");
    EXPECT_EQ(metadata.interval_end.ToString(), "2023-02-25T00:00:00Z");
    EXPECT_EQ(metadata.availability_cutoff.ToString(), "2023-02-26T00:00:00Z");
    ASSERT_EQ(metadata.grid_definition->Definition().nx, 2);
    ASSERT_EQ(metadata.grid_definition->Definition().ny, 2);
    EXPECT_EQ(metadata.grid_definition->Definition().grid_id, "GBBEPx-all01GRID-v4r0");
    EXPECT_EQ(metadata.grid_definition->Definition().longitude_convention, cece::FireLongitudeConvention::ZeroTo360);
    EXPECT_EQ(data.species.size(), 8);
    EXPECT_EQ(data.species_availability.at(cece::FireBulkSpecies::CH4), cece::FireProductSpeciesAvailability::Unavailable);
    EXPECT_EQ(data.species_availability.at(cece::FireBulkSpecies::TPM), cece::FireProductSpeciesAvailability::Unavailable);
    EXPECT_EQ(data.species_availability.at(cece::FireBulkSpecies::VOC), cece::FireProductSpeciesAvailability::Unavailable);
    EXPECT_EQ(data.species_availability.at(cece::FireBulkSpecies::CO), cece::FireProductSpeciesAvailability::Available);
    EXPECT_EQ(data.quantity_semantics.at(cece::FireBulkSpecies::CO).kind, cece::FireProductQuantityKind::Flux);
    EXPECT_EQ(data.quantity_semantics.at(cece::FireBulkSpecies::CO).units, "kg m-2 s-1");
    const auto& grid = metadata.grid_definition->Definition();
    for (std::size_t row = 0; row < grid.ny; ++row) {
        for (std::size_t column = 0; column + 1 < grid.nx; ++column) {
            const auto cell = row * grid.nx + column;
            EXPECT_DOUBLE_EQ(grid.longitude_bounds_deg[cell][1], grid.longitude_bounds_deg[cell + 1][0]);
        }
    }
    for (std::size_t row = 0; row + 1 < grid.ny; ++row) {
        for (std::size_t column = 0; column < grid.nx; ++column) {
            const auto cell = row * grid.nx + column;
            EXPECT_DOUBLE_EQ(grid.latitude_bounds_deg[cell][2], grid.latitude_bounds_deg[cell + grid.nx][0]);
        }
    }
    EXPECT_DOUBLE_EQ(data.source_values[SpeciesIndex(product, cece::FireBulkSpecies::CO) * 4], 1.463242327304215e-08);
    EXPECT_NEAR(product.MassKg()[SpeciesIndex(product, cece::FireBulkSpecies::CO) * 4], 118329.80010385235, 1e-5);
    EXPECT_EQ(data.quality_state.front(), cece::FireQualityState::Observed);
    EXPECT_EQ(data.quality_state[1], cece::FireQualityState::ValidZero);
    ASSERT_TRUE(data.optional_diagnostics.frp_mw);
    EXPECT_DOUBLE_EQ(data.optional_diagnostics.frp_mw->front(), 24.62002182006836);
    EXPECT_THROW(product.RequireSpecies({cece::FireBulkSpecies::CH4}), std::invalid_argument);
    EXPECT_THROW(product.RequireSpecies({cece::FireBulkSpecies::TPM}), std::invalid_argument);
    EXPECT_THROW(product.RequireSpecies({cece::FireBulkSpecies::VOC}), std::invalid_argument);
}

TEST(test_fire_products, RaveFillPolicyRequiresExplicitKnownSentinel) {
    for (const float fill : {-1.0F, -9999.0F}) {
        const auto path = std::filesystem::temp_directory_path() /
                          ("cece-rave-fill-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".nc");
        TemporaryProductFile temporary{path};
        ASSERT_EQ(nc_create(path.c_str(), NC_NETCDF4 | NC_CLOBBER, &temporary.file), NC_NOERR);
        int time = -1, y = -1, x = -1, edge_y = -1, edge_x = -1;
        ASSERT_EQ(nc_def_dim(temporary.file, "time", 1, &time), NC_NOERR);
        ASSERT_EQ(nc_def_dim(temporary.file, "grid_yt", 1, &y), NC_NOERR);
        ASSERT_EQ(nc_def_dim(temporary.file, "grid_xt", 2, &x), NC_NOERR);
        ASSERT_EQ(nc_def_dim(temporary.file, "grid_y", 2, &edge_y), NC_NOERR);
        ASSERT_EQ(nc_def_dim(temporary.file, "grid_x", 3, &edge_x), NC_NOERR);
        const std::array<int, 2> centers{y, x}, edges{edge_y, edge_x};
        const std::array<int, 3> dims{time, y, x};
        int lon = -1, lat = -1, lon_edge = -1, lat_edge = -1;
        ASSERT_EQ(nc_def_var(temporary.file, "grid_lont", NC_DOUBLE, 2, centers.data(), &lon), NC_NOERR);
        ASSERT_EQ(nc_def_var(temporary.file, "grid_latt", NC_DOUBLE, 2, centers.data(), &lat), NC_NOERR);
        ASSERT_EQ(nc_def_var(temporary.file, "grid_lon", NC_DOUBLE, 2, edges.data(), &lon_edge), NC_NOERR);
        ASSERT_EQ(nc_def_var(temporary.file, "grid_lat", NC_DOUBLE, 2, edges.data(), &lat_edge), NC_NOERR);
        const auto put_text = [&](int variable, const char* name, std::string_view value) {
            return nc_put_att_text(temporary.file, variable, name, value.size(), value.data());
        };
        ASSERT_EQ(put_text(NC_GLOBAL, "PRODUCT_ALGORITHM_VERSION", "v2r0"), NC_NOERR);
        ASSERT_EQ(put_text(NC_GLOBAL, "TIME_RANGE", "1 hour"), NC_NOERR);
        ASSERT_EQ(put_text(NC_GLOBAL, "time_coverage_start", "2022-07-01T00:00:00Z"), NC_NOERR);
        ASSERT_EQ(put_text(NC_GLOBAL, "time_coverage_end", "2022-07-01T00:59:59Z"), NC_NOERR);
        ASSERT_EQ(put_text(NC_GLOBAL, "date_created", "2022-07-02T00:00:00Z"), NC_NOERR);
        std::vector<int> variables;
        for (const std::string_view name : {"CO2", "CO", "CH4", "PM25", "OC", "BC", "SO2", "TPM", "NH3", "NOx", "VOCs", "FRP_MEAN", "FRE"}) {
            int variable = -1;
            ASSERT_EQ(nc_def_var(temporary.file, std::string(name).c_str(), NC_FLOAT, 3, dims.data(), &variable), NC_NOERR);
            ASSERT_EQ(nc_put_att_float(temporary.file, variable, "_FillValue", NC_FLOAT, 1, &fill), NC_NOERR);
            ASSERT_EQ(put_text(variable, "units", name == "FRP_MEAN" ? "MW" : name == "FRE" ? "MJ" : "kg"), NC_NOERR);
            variables.push_back(variable);
        }
        ASSERT_EQ(nc_enddef(temporary.file), NC_NOERR);
        const std::array<double, 2> center_lon{0.05, 0.15}, center_lat{0.05, 0.05};
        const std::array<double, 6> corner_lon{0.0, 0.1, 0.2, 0.0, 0.1, 0.2}, corner_lat{0.0, 0.0, 0.0, 0.1, 0.1, 0.1};
        ASSERT_EQ(nc_put_var_double(temporary.file, lon, center_lon.data()), NC_NOERR);
        ASSERT_EQ(nc_put_var_double(temporary.file, lat, center_lat.data()), NC_NOERR);
        ASSERT_EQ(nc_put_var_double(temporary.file, lon_edge, corner_lon.data()), NC_NOERR);
        ASSERT_EQ(nc_put_var_double(temporary.file, lat_edge, corner_lat.data()), NC_NOERR);
        const std::array<float, 2> values{1.0F, fill};
        for (const auto variable : variables) ASSERT_EQ(nc_put_var_float(temporary.file, variable, values.data()), NC_NOERR);
        ASSERT_EQ(nc_close(temporary.file), NC_NOERR);
        temporary.file = -1;

        auto options = ProductDecodeOptions("2022-07-04T00:00:00Z");
        const auto strict = cece::DecodeRaveProductFile(path.string(), options);
        EXPECT_EQ(strict.Data().quality_state[1], cece::FireQualityState::Unavailable);
        options.fill_policy = cece::FireProductFillPolicy::AssumeZero;
        const auto assumed = cece::DecodeRaveProductFile(path.string(), options);
        EXPECT_EQ(assumed.Data().quality_state[1], fill == -1.0F ? cece::FireQualityState::ValidZero : cece::FireQualityState::Unavailable);
        EXPECT_DOUBLE_EQ(assumed.Data().coverage_fraction[1], fill == -1.0F ? 1.0 : 0.0);

        ASSERT_EQ(nc_open(path.c_str(), NC_WRITE, &temporary.file), NC_NOERR);
        const std::array<std::size_t, 3> index{0, 0, 1};
        constexpr float observed = 1.0F;
        ASSERT_EQ(nc_put_var1_float(temporary.file, variables[1], index.data(), &observed), NC_NOERR);
        ASSERT_EQ(nc_close(temporary.file), NC_NOERR);
        temporary.file = -1;
        EXPECT_THROW(cece::DecodeRaveProductFile(path.string(), options), std::invalid_argument);
    }
}

void CheckGbbepxFillPolicy(float fill) {
    const auto path = std::filesystem::temp_directory_path() /
                      ("cece-gbbepx-fill-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".nc");
    TemporaryProductFile temporary{path};
    ASSERT_EQ(nc_create(path.c_str(), NC_NETCDF4 | NC_CLOBBER, &temporary.file), NC_NOERR);

    int time_dim = -1, latitude_dim = -1, longitude_dim = -1;
    ASSERT_EQ(nc_def_dim(temporary.file, "Time", 1, &time_dim), NC_NOERR);
    ASSERT_EQ(nc_def_dim(temporary.file, "Latitude", 1, &latitude_dim), NC_NOERR);
    ASSERT_EQ(nc_def_dim(temporary.file, "Longitude", 2, &longitude_dim), NC_NOERR);
    const std::array<int, 3> mass_dimensions{time_dim, latitude_dim, longitude_dim};
    const std::array<int, 1> latitude_dimensions{latitude_dim};
    const std::array<int, 1> longitude_dimensions{longitude_dim};
    int latitude_variable = -1, longitude_variable = -1;
    ASSERT_EQ(nc_def_var(temporary.file, "Latitude", NC_DOUBLE, 1, latitude_dimensions.data(), &latitude_variable), NC_NOERR);
    ASSERT_EQ(nc_def_var(temporary.file, "Longitude", NC_DOUBLE, 1, longitude_dimensions.data(), &longitude_variable), NC_NOERR);
    const auto put_text = [&](int variable, const char* name, std::string_view value) {
        return nc_put_att_text(temporary.file, variable, name, value.size(), value.data());
    };
    ASSERT_EQ(put_text(NC_GLOBAL, "PRODUCT_ALGORITHM_VERSION", "v4r0"), NC_NOERR);
    ASSERT_EQ(put_text(NC_GLOBAL, "TIME_RANGE", "day"), NC_NOERR);
    ASSERT_EQ(put_text(NC_GLOBAL, "time_coverage_start", "2022-07-01T00:00:00Z"), NC_NOERR);
    ASSERT_EQ(put_text(NC_GLOBAL, "time_coverage_end", "2022-07-01T23:59:59Z"), NC_NOERR);
    ASSERT_EQ(put_text(NC_GLOBAL, "date_created", "2022-07-02T00:00:00Z"), NC_NOERR);

    std::vector<int> emission_variables;
    for (const std::string_view name : {"CO2", "CO", "SO2", "OC", "BC", "PM2.5", "NOx", "NH3", "MeanFRP"}) {
        const std::string variable_name(name);
        int variable = -1;
        ASSERT_EQ(nc_def_var(temporary.file, variable_name.c_str(), NC_FLOAT, 3, mass_dimensions.data(), &variable), NC_NOERR);
        ASSERT_EQ(nc_put_att_float(temporary.file, variable, "_FillValue", NC_FLOAT, 1, &fill), NC_NOERR);
        ASSERT_EQ(put_text(variable, "units", name == "MeanFRP" ? "MW" : "kg s-1 m-2"), NC_NOERR);
        emission_variables.push_back(variable);
    }
    ASSERT_EQ(nc_enddef(temporary.file), NC_NOERR);

    const std::array<double, 1> latitude{0.0};
    const std::array<double, 2> longitude{0.0, 0.1};
    ASSERT_EQ(nc_put_var_double(temporary.file, latitude_variable, latitude.data()), NC_NOERR);
    ASSERT_EQ(nc_put_var_double(temporary.file, longitude_variable, longitude.data()), NC_NOERR);
    constexpr float positive = 0.00001F;
    const std::array<float, 2> values{fill, fill == 0.0F ? positive : 0.0F};
    for (const int variable : emission_variables) ASSERT_EQ(nc_put_var_float(temporary.file, variable, values.data()), NC_NOERR);
    ASSERT_EQ(nc_close(temporary.file), NC_NOERR);
    temporary.file = -1;

    const auto product = cece::DecodeGbbepxProductFile(path.string(), ProductDecodeOptions("2022-07-04T00:00:00Z"));
    EXPECT_EQ(product.Data().quality_state[0], cece::FireQualityState::Unavailable);
    EXPECT_DOUBLE_EQ(product.Data().coverage_fraction[0], 0.0);
    EXPECT_EQ(product.Data().quality_state[1], fill == 0.0F ? cece::FireQualityState::Observed : cece::FireQualityState::ValidZero);
    EXPECT_DOUBLE_EQ(product.Data().coverage_fraction[1], 1.0);
    auto assume_zero = ProductDecodeOptions("2022-07-04T00:00:00Z");
    assume_zero.fill_policy = cece::FireProductFillPolicy::AssumeZero;
    const auto assumed = cece::DecodeGbbepxProductFile(path.string(), assume_zero);
    EXPECT_EQ(assumed.Data().quality_state[0], fill == 0.0F ? cece::FireQualityState::ValidZero : cece::FireQualityState::Unavailable);
    EXPECT_DOUBLE_EQ(assumed.Data().coverage_fraction[0], fill == 0.0F ? 1.0 : 0.0);
    for (std::size_t i = 0; i < product.Data().source_values.size(); ++i) {
        EXPECT_DOUBLE_EQ(product.Data().source_values[i], i % 2 == 0 ? 0.0 : static_cast<double>(values[1]));
    }

    const auto normalized_path = std::filesystem::temp_directory_path() /
                                 ("cece-gbbepx-normalized-fill-" +
                                  std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".nc");
    TemporaryProductFile normalized{normalized_path};
    cece::WriteNormalizedFireProductFile(product, {"synthetic-fill", "uniform", std::nullopt}, normalized_path.string());
    ASSERT_EQ(nc_open(normalized_path.c_str(), NC_NOWRITE, &normalized.file), NC_NOERR);
    int coverage_variable = -1, quality_variable = -1;
    ASSERT_EQ(nc_inq_varid(normalized.file, "coverage_fraction", &coverage_variable), NC_NOERR);
    ASSERT_EQ(nc_inq_varid(normalized.file, "quality_state", &quality_variable), NC_NOERR);
    std::array<double, 2> normalized_coverage{};
    std::array<signed char, 2> normalized_quality{};
    ASSERT_EQ(nc_get_var_double(normalized.file, coverage_variable, normalized_coverage.data()), NC_NOERR);
    ASSERT_EQ(nc_get_var_schar(normalized.file, quality_variable, normalized_quality.data()), NC_NOERR);
    EXPECT_DOUBLE_EQ(normalized_coverage[0], 0.0);
    EXPECT_EQ(normalized_quality[0], 3);
    EXPECT_DOUBLE_EQ(normalized_coverage[1], 1.0);
    EXPECT_EQ(normalized_quality[1], fill == 0.0F ? 0 : 2);

    ASSERT_EQ(nc_open(path.c_str(), NC_WRITE, &temporary.file), NC_NOERR);
    const std::array<std::size_t, 3> selected{0, 0, 1};
    for (const int variable : emission_variables) ASSERT_EQ(nc_put_var1_float(temporary.file, variable, selected.data(), &positive), NC_NOERR);
    ASSERT_EQ(nc_close(temporary.file), NC_NOERR);
    temporary.file = -1;
    auto options = ProductDecodeOptions("2022-07-04T00:00:00Z");
    options.window = cece::FireProductDecodeWindow{1, 0, 1, 1};
    const auto cropped = cece::DecodeGbbepxProductFile(path.string(), options);
    ASSERT_EQ(cropped.Data().quality_state.size(), 1);
    EXPECT_EQ(cropped.Data().quality_state[0], cece::FireQualityState::Observed);
    EXPECT_DOUBLE_EQ(cropped.Data().source_values[SpeciesIndex(cropped, cece::FireBulkSpecies::CO)], static_cast<double>(positive));
}

TEST(test_fire_products, GbbepxFillPolicyRequiresExplicitKnownSentinel) {
    CheckGbbepxFillPolicy(-9999.9F);
    CheckGbbepxFillPolicy(0.0F);
}

TEST(test_fire_products, DecodesGbbepxV5r0UsingTheDailyV4GridAndSpeciesLayout) {
    REQUIRE_FIRE_PRODUCT_SAMPLE("GBBEPx-v4r0-crop.nc");
    const auto path = std::filesystem::temp_directory_path() /
                      ("cece-gbbepx-v5r0-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".nc");
    std::filesystem::copy_file(ProductFixturePath("GBBEPx-v4r0-crop.nc"), path);

    int file = -1;
    ASSERT_EQ(nc_open(path.c_str(), NC_WRITE, &file), NC_NOERR);
    ASSERT_EQ(nc_redef(file), NC_NOERR);
    ASSERT_EQ(nc_put_att_text(file, NC_GLOBAL, "PRODUCT_ALGORITHM_VERSION", 4, "v5r0"), NC_NOERR);
    ASSERT_EQ(nc_enddef(file), NC_NOERR);
    ASSERT_EQ(nc_close(file), NC_NOERR);

    const auto product = cece::DecodeGbbepxProductFile(path.string(), ProductDecodeOptions("2023-02-26T00:00:00Z"));
    std::filesystem::remove(path);
    const auto& data = product.Data();
    const auto& metadata = data.product_identity.common_identity.Metadata();

    EXPECT_EQ(data.product_identity.version, "v5r0");
    ASSERT_TRUE(metadata.grid_definition);
    EXPECT_EQ(metadata.grid_definition->Definition().grid_id, "GBBEPx-all01GRID-v5r0");
    EXPECT_EQ(data.species.size(), 8);
    EXPECT_EQ(data.quantity_semantics.at(cece::FireBulkSpecies::CO).units, "kg m-2 s-1");
    EXPECT_DOUBLE_EQ(data.source_values[SpeciesIndex(product, cece::FireBulkSpecies::CO) * 4], 1.463242327304215e-08);
}

TEST(test_fire_products, GbbepxRejectsInconsistentFillAcrossSpecies) {
    REQUIRE_FIRE_PRODUCT_SAMPLE("GBBEPx-v4r0-crop.nc");
    TemporaryProductDirectory temporary;
    const auto path = temporary.path / "inconsistent.nc";
    std::filesystem::copy_file(ProductFixturePath("GBBEPx-v4r0-crop.nc"), path);
    int file = -1, variable = -1;
    ASSERT_EQ(nc_open(path.c_str(), NC_WRITE, &file), NC_NOERR);
    ASSERT_EQ(nc_inq_varid(file, "CO", &variable), NC_NOERR);
    double fill = 0;
    ASSERT_EQ(nc_get_att_double(file, variable, "_FillValue", &fill), NC_NOERR);
    const std::array<std::size_t, 3> index{0, 0, 0};
    ASSERT_EQ(nc_put_var1_double(file, variable, index.data(), &fill), NC_NOERR);
    ASSERT_EQ(nc_close(file), NC_NOERR);
    auto options = ProductDecodeOptions("2023-02-26T00:00:00Z");
    EXPECT_THROW(cece::DecodeGbbepxProductFile(path.string(), options), std::invalid_argument);
    options.fill_policy = cece::FireProductFillPolicy::AssumeZero;
    EXPECT_THROW(cece::DecodeGbbepxProductFile(path.string(), options), std::invalid_argument);
}

TEST(test_fire_products, GbbepxDatelineCropKeepsNormalizedCentersAndFiniteCellAreas) {
    REQUIRE_FIRE_PRODUCT_SAMPLE("GBBEPx-v4r0-dateline-crop.nc");
    const auto product =
        cece::DecodeGbbepxProductFile(ProductFixturePath("GBBEPx-v4r0-dateline-crop.nc"), ProductDecodeOptions("2023-02-26T00:00:00Z"));
    const auto& grid = product.Data().product_identity.common_identity.Metadata().grid_definition->Definition();

    ASSERT_EQ(grid.longitude_deg.size(), 4);
    EXPECT_NEAR(grid.longitude_deg[0], 359.9, 2e-5);
    EXPECT_DOUBLE_EQ(grid.longitude_deg[1], 0.0);
    EXPECT_TRUE(std::all_of(grid.area_m2.begin(), grid.area_m2.end(), [](double area) { return std::isfinite(area) && area > 0; }));
    EXPECT_TRUE(std::all_of(grid.longitude_bounds_deg.begin(), grid.longitude_bounds_deg.end(), [](const auto& bounds) {
        return std::all_of(bounds.begin(), bounds.end(), [](double longitude) { return longitude >= 0 && longitude <= 360; });
    }));
}

TEST(test_fire_products, ProductDecodersRejectUnsupportedScalingAndWindows) {
    REQUIRE_FIRE_PRODUCT_SAMPLE("GBBEPx-v4r0-crop.nc");
    REQUIRE_FIRE_PRODUCT_SAMPLE("RAVE-v2r0-crop.nc");
    cece::FireProductDecodeOptions scaled;
    scaled.availability_cutoff = cece::FireUtcTime("2023-02-26T00:00:00Z");
    scaled.scaling = cece::FireProductScalingKind::Applied;
    EXPECT_THROW(cece::DecodeGbbepxProductFile(ProductFixturePath("GBBEPx-v4r0-crop.nc"), scaled), std::invalid_argument);

    cece::FireProductDecodeOptions outside;
    outside.availability_cutoff = cece::FireUtcTime("2026-07-03T00:00:00Z");
    outside.window = cece::FireProductDecodeWindow{2, 0, 1, 1};
    EXPECT_THROW(cece::DecodeRaveProductFile(ProductFixturePath("RAVE-v2r0-crop.nc"), outside), std::invalid_argument);
}

TEST(test_fire_products, ProductDecodersRequireExplicitAvailabilityCutoff) {
    REQUIRE_FIRE_PRODUCT_SAMPLE("GBBEPx-v4r0-crop.nc");
    REQUIRE_FIRE_PRODUCT_SAMPLE("RAVE-v2r0-crop.nc");
    EXPECT_THROW(cece::DecodeRaveProductFile(ProductFixturePath("RAVE-v2r0-crop.nc")), std::invalid_argument);
    EXPECT_THROW(cece::DecodeGbbepxProductFile(ProductFixturePath("GBBEPx-v4r0-crop.nc")), std::invalid_argument);
}

TEST(test_fire_products, OverlappingProductVariantsAreRejectedRegardlessOfVersion) {
    const auto first =
        ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {1});
    auto second_data = first.Data();
    second_data.product_identity.version = "product-v2";
    second_data.product_identity.variant = "scaled";
    auto second_metadata = second_data.product_identity.common_identity.Metadata();
    second_metadata.product_version = "product-v2";
    second_data.product_identity.common_identity = cece::FireInputIdentity(std::move(second_metadata));
    const cece::FireProductEmissionsInterval second(std::move(second_data));
    EXPECT_THROW(cece::ValidateFireProductIntervalSet({std::cref(first), std::cref(second)}), std::invalid_argument);

    const auto next =
        ProductInterval("2022-07-01T01:00:00Z", "2022-07-01T02:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {1});
    EXPECT_NO_THROW(cece::ValidateFireProductIntervalSet({std::cref(first), std::cref(next)}));
}

TEST(test_fire_products, ScalingIdentityIsPreservedAndRepeatedApplicationRejected) {
    auto data =
        ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {10}).Data();
    const cece::FireProfileIdentity scaling{"synthetic-scale", "1", std::string(64, 'c')};
    data.scaling_state = {cece::FireProductScalingKind::Applied, scaling};
    const cece::FireProductEmissionsInterval scaled(std::move(data));
    EXPECT_EQ(scaled.Data().scaling_state.profile->id, "synthetic-scale");
    EXPECT_NO_THROW(scaled.ValidateScaling(std::nullopt));
    EXPECT_THROW(scaled.ValidateScaling(scaling), std::invalid_argument);
}

TEST(test_fire_products, ExactTargetProductBypassesBulkChemistryMapping) {
    auto data =
        ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {0}).Data();
    data.quality_state = {cece::FireQualityState::Observed};
    data.chemistry_state = cece::FireProductChemistryState::TargetSpecific;
    data.target_identity = cece::FireProductTargetIdentity{"CB6", "revision-7"};
    data.target_fields = {{"FIRE_CO", "kg"}};
    data.target_mass_kg = {5};
    data.species.clear();
    for (auto& [species, availability] : data.species_availability) {
        (void)species;
        availability = cece::FireProductSpeciesAvailability::Unavailable;
    }
    data.quantity_semantics.clear();
    data.source_values.clear();
    data.mass_kg.clear();
    const cece::FireProductEmissionsInterval product(std::move(data));
    const auto target = product.ToTargetSpecificInventory("CB6", "revision-7");
    EXPECT_EQ(target.target_id, "CB6");
    EXPECT_EQ(target.target_version, "revision-7");
    ASSERT_EQ(target.fields.size(), 1);
    EXPECT_EQ(target.fields[0].target_species, "FIRE_CO");
    EXPECT_EQ(target.fields[0].unit, "kg");
    EXPECT_DOUBLE_EQ(target.mass_kg[0], 5);
    EXPECT_THROW(product.ToTargetSpecificInventory("CB6", "wrong-revision"), std::invalid_argument);
}

TEST(test_fire_products, FRPDiagnosticsRemainNonAuthoritativeForProductMass) {
    auto data =
        ProductInterval("2022-07-01T00:00:00Z", "2022-07-01T01:00:00Z", cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval", {12}).Data();
    data.optional_diagnostics.frp_mw = std::vector<double>{100};
    const cece::FireProductEmissionsInterval product(std::move(data));
    ASSERT_TRUE(product.Data().optional_diagnostics.frp_mw);
    EXPECT_DOUBLE_EQ(product.MassKg()[0], 12);
}

}  // namespace
