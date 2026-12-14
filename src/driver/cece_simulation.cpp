// SPDX-License-Identifier: Apache-2.0
// Copyright (c) HELM Project Contributors

/**
 * @file cece_simulation.cpp
 * @brief Implementation of the shared simulation lifecycle (CeceSimulation).
 *
 * Everything that must be byte-identical between the C++ standalone driver
 * and the NUOPC cap lives here: the fixed initialization ordering, the
 * band-local export-field registration, the ingest-at-step-start /
 * stamp-at-step-end time convention, the completion signal, and the teardown
 * sequence. This logic was previously inline in src/main.cpp; relocating it
 * here makes the cap's adoption of the same behavior structural rather than
 * a parallel reimplementation.
 */

#include "cece/cece_simulation.hpp"

#include <mpi.h>

#include <Kokkos_Core.hpp>
#include <algorithm>
#include <cstring>
#include <ctime>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "cece/cece_config.hpp"
#include "cece/cece_driver_facade.hpp"
#include "cece/cece_fatal.hpp"
#include "cece/cece_internal.hpp"
#include "cece/cece_logger.hpp"

namespace fs = std::filesystem;

// CECE Core C-linkage lifecycle functions (framework-free C ABI, declared
// the same way the standalone driver has always declared them).
#include "cece/cece_c_api.h"

extern "C" {
void cece_core_set_band_geometry(void* data_ptr, int ny_local, int j0, int* rc);
void cece_core_writer_initialize_with_coords(void* data_ptr, int nx, int ny, int nz, const double* lon_coords, int lon_len, const double* lat_coords,
                                             int lat_len, const char* start_time_iso8601, int start_time_len, int mpi_comm_f, int* rc);
void cece_core_write_step(void* data_ptr, double time_seconds, int step_index, int* rc);
void cece_core_set_export_field(void* data_ptr, const char* name, int name_len, const double* field_data, int nx, int ny, int nz, int* rc);
void cece_core_set_import_field(void* data_ptr, const char* name, int name_len, const double* field_data, int nx, int ny, int nz, int* rc);
void cece_core_local_time_init(void* data_ptr, int nx, int ny, int nz, const double* lon_coords, int lon_len, const double* lat_coords, int lat_len,
                               int mpi_comm_f, int* rc);
}  // extern "C"

