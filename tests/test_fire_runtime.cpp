// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>
#include <mpi.h>
#include <netcdf.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

#include "../src/driver/cece_fire_amio.hpp"
#include "cece/cece_c_api.h"
#include "cece/cece_fire_input.hpp"
#include "cece/cece_fire_io.hpp"
#include "cece/cece_fire_runtime.hpp"
#include "cece/cece_internal.hpp"
#include "cece/cece_physics_factory.hpp"
#include "cece/physics/cece_fire.hpp"
#include "conf/config.hpp"
#include "support/cece_fire_test_fixtures.hpp"

namespace {
using namespace cece::test::fire;

constexpr std::string_view kAbcSha256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

cece::FireBulkInventory ProviderInventory(std::string content_hash = std::string(kAbcSha256), std::string start = "2022-07-01T00:00:00Z",
                                          std::string end = "2022-07-01T01:00:00Z", std::string cutoff = "2022-07-02T00:00:00Z") {
    auto grid = std::make_shared<const cece::FireGrid>(cece::FireGridDefinition{"provider-grid",
                                                                                std::string(64, 'b'),
                                                                                1,
                                                                                1,
                                                                                {0.0},
                                                                                {0.0},
                                                                                {{{-1, 1, 1, -1}}},
                                                                                {{{-1, -1, 1, 1}}},
                                                                                {25.0},
                                                                                "EPSG:4326",
                                                                                cece::FireLongitudeConvention::Minus180To180});
    const cece::FireProfileIdentity profile{"synthetic", "1", std::string(64, 'c')};
    return cece::FireBulkInventory(
        {cece::FireInputIdentity({1, "source", "product-1", "algorithm-1", "delivery-1", std::move(content_hash), cece::FireUtcTime(start),
                                  cece::FireUtcTime(end), cece::FireUtcTime("2022-07-01T00:00:00Z"), cece::FireUtcTime("2022-07-01T00:00:00Z"),
                                  cece::FireUtcTime(cutoff), cece::FireCutoffMode::Fixed, grid}),
         {cece::FireBulkSpecies::CO},
         {"component"},
         {{"component", {profile, profile}}},
         {5.0},
         {cece::FireQualityState::Observed},
         {1.0},
         {std::string(64, 'd')},
         std::nullopt,
         std::nullopt,
         std::nullopt,
         std::nullopt,
         std::nullopt});
}

struct ProviderFile {
    std::string path;
    ProviderFile() {
        char name[] = "/tmp/cece-fire-provider-XXXXXX";
        const int descriptor = mkstemp(name);
        if (descriptor < 0) throw std::runtime_error("Cannot create provider test file");
        close(descriptor);
        path = name;
        Write("abc");
    }
    ~ProviderFile() {
        std::remove(path.c_str());
    }
    void Write(std::string_view bytes) const {
        std::ofstream output(path, std::ios::binary);
        output << bytes;
        if (!output) throw std::runtime_error("Cannot write provider test file");
    }
};

TEST(test_fire_runtime, AmioFireReadsAreBoundedAndRankLocal) {
    int rank = 0, size = 0;
    ASSERT_EQ(MPI_Comm_rank(MPI_COMM_WORLD, &rank), MPI_SUCCESS);
    ASSERT_EQ(MPI_Comm_size(MPI_COMM_WORLD, &size), MPI_SUCCESS);
    constexpr std::size_t width = 700001;
    for (int active_rank = 0; active_rank < size; ++active_rank) {
        const auto read_file = [&] {
            ProviderFile file;
            int nc = -1, y = -1, x = -1, variable = -1;
            ASSERT_EQ(nc_create(file.path.c_str(), NC_NETCDF4 | NC_CLOBBER, &nc), NC_NOERR);
            ASSERT_EQ(nc_def_dim(nc, "y", 3, &y), NC_NOERR);
            ASSERT_EQ(nc_def_dim(nc, "x", width, &x), NC_NOERR);
            const std::array<int, 2> dims{y, x};
            ASSERT_EQ(nc_def_var(nc, "values", NC_DOUBLE, 2, dims.data(), &variable), NC_NOERR);
            ASSERT_EQ(nc_enddef(nc), NC_NOERR);
            std::vector<double> expected(3 * width);
            for (std::size_t i = 0; i < expected.size(); ++i) expected[i] = static_cast<double>(i + 17 * rank);
            ASSERT_EQ(nc_put_var_double(nc, variable, expected.data()), NC_NOERR);
            ASSERT_EQ(nc_close(nc), NC_NOERR);
            cece::fire_io::Input input(file.path);
            const auto actual = input.Read("values", {0, 1}, {3, width - 2}, {"y", "x"});
            ASSERT_EQ(actual.size(), 3 * (width - 2));
            for (std::size_t y_index = 0; y_index < 3; ++y_index) {
                for (std::size_t x_index = 0; x_index < width - 2; ++x_index) {
                    if (actual[y_index * (width - 2) + x_index] != expected[y_index * width + x_index + 1]) {
                        ADD_FAILURE() << "incorrect value at " << y_index << ", " << x_index;
                        break;
                    }
                }
            }
            EXPECT_THROW(input.Read("values", {0, 0}, {3, width + 1}, {"y", "x"}), std::invalid_argument);
            EXPECT_THROW(input.Read("values", {0, 0}, {3, width}, {"x", "y"}), std::invalid_argument);
        };
        if (rank == active_rank) {
            try {
                read_file();
            } catch (const std::exception& error) {
                ADD_FAILURE() << error.what();
            }
        }
        ASSERT_EQ(MPI_Barrier(MPI_COMM_WORLD), MPI_SUCCESS);
    }
}

TEST(test_fire_runtime, AmioNormalizedWriterIsRankLocal) {
    int rank = 0;
    ASSERT_EQ(MPI_Comm_rank(MPI_COMM_WORLD, &rank), MPI_SUCCESS);
    if (rank == 0) {
        const auto write_file = [&] {
            ProviderFile file;
            // NetCDF treats backslashes as path separators, even on Unix.
            const auto quoted_path = file.path + " \"quoted\" #.nc";
            std::filesystem::rename(file.path, quoted_path);
            file.path = quoted_path;
            auto inventory = ProviderInventory();
            cece::FireProductEmissionsIntervalData data({"source", "product-1", "unscaled", inventory.Data().identity});
            data.species = {cece::FireBulkSpecies::CO};
            for (const auto species : cece::kFireBulkSpecies) {
                data.species_availability.emplace(species, species == cece::FireBulkSpecies::CO ? cece::FireProductSpeciesAvailability::Available
                                                                                                : cece::FireProductSpeciesAvailability::Unavailable);
            }
            data.quantity_semantics.emplace(cece::FireBulkSpecies::CO,
                                            cece::FireProductQuantitySemantics{cece::FireProductQuantityKind::IntervalMass, "kg/cell/interval"});
            data.source_values = {5};
            data.quality_state = {cece::FireQualityState::Observed};
            data.coverage_fraction = {1};
            cece::FireProductEmissionsInterval product(std::move(data));
            const std::string source_id = "source \"quoted\" \\ #\nnext";
            cece::WriteNormalizedFireProductFile(product, {source_id, "uniform", std::nullopt}, file.path);
            cece::fire_io::Input input(file.path);
            EXPECT_EQ(input.GlobalText("source_manifest_id"), source_id);
            EXPECT_EQ(input.ReadSpecies("fire_mass_CO", 0, 0, 1, 1, "time", "y", "x"), std::vector<double>{5});
        };
        try {
            write_file();
        } catch (const std::exception& error) {
            ADD_FAILURE() << error.what();
        }
    }
    ASSERT_EQ(MPI_Barrier(MPI_COMM_WORLD), MPI_SUCCESS);
}

TEST(test_fire_runtime, ContentVerificationUsesKnownSha256AndReadsChangedFiles) {
    EXPECT_EQ(cece::FireContentSha256(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(cece::FireContentSha256("abc"), kAbcSha256);
    EXPECT_EQ(cece::FireContentSha256(std::string(1000000, 'a')), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    const std::string binary("a\0b", 3);
    EXPECT_NE(cece::FireContentSha256(binary), cece::FireContentSha256("a"));
    ProviderFile file;
    EXPECT_EQ(cece::FireFileSha256(file.path), kAbcSha256);
    file.Write(binary);
    EXPECT_EQ(cece::FireFileSha256(file.path), cece::FireContentSha256(binary));
    file.Write("");
    EXPECT_EQ(cece::FireFileSha256(file.path), cece::FireContentSha256(""));
    file.Write(std::string(1000000, 'a'));
    EXPECT_EQ(cece::FireFileSha256(file.path), cece::FireContentSha256(std::string(1000000, 'a')));
    EXPECT_THROW(cece::FireFileSha256(file.path + ".missing"), std::runtime_error);
}

TEST(test_fire_runtime, AmioStreamsBytesInBoundedChunksAndPropagatesFailures) {
    ProviderFile file;
    const std::string bytes = std::string(65536, 'a') + std::string("\0b", 2);
    file.Write(bytes);
    struct State {
        std::string bytes;
        std::size_t chunks = 0;
        std::size_t largest = 0;
    } state;
    const auto receive = [](const void* data, std::size_t size, void* context) -> amio_status_t {
        auto& current = *static_cast<State*>(context);
        current.bytes.append(static_cast<const char*>(data), size);
        current.largest = std::max(current.largest, size);
        ++current.chunks;
        return AMIO_OK;
    };
    EXPECT_EQ(amio_stream_file(file.path.c_str(), receive, &state), AMIO_OK);
    EXPECT_EQ(state.bytes, bytes);
    EXPECT_EQ(state.chunks, 2);
    EXPECT_LE(state.largest, 65536);
    const auto reject = [](const void*, std::size_t, void*) -> amio_status_t { return AMIO_ERR_INVALID_POLICY; };
    EXPECT_EQ(amio_stream_file(file.path.c_str(), reject, nullptr), AMIO_ERR_INVALID_POLICY);
    EXPECT_EQ(amio_stream_file(nullptr, receive, &state), AMIO_ERR_INVALID_INPUT);
    EXPECT_EQ(amio_stream_file(file.path.c_str(), nullptr, &state), AMIO_ERR_INVALID_INPUT);
    EXPECT_EQ(amio_stream_file((file.path + ".missing").c_str(), receive, &state), AMIO_ERR_BACKEND_FAILURE);
    file.Write("");
    state = {};
    EXPECT_EQ(amio_stream_file(file.path.c_str(), receive, &state), AMIO_OK);
    EXPECT_EQ(state.chunks, 0);
}

TEST(test_fire_runtime, AmioProfileLoadingAndHashingAreRankLocal) {
    int rank = 0;
    ASSERT_EQ(MPI_Comm_rank(MPI_COMM_WORLD, &rank), MPI_SUCCESS);
    if (rank == 0) {
        try {
            const auto path = std::string(CECE_SOURCE_DIR) + "/tests/data/fire/synthetic_target_profile.yaml";
            const auto profile = cece::LoadFireTargetProfile(path, "SYNTHETIC", "test-v1");
            EXPECT_EQ(profile.identity.content_sha256, cece::FireFileSha256(path));
        } catch (const std::exception& error) {
            ADD_FAILURE() << error.what();
        }
    }
    ASSERT_EQ(MPI_Barrier(MPI_COMM_WORLD), MPI_SUCCESS);
}

TEST(test_fire_runtime, RegisteredFireSchemeMapsBulkMassAndExportsSurfaceFlux) {
    cece::RegisterFireProfileLoader();
    cece::PhysicsSchemeConfig scheme_config;
    scheme_config.name = "fire";
    auto scheme = cece::PhysicsFactory::CreateScheme(scheme_config);
    ASSERT_NE(scheme, nullptr);
    auto* fire_scheme = dynamic_cast<cece::FireScheme*>(scheme.get());
    ASSERT_NE(fire_scheme, nullptr);

    const auto profile_path = std::string(CECE_SOURCE_DIR) + "/tests/data/fire/synthetic_target_profile.yaml";
    auto options = conf::Config::from_string(
        "chemistry_state: bulk\n"
        "target_id: SYNTHETIC\n"
        "target_version: test-v1\n"
        "fire_mapping_file: " +
        profile_path + "\nrequested_species: [CO]\n");
    fire_scheme->Initialize(options.root(), nullptr);
    EXPECT_EQ(fire_scheme->ExportFieldNames(), std::vector<std::string>{"FIRE_CO"});
    const auto inventory = ProviderInventory();
    fire_scheme->StageBorrowedBulkInventory(inventory);

    cece::CeceImportState imports;
    cece::CeceExportState exports;
    exports.fields.emplace("FIRE_CO", cece::DualView3D("FIRE_CO", 1, 1, 1));
    fire_scheme->Run(imports, exports);
    auto output = exports.fields.at("FIRE_CO").view_host();
    EXPECT_NEAR(output(0, 0, 0), 5.0 / (25.0 * 3600.0), 1e-14);
    EXPECT_THROW(fire_scheme->Run(imports, exports), std::runtime_error);
}

TEST(test_fire_runtime, RegisteredProfileLoaderValidatesTargetIdentity) {
    cece::RegisterFireProfileLoader();
    EXPECT_NO_THROW(cece::RegisterFireProfileLoader());
    const auto path = std::string(CECE_SOURCE_DIR) + "/tests/data/fire/synthetic_target_profile.yaml";
    EXPECT_EQ(cece::LoadRegisteredFireTargetProfile(path, "SYNTHETIC", "test-v1").target_id, "SYNTHETIC");
    EXPECT_THROW(cece::LoadRegisteredFireTargetProfile(path, "SYNTHETIC", "wrong-version"), std::invalid_argument);
    EXPECT_THROW(cece::RegisterFireTargetProfileLoader(cece::LoadFireTargetProfile), std::logic_error);
}

TEST(test_fire_runtime, OmittedRequestedSpeciesUsesCanonicalDefault) {
    cece::RegisterFireProfileLoader();
    cece::FireScheme scheme;
    const auto path = std::string(CECE_SOURCE_DIR) + "/tests/data/fire/synthetic_target_profile.yaml";
    auto defaults = conf::Config::from_string("target_id: SYNTHETIC\ntarget_version: test-v1\nfire_mapping_file: " + path + "\n");
    EXPECT_NO_THROW(scheme.Initialize(defaults.root(), nullptr));
    auto empty = conf::Config::from_string("target_id: SYNTHETIC\ntarget_version: test-v1\nfire_mapping_file: " + path + "\nrequested_species: []\n");
    EXPECT_THROW(scheme.Initialize(empty.root(), nullptr), std::invalid_argument);
}

TEST(test_fire_runtime, TargetSpecificExportsOnlyLocalBandAndClearsUpperLevels) {
    auto grid = std::make_shared<const cece::FireGrid>(cece::FireGridDefinition{"band-grid",
                                                                                std::string(64, 'b'),
                                                                                1,
                                                                                2,
                                                                                {0, 0},
                                                                                {-1, 1},
                                                                                {{{-1, 1, 1, -1}, {-1, 1, 1, -1}}},
                                                                                {{{-2, -2, 0, 0}, {0, 0, 2, 2}}},
                                                                                {25, 50},
                                                                                "EPSG:4326",
                                                                                cece::FireLongitudeConvention::Minus180To180});
    auto metadata = ProviderInventory().Data().identity.Metadata();
    metadata.grid_definition = grid;
    cece::FireScheme scheme;
    auto options = conf::Config::from_string("chemistry_state: target_specific\ntarget_id: mechanism-a\ntarget_version: 3\n");
    scheme.Initialize(options.root(), nullptr);
    scheme.StageTargetSpecificInventory({cece::FireInputIdentity(metadata), "mechanism-a", "3", {{"CO", "kg"}}, {5, 20}});
    cece::CeceImportState imports;
    cece::CeceExportState exports;
    exports.j0 = 1;
    exports.ny_local = 1;
    exports.fields.emplace("FIRE_CO", cece::DualView3D("FIRE_CO", 1, 1, 4));
    auto& output = exports.fields.at("FIRE_CO");
    auto host = output.view_host();
    for (int k = 0; k < 4; ++k) host(0, 0, k) = 9;
    output.modify_host();
    scheme.Run(imports, exports);
    EXPECT_NEAR(host(0, 0, 0), 20.0 / (50.0 * 3600.0), 1e-14);
    for (int k = 1; k < 4; ++k) EXPECT_DOUBLE_EQ(host(0, 0, k), 0);
}

TEST(test_fire_runtime, TwoRankFireExportsUseEachRanksLocalBand) {
    int rank = 0, size = 1;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &size);
    ASSERT_LE(size, 2);

    auto grid = std::make_shared<const cece::FireGrid>(cece::FireGridDefinition{"mpi-band-grid",
                                                                                std::string(64, 'b'),
                                                                                1,
                                                                                2,
                                                                                {0, 0},
                                                                                {-1, 1},
                                                                                {{{-1, 1, 1, -1}, {-1, 1, 1, -1}}},
                                                                                {{{-2, -2, 0, 0}, {0, 0, 2, 2}}},
                                                                                {25, 50},
                                                                                "EPSG:4326",
                                                                                cece::FireLongitudeConvention::Minus180To180});
    auto metadata = ProviderInventory().Data().identity.Metadata();
    metadata.grid_definition = grid;

    cece::FireScheme scheme;
    auto options = conf::Config::from_string("chemistry_state: target_specific\ntarget_id: mechanism-a\ntarget_version: 3\n");
    scheme.Initialize(options.root(), nullptr);
    scheme.StageTargetSpecificInventory(
        {cece::FireInputIdentity(metadata), "mechanism-a", "3", {{"CO", "kg"}}, rank == 0 ? std::vector<double>{5, 20} : std::vector<double>{5, 20}});

    cece::CeceExportState exports;
    exports.j0 = rank;
    exports.ny_local = 1;
    exports.fields.emplace("FIRE_CO", cece::DualView3D("FIRE_CO", 1, 1, 4));
    cece::CeceImportState imports;
    scheme.Run(imports, exports);

    auto& output = exports.fields.at("FIRE_CO");
    auto host = output.view_host();
    const double expected = rank == 0 ? 5.0 / (25.0 * 3600.0) : 20.0 / (50.0 * 3600.0);
    EXPECT_NEAR(host(0, 0, 0), expected, 1e-14);
    for (int k = 1; k < 4; ++k) EXPECT_DOUBLE_EQ(host(0, 0, k), 0);
}

TEST(test_fire_runtime, NativeDiagnosticsRemainSeparateFromMappedEmissions) {
    cece::RegisterFireProfileLoader();
    cece::FireScheme scheme;
    auto options = conf::Config::from_string(
        "chemistry_state: bulk\n"
        "target_id: SYNTHETIC\n"
        "target_version: test-v1\n"
        "fire_mapping_file: " +
        std::string(CECE_SOURCE_DIR) +
        "/tests/data/fire/synthetic_target_profile.yaml\nrequested_species: [CO]\nnative_diagnostic_species: [PM25, NOX, VOC]\n");
    scheme.Initialize(options.root(), nullptr);
    EXPECT_EQ(scheme.ExportFieldNames(), (std::vector<std::string>{"FIRE_CO", "FIRE_NATIVE_PM25", "FIRE_NATIVE_NOX", "FIRE_NATIVE_VOC"}));

    auto data = ProviderInventory().Data();
    data.species = {cece::FireBulkSpecies::CO, cece::FireBulkSpecies::PM25, cece::FireBulkSpecies::NOX, cece::FireBulkSpecies::VOC,
                    cece::FireBulkSpecies::BC};
    data.mass_kg = {5, 6, 7, 8, 2};
    data.native_diagnostic_species = {cece::FireBulkSpecies::PM25, cece::FireBulkSpecies::NOX, cece::FireBulkSpecies::VOC};
    cece::FireBulkInventory inventory(data);
    const auto profile =
        cece::LoadFireTargetProfile(std::string(CECE_SOURCE_DIR) + "/tests/data/fire/synthetic_target_profile.yaml", "SYNTHETIC", "test-v1");
    EXPECT_THROW(cece::MapFireBulkInventory(inventory, profile, {cece::FireBulkSpecies::NOX}), std::invalid_argument);
    data.native_diagnostic_species.clear();
    EXPECT_THROW((void)cece::FireBulkInventory{data}, std::invalid_argument);

    scheme.StageBorrowedBulkInventory(inventory);
    cece::CeceImportState imports;
    cece::CeceExportState exports;
    for (const auto& name : scheme.ExportFieldNames()) exports.fields.emplace(name, cece::DualView3D(name, 1, 1, 1));
    scheme.Run(imports, exports);
    for (const auto& [name, mass] :
         std::vector<std::pair<std::string, double>>{{"FIRE_CO", 5}, {"FIRE_NATIVE_PM25", 6}, {"FIRE_NATIVE_NOX", 7}, {"FIRE_NATIVE_VOC", 8}}) {
        EXPECT_NEAR(exports.fields.at(name).view_host()(0, 0, 0), mass / (25.0 * 3600.0), 1e-14);
    }
}

TEST(test_fire_runtime, TargetSpecificFireInventoryBypassesBulkMappingForExactTarget) {
    cece::FireScheme scheme;
    auto options = conf::Config::from_string(
        "chemistry_state: target_specific\n"
        "target_id: mechanism-a\n"
        "target_version: 3\n");
    scheme.Initialize(options.root(), nullptr);
    auto inventory = ProviderInventory();
    scheme.StageTargetSpecificInventory({inventory.Data().identity, "mechanism-a", "3", {{"CO", "kg"}}, {5.0}});

    cece::CeceImportState imports;
    cece::CeceExportState exports;
    exports.fields.emplace("FIRE_CO", cece::DualView3D("FIRE_CO", 1, 1, 1));
    scheme.Run(imports, exports);
    auto output = exports.fields.at("FIRE_CO").view_host();
    EXPECT_NEAR(output(0, 0, 0), 5.0 / (25.0 * 3600.0), 1e-14);
}

class MockFireRuntimeAdapter final : public cece::FireRuntimeAdapter {
   public:
    explicit MockFireRuntimeAdapter(bool* finalized_out = nullptr) : finalized_out(finalized_out) {}

    void Initialize(const cece::FireConfig&, int, int, int) override {
        initialized = true;
    }

    cece::FireRuntimeInventoryView PrepareInterval(const cece::FireRuntimeIntervalRequest&) override {
        prepared = true;
        if (fail_prepare) throw std::runtime_error("mock interval preparation failure");
        return std::cref(inventory);
    }

    void CommitInterval() override {
        committed = true;
        if (fail_commit) throw std::runtime_error("mock interval commit failure");
    }

    void AbortInterval() noexcept override {
        aborted = true;
    }

    void Finalize() override {
        finalized = true;
        if (finalized_out) *finalized_out = true;
        if (fail_finalize) throw std::runtime_error("mock adapter finalization failure");
    }

    cece::FireBulkInventory inventory{ProviderInventory()};
    bool initialized = false;
    bool prepared = false;
    bool committed = false;
    bool aborted = false;
    bool finalized = false;
    bool fail_finalize = false;
    bool fail_prepare = false;
    bool fail_commit = false;
    bool* finalized_out = nullptr;
};

std::string FireSchemeOptions() {
    return "chemistry_state: bulk\n"
           "target_id: SYNTHETIC\n"
           "target_version: test-v1\n"
           "fire_mapping_file: " +
           std::string(CECE_SOURCE_DIR) + "/tests/data/fire/synthetic_target_profile.yaml\nrequested_species: [CO]\n";
}

MockFireRuntimeAdapter* ConfigureCoreFireRuntime(cece::CeceInternalData& state, bool fail_prepare = false, bool fail_commit = false) {
    cece::RegisterFireProfileLoader();
    cece::PhysicsSchemeConfig config;
    config.name = "fire";
    config.refresh_interval_seconds = 3600;
    config.fire = cece::FireConfig{cece::FireInputMode::Product, cece::FireInputProvider::Prepared, cece::FireCutoffMode::Fixed};
    config.fire->availability_cutoff = cece::FireUtcTime("2022-07-02T00:00:00Z");
    config.options = conf::Config::from_string(FireSchemeOptions()).root();
    state.config.physics_schemes.push_back(config);

    auto scheme = std::make_unique<cece::FireScheme>();
    scheme->Initialize(config.options, nullptr);
    state.active_schemes.push_back(std::move(scheme));
    state.clock = std::make_unique<cece::CeceClock>("2022-07-01T00:00:00", "2022-07-01T01:00:00", 3600,
                                                    std::vector<cece::ClockComponent>{{cece::ComponentType::kPhysicsScheme, "fire", 3600}});
    state.nx = state.ny = state.ny_local = state.nz = 1;
    state.export_state.fields.emplace("FIRE_CO", cece::DualView3D("FIRE_CO", 1, 1, 1));

    auto adapter = std::make_unique<MockFireRuntimeAdapter>();
    adapter->fail_prepare = fail_prepare;
    adapter->fail_commit = fail_commit;
    auto* mock = adapter.get();
    adapter->Initialize(*config.fire, 1, 1, 1);
    auto* fire_scheme = static_cast<cece::FireScheme*>(state.active_schemes.back().get());
    fire_scheme->ConfigureRuntime(*adapter, *config.fire);
    state.fire_runtime_adapter = std::move(adapter);
    state.fire_runtime_initialized = true;
    return mock;
}

class ThrowingPhysicsScheme final : public cece::PhysicsScheme {
   public:
    void Initialize(const conf::Value&, cece::CeceDiagnosticManager*) override {}
    void Run(cece::CeceImportState&, cece::CeceExportState&) override {
        throw std::runtime_error("intentional failure after fire scheme");
    }
};

TEST(test_fire_runtime, PreparedRuntimeAdapterIsRegisteredAndDuplicateRegistrationFails) {
    cece::RegisterPreparedFireRuntimeAdapter();
    EXPECT_NO_THROW(cece::RegisterPreparedFireRuntimeAdapter());
    auto adapter = cece::CreateFireRuntimeAdapter(cece::FireInputProvider::Prepared);
    ASSERT_NE(adapter, nullptr);
    EXPECT_THROW(cece::RegisterFireRuntimeAdapter(cece::FireInputProvider::Prepared, []() { return std::make_unique<MockFireRuntimeAdapter>(); }),
                 std::logic_error);
}

TEST(test_fire_runtime, UtcTimestampCanBeDerivedFromClockEpochSeconds) {
    const cece::FireUtcTime start("2022-07-01T00:00:00Z");
    const auto end = cece::FireUtcTime::FromEpochSeconds(start.EpochSeconds() + 3600);
    EXPECT_EQ(end.ToString(), "2022-07-01T01:00:00Z");
    EXPECT_THROW(cece::FireUtcTime::FromEpochSeconds(std::numeric_limits<std::int64_t>::max()), std::invalid_argument);
}

TEST(test_fire_runtime, FireExportDescriptorsRequireConfiguredFieldsAndFluxUnits) {
    cece::RegisterFireProfileLoader();
    const auto bulk_config = conf::Config::from_string(FireSchemeOptions());
    cece::FireScheme bulk_scheme;
    bulk_scheme.Initialize(bulk_config.root(), nullptr);

    cece::CeceConfig output_config;
    output_config.output_config.enabled = true;
    output_config.output_config.fields.push_back({"FIRE_CO", {{"units", "kg m-2 s-1"}}});
    EXPECT_NO_THROW(cece::ValidateFireExportDescriptors(output_config, bulk_scheme));

    auto invalid_units = output_config;
    invalid_units.output_config.fields = cece::CeceOutputFieldCollection{};
    invalid_units.output_config.fields.push_back({"FIRE_CO", {{"units", "kg"}}});
    EXPECT_THROW(cece::ValidateFireExportDescriptors(invalid_units, bulk_scheme), std::invalid_argument);

    cece::CeceConfig nuopc_config;
    nuopc_config.nuopc.export_fields.emplace_back("FIRE_CO", cece::NuopcFieldSpec{"fire carbon monoxide", "kg m-2 s-1", ""});
    EXPECT_NO_THROW(cece::ValidateFireExportDescriptors(nuopc_config, bulk_scheme));
    nuopc_config.nuopc.export_fields.front().second.units.clear();
    EXPECT_THROW(cece::ValidateFireExportDescriptors(nuopc_config, bulk_scheme), std::invalid_argument);

    const auto target_options = conf::Config::from_string("chemistry_state: target_specific\ntarget_id: MECHANISM\ntarget_version: v1\n");
    cece::FireScheme target_scheme;
    target_scheme.Initialize(target_options.root(), nullptr);
    cece::CeceConfig target_config;
    target_config.output_config.enabled = true;
    target_config.output_config.fields.push_back({"FIRE_CO", {{"units", "kg m-2 s-1"}}});
    EXPECT_NO_THROW(cece::ValidateFireExportDescriptors(target_config, target_scheme));
}

TEST(test_fire_runtime, CoreCommitsPreparedFireOnlyAfterExportSyncSucceeds) {
    cece::CeceInternalData state;
    auto* adapter = ConfigureCoreFireRuntime(state);
    int rc = -1;
    cece_core_run(&state, 0, 0, &rc);
    EXPECT_EQ(rc, 1);
    EXPECT_TRUE(adapter->prepared);
    EXPECT_TRUE(adapter->committed);
    EXPECT_FALSE(adapter->aborted);
    EXPECT_NEAR(state.export_state.fields.at("FIRE_CO").view_host()(0, 0, 0), 5.0 / (25.0 * 3600.0), 1e-14);
}

TEST(test_fire_runtime, CoreAbortsPreparedFireWhenCommitFails) {
    cece::CeceInternalData state;
    auto* adapter = ConfigureCoreFireRuntime(state, false, true);
    int rc = 0;
    cece_core_run(&state, 0, 0, &rc);
    EXPECT_EQ(rc, -1);
    EXPECT_TRUE(adapter->prepared);
    EXPECT_TRUE(adapter->committed);
    EXPECT_TRUE(adapter->aborted);
}

TEST(test_fire_runtime, CorePropagatesPreparationFailureAndAbortsAdapter) {
    cece::CeceInternalData state;
    auto* adapter = ConfigureCoreFireRuntime(state, true);
    int rc = 0;
    cece_core_run(&state, 0, 0, &rc);
    EXPECT_EQ(rc, -1);
    EXPECT_TRUE(adapter->prepared);
    EXPECT_FALSE(adapter->committed);
    EXPECT_TRUE(adapter->aborted);
}

TEST(test_fire_runtime, CoreAbortsPreparedFireWhenLaterPhysicsSchemeThrows) {
    cece::CeceInternalData state;
    auto* adapter = ConfigureCoreFireRuntime(state);

    cece::PhysicsSchemeConfig failing_config;
    failing_config.name = "failing";
    failing_config.refresh_interval_seconds = 3600;
    state.config.physics_schemes.push_back(failing_config);
    state.active_schemes.push_back(std::make_unique<ThrowingPhysicsScheme>());
    state.clock = std::make_unique<cece::CeceClock>("2022-07-01T00:00:00", "2022-07-01T01:00:00", 3600,
                                                    std::vector<cece::ClockComponent>{{cece::ComponentType::kPhysicsScheme, "fire", 3600},
                                                                                      {cece::ComponentType::kPhysicsScheme, "failing", 3600}});

    int rc = 0;
    cece_core_run(&state, 0, 0, &rc);
    EXPECT_EQ(rc, -1);
    EXPECT_TRUE(adapter->prepared);
    EXPECT_FALSE(adapter->committed);
    EXPECT_TRUE(adapter->aborted);
}

TEST(test_fire_runtime, CoreRunWithoutFireKeepsLegacyUnconditionalPath) {
    cece::CeceInternalData state;
    int rc = -1;
    cece_core_run(&state, 0, 0, &rc);
    EXPECT_EQ(rc, 0);
    EXPECT_EQ(state.fire_runtime_adapter, nullptr);
}

TEST(test_fire_runtime, FireRequiresClockedRunStep) {
    cece::CeceInternalData state;
    auto* adapter = ConfigureCoreFireRuntime(state);
    state.clock.reset();

    int rc = 0;
    cece_core_run(&state, 0, 0, &rc);
    EXPECT_EQ(rc, -1);
    EXPECT_FALSE(adapter->prepared);
    EXPECT_FALSE(adapter->committed);
}

TEST(test_fire_runtime, CoreFinalizesInitializedFireAdapterAndReportsCleanupFailure) {
    bool finalized = false;
    auto* state = new cece::CeceInternalData();
    auto adapter = std::make_unique<MockFireRuntimeAdapter>(&finalized);
    state->fire_runtime_adapter = std::move(adapter);
    state->fire_runtime_initialized = true;
    int rc = -1;
    cece_core_finalize(state, &rc);
    EXPECT_EQ(rc, 0);
    EXPECT_TRUE(finalized);

    finalized = false;
    state = new cece::CeceInternalData();
    auto failing_adapter = std::make_unique<MockFireRuntimeAdapter>(&finalized);
    failing_adapter->fail_finalize = true;
    state->fire_runtime_adapter = std::move(failing_adapter);
    state->fire_runtime_initialized = true;
    rc = 0;
    cece_core_finalize(state, &rc);
    EXPECT_EQ(rc, -2);
    EXPECT_TRUE(finalized);
}

TEST(test_fire_runtime, FixtureDeviceRoundTripRetainsEachSpeciesBudget) {
    const auto grid = MakeGrid(2, 2, {25.0, 50.0, 75.0, 100.0});
    const auto areas = Kokkos::create_mirror_view_and_copy(Kokkos::HostSpace{}, grid.area_m2);
    EXPECT_DOUBLE_EQ(areas(1, 0), 75.0);
    std::vector<double> masses;
    for (double total : kExpectedMassKg) {
        for (double fraction : {0.1, 0.2, 0.3, 0.4}) {
            masses.push_back(total * fraction);
        }
    }
    const auto field = MakeMassField(grid, masses);
    for (std::size_t s = 0; s < kSpecies.size(); ++s) {
        EXPECT_NEAR(SpeciesBudgetKg(field, s), kExpectedMassKg[s], kRelativeTolerance * kExpectedMassKg[s]);
    }
}

TEST(test_fire_runtime, FixtureRejectsInvalidGridAndMassRatherThanFillingZeros) {
    EXPECT_THROW(MakeGrid(0, 1, {}), std::invalid_argument);
    EXPECT_THROW(MakeGrid(2, 2, {1.0}), std::invalid_argument);
    EXPECT_THROW(MakeGrid(1, 1, {0.0}), std::invalid_argument);
    EXPECT_THROW(MakeGrid(1, 1, {std::numeric_limits<double>::quiet_NaN()}), std::invalid_argument);
    const auto grid = MakeGrid(1, 1, {1.0});
    EXPECT_THROW(MakeMassField(grid, {}), std::invalid_argument);
    std::vector<double> masses(kSpecies.size(), 0.0);
    const auto zero = MakeMassField(grid, masses);
    EXPECT_NEAR(SpeciesBudgetKg(zero, 0), 0.0, kZeroAbsoluteTolerance);
    EXPECT_THROW(SpeciesBudgetKg(zero, kSpecies.size()), std::invalid_argument);
    masses[0] = -1.0;
    EXPECT_THROW(MakeMassField(grid, masses), std::invalid_argument);
    masses[0] = std::numeric_limits<double>::infinity();
    EXPECT_THROW(MakeMassField(grid, masses), std::invalid_argument);
}
}  // namespace
