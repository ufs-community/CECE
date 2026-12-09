/**
 * @file test_stream_key_extends_handle_key.cpp
 * @brief Property-based tests for the StreamKey/HandleKey two-level keying.
 *
 * Feature: regrid-per-stream, Property 5: StreamKey extends HandleKey
 * (shared-handle, split-plan)
 *
 * Amendment 1 introduces a coarser HandleKey for the file-scoped caches
 * (amio_handles_, file_nt_cache_), while StreamKey is redefined as
 * HandleKey(cfg) + "|" + cfg.mapalgo and keys the regrid plan cache. The
 * consequence is that two variables reading the same file/manifest share one
 * open handle set and one record count even when they request a different
 * mapalgo, but they still get separate regrid plans. HandleKey tracks every
 * field BuildManifestContent consumes:
 * input_file_path + data_model + kind + format + worker_threads + staging_buffer_count +
 * staging_buffer_capacity_bytes + prefetch_depth.
 *
 * Properties tested:
 *   1. Vary ONLY mapalgo: HandleKey is shared (-> shared handle + record count)
 *      but StreamKey differs (-> separate plans).
 *   2. Vary a manifest field (input_file_path / data_model / kind / format /
 *      amio_worker_threads / amio_staging_buffer_count /
 *      amio_staging_buffer_capacity_bytes / amio_prefetch_depth) so the
 *      manifest tuple differs: BOTH HandleKey and StreamKey differ.
 *   3. Structural: StreamKey(cfg) == HandleKey(cfg) + "|" + cfg.mapalgo.
 *
 * **Validates: Requirements 11.4, 11.5, 11.6**
 */

#include <gtest/gtest.h>
#include <rapidcheck.h>
#include <rapidcheck/gtest.h>

#include <string>

#include "cece/cece_driver_facade.hpp"
#include "stream_config_generator.hpp"

namespace fs = std::filesystem;