namespace cece {

namespace {

/// Wall-clock decomposition of an ISO8601 "YYYY-MM-DDTHH:MM:SS" string.
/// Mirrors CeceClock::DecomposeTime (gmtime semantics, dow 0=Sunday). The
/// core clock owns the authoritative hour/DOW/month for physics; these
/// values are passed to cece_core_run for the framework-free path and for
/// diagnostics only.
void DecomposeIso8601(const std::string& iso, int& hour, int& day_of_week) {
    hour = 0;
    day_of_week = 1;
    if (iso.size() < 19) {
        return;
    }
    std::tm tm{};
    tm.tm_year = std::stoi(iso.substr(0, 4)) - 1900;
    tm.tm_mon = std::stoi(iso.substr(5, 2)) - 1;
    tm.tm_mday = std::stoi(iso.substr(8, 2));
    hour = std::stoi(iso.substr(11, 2));
    tm.tm_hour = hour;
    tm.tm_min = std::stoi(iso.substr(14, 2));
    tm.tm_sec = std::stoi(iso.substr(17, 2));
    const std::time_t epoch = timegm(&tm);
    std::tm* gm = std::gmtime(&epoch);
    if (gm) {
        day_of_week = gm->tm_wday;
    }
}

}  // namespace

std::unique_ptr<CeceSimulation> CeceSimulation::create(const fs::path& config_path, const GridSpec& grid, MPI_Comm comm, int* rc_out) {
    if (rc_out) {
        *rc_out = 0;
    }
    // Backs the C ABI (cece_sim_create): no exception may cross it. The body
    // lives in create_internal; any throw becomes a logged failure return,
    // and the unwinding unique_ptr finalizes whatever state was allocated.
    try {
        return create_internal(config_path, grid, comm, rc_out);
    } catch (const std::exception& e) {
        CECE_LOG_ERROR(std::string{"[SIM] initialization threw: "} + e.what());
        if (rc_out) {
            *rc_out = -1;
        }
        return nullptr;
    }
}

std::unique_ptr<CeceSimulation> CeceSimulation::create_internal(const fs::path& config_path, const GridSpec& grid, MPI_Comm comm, int* rc_out) {
    auto fail = [&](int code, const std::string& msg) {
        CECE_LOG_ERROR("[SIM] " + msg);
        if (rc_out) {
            *rc_out = code;
        }
        return std::unique_ptr<CeceSimulation>(nullptr);
    };

    try {
        grid.validate();
    } catch (const std::exception& e) {
        return fail(-1, std::string("invalid grid specification: ") + e.what());
    }

    // The configured vertical layer count must be consistent with the input
    // data's declared levels; a mismatch is a loud failure, never a silent
    // reinterpretation of the vertical dimension.
    try {
        validate_nz_against_streams(config_path, grid.nz);
    } catch (const std::exception& e) {
        return fail(-1, e.what());
    }

    // Non-const locals: cece_core_initialize_p2 takes int* (by-reference ABI)
    // even though it only reads them.
    int nx = grid.nx;
    int ny = grid.ny;
    int nz = grid.nz;
    const int mpi_comm_f = MPI_Comm_c2f(comm);

    // The unique_ptr `sim` unwinds on any throw below, whose destructor
    // finalizes whatever core/driver state was already allocated; create()
    // converts the exception itself into the failure return.
    // 1. Configuration path + run logging (shared with both drivers so the
    //    banner/log behavior is identical regardless of launch path).
    cece_set_config_file_path(config_path.c_str(), static_cast<int>(config_path.string().length()));
    cece_run_log_setup(config_path.c_str(), static_cast<int>(config_path.string().length()));

    auto sim = std::unique_ptr<CeceSimulation>(new CeceSimulation());
    sim->config_path_ = config_path;
    sim->grid_ = grid;
    sim->comm_ = comm;

    int rc = 0;

    // 2. Phase 1: allocate internal structures (StackingEngine, DiagnosticManager).
    cece_core_initialize_p1(&sim->core_data_ptr_, &rc);
    if (rc < 0) {
        return fail(rc, "cece_core_initialize_p1 failed with rc=" + std::to_string(rc));
    }

    // 3. Realize: validate and lock configuration.
    cece_core_realize(sim->core_data_ptr_, &rc);
    if (rc < 0) {
        return fail(rc, "cece_core_realize failed with rc=" + std::to_string(rc));
    }

    sim->band_ = BandDecomposition::compute(ny, comm);
    cece_core_set_band_geometry(sim->core_data_ptr_, sim->band_.ny_local, sim->band_.j0, &rc);
    if (rc < 0) {
        return fail(rc, "cece_core_set_band_geometry failed with rc=" + std::to_string(rc));
    }

    // 4. Phase 2: complete grid binding (dynamically sized).
    cece_core_initialize_p2(sim->core_data_ptr_, &nx, &ny, &nz, &rc);
    if (rc < 0) {
        return fail(rc, "cece_core_initialize_p2 failed with rc=" + std::to_string(rc));
    }

    const cece::CeceConfig parsed_config = cece::ParseConfig(config_path);

    // 5. Register the export fields configured for output with persistent
    //    memory buffers, via the parsed config — the single authoritative
    //    interpretation of output.fields. Data fields only: the collection
    //    also carries the writer-managed coordinate variables.
    //
    //    Buffers are band-local (nx x ny_local x nz): the core writes back
    //    only the rank's band via SyncAndCopyState, and the writer assembles
    //    the global field at output time. On a single rank ny_local == ny,
    //    byte-identical to the replicated allocation.

    for (const cece::CeceOutputField& field : parsed_config.output_config.fields.GetDataFields()) {
        std::vector<double>& buffer = sim->export_buffers_[field.name] =
            std::vector<double>(static_cast<std::size_t>(nx) * sim->band_.ny_local * nz, 0.0);
        cece_core_set_export_field(sim->core_data_ptr_, field.name.c_str(), static_cast<int>(field.name.length()), buffer.data(), nx,
                                   sim->band_.ny_local, nz, &rc);
        if (rc < 0) {
            return fail(rc, "cece_core_set_export_field failed for '" + field.name + "' with rc=" + std::to_string(rc));
        }
    }

    // 5b. Publish the destination grid coordinates as band-local LAT/LON import
    //     fields so physics schemes (e.g. the GEOS-12 sea salt deep-lake mask)
    //     consume per-cell lat/lon aligned with this rank's compute band. The
    //     publication lives in the shared facade so the standalone driver and
    //     the NUOPC cap behave identically.
    if (sim->band_.ny_local > 0) {
        const std::size_t band_cells = static_cast<std::size_t>(nx) * sim->band_.ny_local;
        std::vector<double> lon2d(band_cells);
        std::vector<double> lat2d(band_cells);
        const double* lon = grid.lon_coords.data();
        const double* lat = grid.lat_coords.data();
        if (grid.topology == GridTopology::Unstructured) {
            // Unstructured / single-row mesh (ny == 1): each of the nx cells carries its own lon and lat.
            for (int i = 0; i < nx; ++i) {
                lon2d[i] = lon[i];
                lat2d[i] = lat[i];
            }
        } else if (grid.topology == GridTopology::Curvilinear) {
            // 2-D per-cell coordinates flattened row-major (index i + j*nx).
            for (int jrel = 0; jrel < sim->band_.ny_local; ++jrel) {
                const std::size_t jglob = static_cast<std::size_t>(sim->band_.j0) + static_cast<std::size_t>(jrel);
                for (int i = 0; i < nx; ++i) {
                    const std::size_t idx = static_cast<std::size_t>(i) + static_cast<std::size_t>(nx) * jrel;
                    const std::size_t src = static_cast<std::size_t>(i) + static_cast<std::size_t>(nx) * jglob;
                    lon2d[idx] = lon[src];
                    lat2d[idx] = lat[src];
                }
            }
        } else {
            // Rectilinear: lon varies along i (length nx), lat along the band (length ny).
            for (int jrel = 0; jrel < sim->band_.ny_local; ++jrel) {
                const int jglob = sim->band_.j0 + jrel;
                for (int i = 0; i < nx; ++i) {
                    const std::size_t idx = static_cast<std::size_t>(i) + static_cast<std::size_t>(nx) * jrel;
                    lon2d[idx] = lon[i];
                    lat2d[idx] = lat[jglob];
                }
            }
        }
        cece_core_set_import_field(sim->core_data_ptr_, "LON", 3, lon2d.data(), nx, sim->band_.ny_local, 1, &rc);
        if (rc >= 0) {
            cece_core_set_import_field(sim->core_data_ptr_, "LAT", 3, lat2d.data(), nx, sim->band_.ny_local, 1, &rc);
        }
        if (rc < 0) {
            return fail(rc, "failed to publish grid LAT/LON import fields with rc=" + std::to_string(rc));
        }
    }

    // 6. Create the driver orchestrator facade (offline AMIO reading + AXIS
    //    regridding pipeline) on the resolved grid coordinates.
    cece_driver_create(config_path.c_str(), static_cast<int>(config_path.string().length()), nx, ny, nz, grid.lon_coords.data(),
                       static_cast<int>(grid.lon_coords.size()), grid.lat_coords.data(), static_cast<int>(grid.lat_coords.size()), mpi_comm_f,
                       &sim->driver_ptr_, &rc);
    if (rc < 0) {
        return fail(rc, "cece_driver_create failed with rc=" + std::to_string(rc));
    }

    // 7. Standalone writer: initialize output writing with the resolved
    //    coordinates (every from_yaml path produces concrete coordinates).
    const std::string& start_time_str = parsed_config.driver_config.start_time;
    cece_core_writer_initialize_with_coords(sim->core_data_ptr_, nx, ny, nz, grid.lon_coords.data(), static_cast<int>(grid.lon_coords.size()),
                                            grid.lat_coords.data(), static_cast<int>(grid.lat_coords.size()), start_time_str.c_str(),
                                            static_cast<int>(start_time_str.length()), mpi_comm_f, &rc);
    if (rc < 0) {
        return fail(rc, "standalone writer initialization failed with rc=" + std::to_string(rc));
    }

    // 7b. Local-time service: decode the UTC-offset grid once and attach it
    //     to the core (no-op when local_time.enabled is false, so the
    //     default path stays byte-identical). Lives in the shared facade so
    //     the standalone driver and the NUOPC cap behave identically.
    cece_core_local_time_init(sim->core_data_ptr_, nx, ny, nz, grid.lon_coords.data(), static_cast<int>(grid.lon_coords.size()),
                              grid.lat_coords.data(), static_cast<int>(grid.lat_coords.size()), mpi_comm_f, &rc);
    if (rc < 0) {
        return fail(rc, "local-time initialization failed with rc=" + std::to_string(rc));
    }

    // 8. Driver-side clock anchors for the output stamp: elapsed seconds are
    //    measured from the configured start time, matching the historical
    //    standalone driver convention (stamp at step end).
    tick::Gregorian_Calendar cal;
    sim->start_time_ = cal.to_time_point(tick::parse_iso8601(start_time_str));
    sim->dt_seconds_ = static_cast<double>(parsed_config.driver_config.timestep_seconds);

    if (rc_out) {
        *rc_out = 0;
    }
    return sim;
}

StepOutcome CeceSimulation::step(const std::string& step_start_iso, const std::string& step_end_iso, int step_index) {
    StepOutcome result;
    int rc = 0;
    step_completed_ = false;

    // The whole sequence is exception-guarded: Step backs the C ABI
    // cece_sim_step and reports failures through StepOutcome instead.
    try {
        // A. Ingest at the STEP-START instant: offline AMIO reading and AXIS
        //    regridding for the time the step represents.
        cece_driver_advance_time(driver_ptr_, step_start_iso.c_str(), static_cast<int>(step_start_iso.length()), core_data_ptr_, &rc);
        if (rc < 0) {
            result.rc = rc;
            result.error = true;
            // Emit on both the log (real stdout, all ranks) and stderr so the
            // failure is never lost regardless of how output is captured.
            LogFatal("[SIM FATAL] cece_driver_advance_time failed to ingest data step - aborting simulation!");
            return result;
        }

        // Python-owned inputs persist across steps and take precedence over
        // freshly ingested file values for the same field. Apply them only
        // after ingestion, immediately before the compute core reads state.
        if (band_.ny_local > 0) {
            for (const auto& [key, staged] : staged_import_fields_) {
                rc = 0;
                if (!apply_import_profile(key, key, staged.values.data(), grid_.nx, band_.ny_local, staged.nz, &rc) || rc < 0) {
                    result.rc = rc < 0 ? rc : -1;
                    result.error = true;
                    LogFatal("[SIM] Could not apply staged external input '" + key + "'");
                    return result;
                }
            }
        }

        // B. Execute the compute core. The core's own clock derives hour /
        //    day-of-week / month for physics; the arguments below feed the
        //    framework-free path and diagnostics with the real calendar values
        //    of the step start (no hardcoded day-of-week).
        int hour = 0;
        int day_of_week = 1;
        DecomposeIso8601(step_start_iso, hour, day_of_week);
        cece_core_run(core_data_ptr_, hour, day_of_week, &rc);
        if (rc < 0) {
            result.rc = rc;
            result.error = true;
            LogFatal("[SIM] cece_core_run failed with rc=" + std::to_string(rc));
            return result;
        }
        if (rc == 1) {
            result.complete = true;
        }

        // C. Stamp the output record at the STEP-END elapsed time.
        tick::Gregorian_Calendar cal;
        tick::Time_Point step_end = cal.to_time_point(tick::parse_iso8601(step_end_iso));
        const double elapsed_seconds = static_cast<double>((step_end - start_time_).nanos()) / 1e9;

        cece_core_write_step(core_data_ptr_, elapsed_seconds, step_index, &rc);
        if (rc < 0) {
            result.rc = rc;
            result.error = true;
            LogFatal("[SIM] cece_core_write_step failed with rc=" + std::to_string(rc));
            return result;
        }

        result.rc = 0;
        step_completed_ = true;
        return result;
    } catch (const std::exception& e) {
        result.rc = -1;
        result.error = true;
        LogFatal(std::string{"[SIM FATAL] Step threw: "} + e.what());
        return result;
    }
}

std::vector<double> CeceSimulation::snapshot_export(const std::string& name) const {
    if (finalized_ || !step_completed_) throw std::logic_error("A successful live simulation step is required before reading outputs");
    auto it = export_buffers_.find(name);
    if (it == export_buffers_.end()) throw std::invalid_argument("Unknown simulation output: " + name);
    if (externally_bound_exports_.count(name)) throw std::logic_error("Simulation output is bound to external host storage: " + name);
    return it->second;
}

std::vector<std::string> CeceSimulation::output_names() const {
    std::vector<std::string> names;
    names.reserve(export_buffers_.size());
    for (const auto& item : export_buffers_) names.push_back(item.first);
    std::sort(names.begin(), names.end());
    return names;
}

bool CeceSimulation::bind_export_field(const std::string& species, double* data_ptr, int nx, int ny_local, int nz, int* rc) {
    if (rc != nullptr) {
        *rc = 0;
    }

    auto fail = [&](const std::string& msg) {
        CECE_LOG_ERROR("[SIM] cece_sim_bind_export_field: " + msg);
        if (rc != nullptr) {
            *rc = -1;
        }
        return false;
    };

    if (core_data_ptr_ == nullptr) {
        return fail("simulation has no core data (not created, or already finalized)");
    }
    if (data_ptr == nullptr) {
        return fail("null data pointer for species '" + species + "'");
    }
    if (nx <= 0 || ny_local <= 0 || nz <= 0) {
        return fail("invalid extents (" + std::to_string(nx) + ", " + std::to_string(ny_local) + ", " + std::to_string(nz) + ") for species '" +
                    species + "'");
    }

    auto* data = static_cast<cece::CeceInternalData*>(core_data_ptr_);

    // The species must already exist in the export state: fields are created
    // at config realization, and the managed DualView there is what the
    // stacking engine computes into every step. This binder only redirects
    // where the synced host copy lands — it must never replace the managed
    // view itself (doing so would dangle the device view the engine holds).
    auto field_it = data->export_state.fields.find(species);
    if (field_it == data->export_state.fields.end()) {
        return fail("unknown export species '" + species + "' (not present in export_state.fields)");
    }

    // Shape contract: the ESMF field's per-PET extents must match BOTH the
    // managed view the write-back deep-copies from (otherwise the per-step
    // copy would be a size mismatch) and this rank's band geometry owned by
    // the facade. The facade — not the cap — knows the decomposition, so a
    // mismatch between the ESMF decomposition and the band fails here,
    // loudly, instead of writing back out of bounds.
    const auto& host_view = field_it->second.view_host();
    const int view_nx = static_cast<int>(host_view.extent(0));
    const int view_ny = static_cast<int>(host_view.extent(1));
    const int view_nz = static_cast<int>(host_view.extent(2));
    if (view_nx != nx || view_ny != ny_local || view_nz != nz) {
        return fail("extent mismatch for species '" + species + "': field (" + std::to_string(nx) + ", " + std::to_string(ny_local) + ", " +
                    std::to_string(nz) + ") != managed view (" + std::to_string(view_nx) + ", " + std::to_string(view_ny) + ", " +
                    std::to_string(view_nz) + ")");
    }
    if (nx != data->nx || nz != data->nz) {
        return fail("extent mismatch for species '" + species + "': field (" + std::to_string(nx) + ", " + std::to_string(ny_local) + ", " +
                    std::to_string(nz) + ") != core grid (" + std::to_string(data->nx) + ", *, " + std::to_string(data->nz) + ")");
    }
    if (ny_local != band_.ny_local) {
        return fail("band mismatch for species '" + species + "': field ny_local=" + std::to_string(ny_local) +
                    " != facade band ny_local=" + std::to_string(band_.ny_local));
    }

    // Pointer-map update only. ESMF owns the memory; the core never frees or
    // reallocates it, and each step SyncAndCopyState deep-copies the managed
    // host view into whatever this map points at.
    data->persistent_export_ptrs[species] = data_ptr;
    externally_bound_exports_.insert(species);
    CECE_LOG_INFO("[SIM] Bound export field '" + species + "' to coupled storage (" + std::to_string(nx) + "x" + std::to_string(ny_local) + "x" +
                  std::to_string(nz) + ")");
    return true;
}

void CeceSimulation::diagnostic_metadata(const std::string& name, std::string& units, std::string& long_name) {
    if (core_data_ptr_ == nullptr) {
        throw std::runtime_error("simulation has no core data (not created, or already finalized)");
    }
    auto* data = static_cast<cece::CeceInternalData*>(core_data_ptr_);
    const auto* manager = data->diagnostic_manager.get();
    if (manager == nullptr) {
        throw std::runtime_error("diagnostic registry is absent (core phase 1/2 did not create it)");
    }

    // Metadata lives with whichever map holds the name: allocated fields win
    // (they carry the first-non-empty-wins metadata from registration); a
    // pending declaration (registered before SetGrid, not yet promoted) also
    // has valid metadata. Anything else is an advertised-but-unregistered
    // name: the realization-abort edge case, naming the offender.
    const auto& fields = manager->Fields();
    if (auto it = fields.find(name); it != fields.end()) {
        units = it->second.units;
        long_name = it->second.long_name;
        return;
    }
    const auto& pending = manager->PendingDeclarations();
    if (auto it = pending.find(name); it != pending.end()) {
        units = it->second.units;
        long_name = it->second.long_name;
        return;
    }
    throw std::runtime_error("no scheme registered diagnostic '" + name + "' (advertised from config, but never declared)");
}

void CeceSimulation::bind_diagnostic_field(const std::string& name, double* data_ptr, int nx, int ny_local, int nz) {
    if (core_data_ptr_ == nullptr) {
        throw std::runtime_error("simulation has no core data (not created, or already finalized)");
    }
    if (data_ptr == nullptr && ny_local != 0) {
        throw std::runtime_error("null data pointer for diagnostic '" + name + "'");
    }
    if (nx <= 0 || ny_local < 0 || nz <= 0) {
        throw std::runtime_error("invalid extents (" + std::to_string(nx) + ", " + std::to_string(ny_local) + ", " + std::to_string(nz) +
                                 ") for diagnostic '" + name + "'");
    }

    auto* data = static_cast<cece::CeceInternalData*>(core_data_ptr_);
    const auto* manager = data->diagnostic_manager.get();
    if (manager == nullptr) {
        throw std::runtime_error("diagnostic registry is absent (core phase 1/2 did not create it)");
    }

    // Typo guard: the name must be a registered or pending
    // diagnostic. The advertise list is path-derived, so a config name no
    // scheme declared fails here with the name in the message.
    if (!manager->Fields().contains(name) && !manager->PendingDeclarations().contains(name)) {
        throw std::runtime_error("'" + name + "' is not a registered diagnostic");
    }

    // The ESMF field and diagnostic registry both carry this rank's band.
    if (nx != data->nx || ny_local != manager->ny() || nz != data->nz) {
        throw std::runtime_error("extent mismatch for diagnostic '" + name + "': field (" + std::to_string(nx) + ", " + std::to_string(ny_local) +
                                 ", " + std::to_string(nz) + ") != core grid (" + std::to_string(data->nx) + ", *, " + std::to_string(data->nz) +
                                 ")");
    }
    if (ny_local != band_.ny_local || ny_local != data->ny_local) {
        throw std::runtime_error("band mismatch for diagnostic '" + name + "': field ny_local=" + std::to_string(ny_local) +
                                 " != facade band ny_local=" + std::to_string(band_.ny_local));
    }

    // ESMF owns this band-local memory; the core only copies into it. A null
    // pointer is valid for surplus ranks that own zero rows.
    data->persistent_diagnostic_ptrs[name] = data_ptr;
    CECE_LOG_INFO("[SIM] Bound diagnostic '" + name + "' to coupled storage (" + std::to_string(nx) + "x" + std::to_string(ny_local) + "x" +
                  std::to_string(nz) + ")");
}

void CeceSimulation::diagnostic_host_copy(const std::string& name, double* out, int out_max, int* count_out) {
    if (count_out != nullptr) {
        *count_out = 0;
    }

    if (core_data_ptr_ == nullptr) {
        throw std::runtime_error("simulation has no core data (not created, or already finalized)");
    }
    if (out == nullptr && out_max != 0) {
        throw std::runtime_error("null destination buffer for diagnostic '" + name + "'");
    }
    auto* data = static_cast<cece::CeceInternalData*>(core_data_ptr_);
    auto* manager = data->diagnostic_manager.get();
    if (manager == nullptr) {
        throw std::runtime_error("diagnostic registry is absent (core phase 1/2 did not create it)");
    }

    if (!manager->Fields().contains(name)) {
        throw std::runtime_error("'" + name + "' is not an allocated diagnostic");
    }
    auto host = manager->SyncHost(name);

    // Sync the registry view to host exactly like the standalone writer does
    // (fresh values each call), then hand back the flat LayoutLeft buffer.
    const int total = static_cast<int>(host.size());
    if (count_out != nullptr) {
        *count_out = total;
    }
    if (total > out_max) {
        throw std::runtime_error("destination buffer too small for diagnostic '" + name + "': capacity " + std::to_string(out_max) + " < " +
                                 std::to_string(total));
    }
    if (total > 0) {
        std::memcpy(out, host.data(), static_cast<size_t>(total) * sizeof(double));
    }
}

bool CeceSimulation::set_import_field(const std::string& field, const double* data_ptr, int nx, int ny_local, int* rc) {
    return set_import_profile(field, data_ptr, nx, ny_local, 1, rc);
}

std::string CeceSimulation::resolve_import_key(const std::string& field) const {
    if (core_data_ptr_ == nullptr) return field;
    auto* data = static_cast<cece::CeceInternalData*>(core_data_ptr_);
    // Resolve through the configured mappings in the same order as
    // CeceStateResolver::ResolveName: meteorology, then scale factor, then
    // mask, else the name itself. A name that maps to nothing is still a
    // valid import target under its own key, so resolution never fails here.
    if (auto it = data->config.met_mapping.find(field); it != data->config.met_mapping.end()) return it->second;
    if (auto it = data->config.scale_factor_mapping.find(field); it != data->config.scale_factor_mapping.end()) return it->second;
    if (auto it = data->config.mask_mapping.find(field); it != data->config.mask_mapping.end()) return it->second;
    return field;
}

bool CeceSimulation::set_import_profile(const std::string& field, const double* data_ptr, int nx, int ny_local, int nz, int* rc) {
    return apply_import_profile(resolve_import_key(field), field, data_ptr, nx, ny_local, nz, rc);
}

bool CeceSimulation::apply_import_profile(const std::string& key, const std::string& field, const double* data_ptr, int nx, int ny_local, int nz,
                                          int* rc) {
    if (rc != nullptr) {
        *rc = 0;
    }

    auto fail = [&](const std::string& msg) {
        CECE_LOG_ERROR("[SIM] cece_sim_set_import_field: " + msg);
        if (rc != nullptr) {
            *rc = -1;
        }
        return false;
    };

    if (core_data_ptr_ == nullptr) {
        return fail("simulation has no core data (not created, or already finalized)");
    }
    if (data_ptr == nullptr) {
        return fail("null data pointer for import field '" + field + "'");
    }
    if (nx <= 0 || ny_local <= 0 || nz <= 0) {
        return fail("invalid extents (" + std::to_string(nx) + ", " + std::to_string(ny_local) + ", " + std::to_string(nz) + ") for import field '" +
                    field + "'");
    }

    auto* data = static_cast<cece::CeceInternalData*>(core_data_ptr_);

    // Shape contract: the ESMF field's per-PET extents must match this rank's
    // band. The facade — not the cap — owns the decomposition, so a mismatch
    // between the ESMF grid decomposition and the band fails here, loudly,
    // instead of copying out of bounds. Longitude and layer count are the core
    // grid's; a met import is a 2-D surface field stored with one layer.
    if (nx != data->nx) {
        return fail("extent mismatch for import field '" + field + "': field nx=" + std::to_string(nx) +
                    " != core grid nx=" + std::to_string(data->nx));
    }
    if (ny_local != band_.ny_local) {
        return fail("band mismatch for import field '" + field + "': field ny_local=" + std::to_string(ny_local) +
                    " != facade band ny_local=" + std::to_string(band_.ny_local));
    }
    if (nz != 1 && nz != data->nz) {
        return fail("vertical extent mismatch for import field '" + field + "': field nz=" + std::to_string(nz) +
                    " must be one surface layer or the configured grid nz=" + std::to_string(data->nz));
    }

    // Create the managed DualView on first use (a host-only field with no file
    // stream), preserving its explicit surface or profile extent.
    auto field_it = data->import_state.fields.find(key);
    if (field_it == data->import_state.fields.end()) {
        DualView3D new_field(key, static_cast<size_t>(nx), static_cast<size_t>(ny_local), static_cast<size_t>(nz));
        field_it = data->import_state.fields.emplace(key, std::move(new_field)).first;
    }

    auto& dual_view = field_it->second;
    auto host_view = dual_view.view_host();

    // A file stream may already have created this field. Require the complete
    // shape to match; never reinterpret a surface field as a profile.
    if (static_cast<int>(host_view.extent(0)) != nx || static_cast<int>(host_view.extent(1)) != ny_local ||
        static_cast<int>(host_view.extent(2)) != nz) {
        return fail("shape mismatch for import field '" + field + "' (key '" + key + "'): managed view (" + std::to_string(host_view.extent(0)) +
                    ", " + std::to_string(host_view.extent(1)) + ", " + std::to_string(host_view.extent(2)) + ") != field (" + std::to_string(nx) +
                    ", " + std::to_string(ny_local) + ", " + std::to_string(nz) + ")");
    }

    // Wrap the borrowed ESMF storage as an unmanaged LayoutLeft host view and
    // copy into the managed host mirror, then sync to device so this step's
    // compute reads the host values. The layer count of the borrowed field is
    // configured number of layers; the unmanaged view uses that same shape.
    UnmanagedHostView3D src(const_cast<double*>(data_ptr), static_cast<size_t>(nx), static_cast<size_t>(ny_local), static_cast<size_t>(nz));
    Kokkos::deep_copy(host_view, src);
    dual_view.modify_host();
    dual_view.sync_device();

    CECE_LOG_INFO("[SIM] Set import field '" + field + "' (key '" + key + "') from coupled storage (" + std::to_string(nx) + "x" +
                  std::to_string(ny_local) + "x" + std::to_string(nz) + ")");
    return true;
}

bool CeceSimulation::stage_import_field(const std::string& field, const std::vector<double>& values, int nx, int ny_local, int nz, int* rc) {
    if (rc != nullptr) {
        *rc = 0;
    }
    if (finalized_ || core_data_ptr_ == nullptr) {
        if (rc != nullptr) *rc = -1;
        return false;
    }
    if (field.empty() || nx != grid_.nx || ny_local != band_.ny_local || nz <= 0 || (nz != 1 && nz != grid_.nz) ||
        values.size() != static_cast<std::size_t>(nx) * ny_local * nz) {
        if (rc != nullptr) *rc = -1;
        return false;
    }
    staged_import_fields_[resolve_import_key(field)] = StagedImportField{values, nz};
    return true;
}

void CeceSimulation::finalize(int& rc_out) {
    if (finalized_) {
        rc_out = 0;
        return;
    }
    finalized_ = true;

    int destroy_rc = 0;
    cece_driver_destroy(driver_ptr_, &destroy_rc);
    driver_ptr_ = nullptr;
    if (destroy_rc != 0) {
        CECE_LOG_ERROR("[SIM] AMIO teardown reported failures during cece_driver_destroy (rc=" + std::to_string(destroy_rc) +
                       "); output data was already flushed, but some resources may have leaked.");
    }

    int rc = 0;
    cece_core_finalize(core_data_ptr_, &rc);
    core_data_ptr_ = nullptr;
    if (rc < 0) {
        CECE_LOG_ERROR("[SIM] cece_core_finalize failed with rc=" + std::to_string(rc));
    }

    if (destroy_rc != 0 || rc < 0) {
        rc_out = -1;
    } else {
        rc_out = 0;
    }
}

CeceSimulation::~CeceSimulation() {
    if (!finalized_ && (core_data_ptr_ != nullptr || driver_ptr_ != nullptr)) {
        int rc = 0;
        finalize(rc);
    }
}

int CeceSimulation::nz_from_config(const fs::path& config_path) {
    conf::Config config = conf::Config::from_file(config_path);
    int nz = 1;
    if (config.has("driver.grid")) {
        nz = config.get_or("driver.grid.nz", 1);
    }
    if (nz <= 0) {
        throw std::invalid_argument("driver.grid.nz must be positive (got " + std::to_string(nz) + ")");
    }
    return nz;
}

void CeceSimulation::validate_nz_against_streams(const fs::path& config_path, int nz) {
    conf::Config config = conf::Config::from_file(config_path);
    if (!config.has("cece_data.streams")) {
        return;
    }
    const conf::Value streams = config.at("cece_data.streams");
    for (std::size_t s = 0; s < streams.size(); ++s) {
        const conf::Value vars = streams[s]["variables"];
        if (!vars.is_defined()) {
            continue;
        }
        for (std::size_t v = 0; v < vars.size(); ++v) {
            const conf::Value var = vars[v];
            const conf::Value levels_val = var["levels"];
            if (!levels_val.is_defined()) {
                continue;  // inherits the grid nz (the data model's default)
            }
            const int levels = levels_val.as_int();
            if (levels > 1 && levels != nz) {
                throw std::invalid_argument("[GRID] configured nz=" + std::to_string(nz) + " conflicts with stream variable '" +
                                            var["model"].string_or(var["file"].string_or("<unnamed>")) + "' declaring levels=" +
                                            std::to_string(levels) + "; the input data cannot be stacked onto the target layers");
            }
        }
    }
}

}  // namespace cece
