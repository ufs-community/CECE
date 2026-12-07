#ifndef CECE_INTERNAL_HPP
#define CECE_INTERNAL_HPP

#include <Kokkos_Core.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "cece/cece_clock.hpp"
#include "cece/cece_config.hpp"
#include "cece/cece_data_ingestor.hpp"
#include "cece/cece_diagnostics.hpp"
#include "cece/cece_fire_runtime.hpp"
#include "cece/cece_local_time.hpp"
#include "cece/cece_provenance.hpp"
#include "cece/cece_stacking_engine.hpp"
#include "cece/cece_state.hpp"
#include "cece/physics_scheme.hpp"

namespace cece {

/**
 * @brief Internal data structure persisted across ESMF phases.
 */
struct CeceInternalData {
    CeceConfig config;                                                                        ///< Parsed CECE configuration.
    std::unique_ptr<StackingEngine> stacking_engine;                                          ///< Optimized compute engine.
    std::unique_ptr<CeceDiagnosticManager> diagnostic_manager;                                ///< Diagnostic manager.
    std::vector<std::unique_ptr<PhysicsScheme>> active_schemes;                               ///< List of active physics plugins.
    CeceImportState import_state;                                                             ///< Input data views.
    CeceExportState export_state;                                                             ///< Output emission views.
    CeceDataIngestor ingestor;                                                                ///< Hybrid data ingestor.
    ProvenanceTracker provenance;                                                             ///< Emission provenance tracker.
    Kokkos::View<double***, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace> default_mask;  ///< Persistent 1.0 mask.
    bool kokkos_initialized_here = false;                                                     ///< Flag to track if this component initialized Kokkos.
    bool advertised = false;                                                                  ///< Flag to track if the Advertise phase has run.
    bool standalone_mode = false;                                                             ///< True when running via the single-model driver.
    int step_count = 0;                                        ///< Current time step counter for output frequency gating.
    std::string start_time_iso8601;                            ///< Start time in ISO 8601 format for output.
    std::unique_ptr<CeceClock> clock;                          ///< Clock for per-component refresh interval scheduling.
    std::unique_ptr<FireRuntimeAdapter> fire_runtime_adapter;  ///< Provider-specific fire input adapter.
    std::shared_ptr<const FireGrid> fire_target_grid;          ///< Rectilinear surface grid supplied by the standalone driver.
    std::int64_t fire_last_committed_elapsed_seconds = 0;      ///< End of the last successfully exported fire interval.
    std::int64_t fire_pending_elapsed_seconds = 0;             ///< End of the interval currently awaiting commit.
    bool fire_interval_pending = false;                        ///< A prepared fire interval awaits successful state synchronization.
    bool fire_runtime_initialized = false;                     ///< The configured adapter completed Phase 2 initialization.

    /// Local-time service. Null when local_time is disabled —
    /// temporal scaling then takes the exact pre-feature UTC scalar path.
    std::unique_ptr<LocalTimeService> local_time;

    // Cached metadata
    int nx = 0, ny = 0, nz = 0;                     ///< Cached grid dimensions (ny is the GLOBAL latitude count).
    int ny_local = 0;                               ///< This rank's owned latitude band height (== ny on a single rank).
    int j0 = 0;                                     ///< Global latitude index of the first row this rank owns (band start).
    bool band_geometry_set = false;                 ///< Whether the driver supplied decomposition before Phase 2.
    std::vector<std::string> esmf_fields;           ///< Internal names of fields to ingest from ESMF.
    std::vector<std::string> external_esmf_fields;  ///< External names of fields to ingest.
    std::vector<std::string> realized_fields;       ///< Fields already added to export state (for multi-cycle support).
    std::vector<std::string> unique_input_fields;   ///< List of all unique input fields required by configuration.

    // Field data pointers and metadata
    std::vector<void*> field_pointers;                                ///< Data pointers for ESMF fields (one per species).
    std::vector<std::string> field_names;                             ///< Names of fields corresponding to field_pointers.
    std::unordered_map<std::string, double*> persistent_export_ptrs;  ///< Map of variable names to their raw unmanaged persistent host pointers.
    std::unordered_map<std::string, double*>
        persistent_diagnostic_ptrs;  ///< Diagnostic names to caller-owned (ESMF) host buffers synced every advance.
};

}  // namespace cece

#endif  // CECE_INTERNAL_HPP