namespace cece {

// ============================================================================
// Test-only friend shim (self-contained to this translation unit).
//
// Both StreamKey and HandleKey are PRIVATE static members of
// CeceDriverOrchestrator. The class declares `friend struct
// StreamKeyExtendsAccess;` so this Property 5 test can invoke both private
// statics without altering their signature, logic, or visibility. It touches
// no production code path.
//
// This shim is deliberately given a name DISTINCT from the shims used by the
// sibling Amendment 1 tests (StreamKeyTestAccess in
// tests/test_stream_key_properties.cpp, HandleKeyTestAccess in the parallel
// task 11.1 test tests/test_handle_key_properties.cpp). Each test is compiled
// into its own executable, so this unique name guarantees the translation
// units never collide (no ODR / duplicate-symbol issue) even if they were
// ever linked together.
// ============================================================================
struct StreamKeyExtendsAccess {
    static std::string HKey(const cece::StreamConfig& cfg) {
        return CeceDriverOrchestrator::HandleKey(cfg);
    }
    static std::string SKey(const cece::StreamConfig& cfg) {
        return CeceDriverOrchestrator::StreamKey(cfg);
    }
};

// ============================================================================
// Property 5a: Vary ONLY mapalgo -> shared HandleKey, distinct StreamKey.
// Feature: regrid-per-stream, Property 5: StreamKey extends HandleKey
// (shared-handle, split-plan)
// **Validates: Requirements 11.4, 11.5**
//
// Two configs identical in every manifest field but differing in mapalgo
// produce the SAME HandleKey (so they share one open handle set and one file
// record count) and DIFFERENT StreamKeys (so their regrid plans split). The
// "|" separator ban keeps the StreamKey concatenation unambiguous.
// ============================================================================
RC_GTEST_PROP(StreamKeyExtends, Property5_MapalgoOnlySharesHandleSplitsStream, ()) {
    StreamConfig a = *genStreamConfig();
    StreamConfig b = a;  // identical in every field, including mapalgo

    // Give b a different mapalgo than a.
    b.mapalgo = *rc::gen::arbitrary<std::string>();

    // Guard: neither mapalgo may contain the reserved separator, so the
    // StreamKey concatenation (HandleKey + "|" + mapalgo) stays unambiguous.
    RC_PRE(a.mapalgo.find('|') == std::string::npos);
    RC_PRE(b.mapalgo.find('|') == std::string::npos);

    // Only meaningful when the two mapalgo values actually differ.
    RC_PRE(a.mapalgo != b.mapalgo);

    // Same manifest tuple -> same HandleKey (shared handle + record count).
    RC_ASSERT(StreamKeyExtendsAccess::HKey(a) == StreamKeyExtendsAccess::HKey(b));

    // Different mapalgo -> different StreamKey (separate regrid plans).
    RC_ASSERT(StreamKeyExtendsAccess::SKey(a) != StreamKeyExtendsAccess::SKey(b));
}

// ============================================================================
// Property 5b: Vary a manifest field -> BOTH HandleKey and StreamKey differ.
// Feature: regrid-per-stream, Property 5: StreamKey extends HandleKey
// (shared-handle, split-plan)
// **Validates: Requirements 11.6**
//
// When the manifest tuple (input_file_path, data_model, kind, format, amio_worker_threads,
// amio_staging_buffer_count, amio_staging_buffer_capacity_bytes,
// amio_prefetch_depth) differs, both the coarser HandleKey and the finer
// StreamKey differ. The "|" separator ban on the string manifest fields keeps
// both concatenations unambiguous.
// ============================================================================
RC_GTEST_PROP(StreamKeyExtends, Property5_ManifestFieldDiffersBothKeysDiffer, ()) {
    StreamConfig a = *genStreamConfig();
    StreamConfig b = *genStreamConfig();

    // Keep mapalgo identical so any key difference is attributable to the
    // manifest tuple, not mapalgo.
    b.mapalgo = a.mapalgo;

    // Ban the reserved separator from the string manifest fields so
    // the eight-field HandleKey concatenation is injective on the tuple.
    RC_PRE(a.input_file_path.string().find('|') == std::string::npos);
    RC_PRE(a.data_model.find('|') == std::string::npos);
    RC_PRE(a.kind.find('|') == std::string::npos);
    RC_PRE(a.format.find('|') == std::string::npos);
    RC_PRE(b.input_file_path.string().find('|') == std::string::npos);
    RC_PRE(b.data_model.find('|') == std::string::npos);
    RC_PRE(b.kind.find('|') == std::string::npos);
    RC_PRE(b.format.find('|') == std::string::npos);

    // Only meaningful when the manifest tuple actually differs in some field.
    RC_PRE(a.input_file_path != b.input_file_path || a.data_model != b.data_model || a.kind != b.kind || a.format != b.format ||
           a.amio_worker_threads != b.amio_worker_threads || a.amio_staging_buffer_count != b.amio_staging_buffer_count ||
           a.amio_staging_buffer_capacity_bytes != b.amio_staging_buffer_capacity_bytes || a.amio_prefetch_depth != b.amio_prefetch_depth);

    // Manifest tuple differs -> HandleKey differs (separate handle + count).
    RC_ASSERT(StreamKeyExtendsAccess::HKey(a) != StreamKeyExtendsAccess::HKey(b));

    // ... and therefore StreamKey (HandleKey + "|" + mapalgo) differs too.
    RC_ASSERT(StreamKeyExtendsAccess::SKey(a) != StreamKeyExtendsAccess::SKey(b));
}

TEST(StreamKeyExtends, KindOrFormatAloneChangesBothKeys) {
    StreamConfig point;
    point.input_file_path = "emissions.nc";
    point.kind = "point";
    point.format = "point_nc";
    point.mapalgo = "passthrough";

    StreamConfig other_kind = point;
    other_kind.kind = "grid";
    EXPECT_NE(StreamKeyExtendsAccess::HKey(point), StreamKeyExtendsAccess::HKey(other_kind));
    EXPECT_NE(StreamKeyExtendsAccess::SKey(point), StreamKeyExtendsAccess::SKey(other_kind));

    StreamConfig other_format = point;
    other_format.format = "volcano_rc";
    EXPECT_NE(StreamKeyExtendsAccess::HKey(point), StreamKeyExtendsAccess::HKey(other_format));
    EXPECT_NE(StreamKeyExtendsAccess::SKey(point), StreamKeyExtendsAccess::SKey(other_format));
}

// ============================================================================
// Property 5c: Structural relationship StreamKey = HandleKey + "|" + mapalgo.
// Feature: regrid-per-stream, Property 5: StreamKey extends HandleKey
// (shared-handle, split-plan)
// **Validates: Requirements 11.4, 11.5**
//
// For any config, StreamKey is exactly HandleKey extended by "|" + mapalgo.
// This is the invariant that makes the shared-handle / split-plan behavior
// hold: everything is shared at the HandleKey level, and the plan splits only
// when mapalgo differs.
// ============================================================================
RC_GTEST_PROP(StreamKeyExtends, Property5_StreamKeyIsHandleKeyPlusMapalgoPlusStreamGridspecFile, ()) {
    const StreamConfig cfg = *genStreamConfig();
    const std::string expected = StreamKeyExtendsAccess::HKey(cfg) + "|" + cfg.mapalgo + "|" + cfg.input_gridspec_file.string() + "|" +
                                 cfg.source_geometry.longitude_variable + "|" + cfg.source_geometry.latitude_variable + "|" +
                                 std::to_string(static_cast<int>(cfg.source_geometry.reconstruction));
    RC_ASSERT(StreamKeyExtendsAccess::SKey(cfg) == expected);
}

}  // namespace cece
