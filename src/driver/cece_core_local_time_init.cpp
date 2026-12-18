/**
 * @file cece_core_local_time_init.cpp
 * @brief Initialization of the local-time service and per-cell grid coordinates.
 *
 * Mirrors the cece_core_writer_initialize_* precedent: a C-linkage entry point
 * called once from the standalone driver (src/main.cpp) and the NUOPC facade
 * path after grid coordinates exist. It always stores band-local latitude and
 * longitude views on CeceInternalData for physics schemes that need geometry
 * (e.g. the MEGAN solar angle). The local-time service itself is skipped when
 * local_time is disabled, so the default behavior is unchanged.
 * When enabled it decodes the RLE UTC-offset grid exactly once, maps it onto
 * the native band grid, and attaches a read-only LocalTimeService to
 * CeceInternalData. Any decode failure returns an error (rc = -1) so the run
 * aborts rather than silently scaling every layer in UTC mode.
 */

#include <mpi.h>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "cece/cece_band_decomposition.hpp"
#include "cece/cece_internal.hpp"
#include "cece/cece_local_time.hpp"
#include "cece/cece_logger.hpp"
#include "cece/cece_mpi_env.hpp"
#include "cece/utc_grid.hpp"

namespace fs = std::filesystem;

namespace {

/// Repository default grid path used when local_time.grid_file is empty.
constexpr const char* kDefaultUtcGridFile = "data/utc_grid_720r.rle";

}  // namespace

extern "C" {

/**
 * @brief Store band-local grid coordinates and, if enabled, the local-time service on the CECE core data.
 *
 * @param data_ptr    Pointer to CeceInternalData.
 * @param nx          Grid dimension in X (== lon_len).
 * @param ny          Global grid dimension in Y (== lat_len).
 * @param nz          Grid dimension in Z (unused; kept for writer-precedent symmetry).
 * @param lon_coords  Array of longitude coordinates (size nx), degrees.
 * @param lon_len     Length of lon_coords.
 * @param lat_coords  Array of latitude coordinates (size ny, GLOBAL rows), degrees.
 * @param lat_len     Length of lat_coords.
 * @param mpi_comm_f  Fortran MPI communicator handle (band decomposition).
 * @param rc          0 on success (including the disabled no-op), -1 on bad
 *                    args or a grid that cannot be loaded when enabled.
 */
void cece_core_local_time_init(void* data_ptr, int nx, int ny, int nz, const double* lon_coords, int lon_len, const double* lat_coords, int lat_len,
                               int mpi_comm_f, int* rc) {
    *rc = 0;
    (void)nz;

    if (data_ptr == nullptr) {
        CECE_LOG_ERROR("cece_core_local_time_init: null data pointer");
        *rc = -1;
        return;
    }

    auto* internal_data = static_cast<cece::CeceInternalData*>(data_ptr);
    // Coordinate problems only abort the run when the local-time service needs them; otherwise the per-cell
    // coordinates stay unset and schemes that need them (e.g. MEGAN's clock solar angle) report that themselves.
    const bool coordinates_required = internal_data->config.local_time.enabled;
    const auto reject_coordinates = [&](const char* message) {
        if (coordinates_required) {
            CECE_LOG_ERROR(std::string("cece_core_local_time_init: ") + message);
            *rc = -1;
        } else {
            CECE_LOG_WARNING(std::string("cece_core_local_time_init: ") + message + "; per-cell grid coordinates are unavailable to physics schemes");
        }
    };

    if (lon_coords == nullptr || lat_coords == nullptr) {
        reject_coordinates("null coordinate arrays");
        return;
    }
    if (nx <= 0 || ny <= 0 || lon_len <= 0 || lat_len <= 0) {
        reject_coordinates("grid dimensions and coordinate lengths must be positive");
        return;
    }

    // Resolve this rank's band for both the physics coordinate fields and optional timezone offsets.
    MPI_Comm comm = MPI_COMM_WORLD;
    if (cece::mpi_environment_ready()) {
        MPI_Comm temp = MPI_Comm_f2c(static_cast<MPI_Fint>(mpi_comm_f));
        if (temp != MPI_COMM_NULL) {
            comm = temp;
        }
    }
    const cece::BandDecomposition band = cece::BandDecomposition::compute(ny, comm);

    const std::size_t rect_lon_size = static_cast<std::size_t>(nx);
    const std::size_t rect_lat_size = static_cast<std::size_t>(ny);
    const std::size_t flat_size = static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny);
    const bool rectilinear = lon_len == static_cast<int>(rect_lon_size) && lat_len == static_cast<int>(rect_lat_size);
    const bool flattened = lon_len == static_cast<int>(flat_size) && lat_len == static_cast<int>(flat_size);
    if (!rectilinear && !flattened) {
        reject_coordinates("coordinate lengths do not match rectilinear or flattened grid dimensions");
        return;
    }

    using CoordinateView = Kokkos::View<double**, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace>;
    CoordinateView latitude("cece_grid_latitude", nx, band.ny_local);
    CoordinateView longitude("cece_grid_longitude", nx, band.ny_local);
    auto latitude_host = Kokkos::create_mirror_view(latitude);
    auto longitude_host = Kokkos::create_mirror_view(longitude);
    for (int j = 0; j < band.ny_local; ++j) {
        const int global_j = band.j0 + j;
        for (int i = 0; i < nx; ++i) {
            const std::size_t flat_index = static_cast<std::size_t>(global_j) * static_cast<std::size_t>(nx) + static_cast<std::size_t>(i);
            longitude_host(i, j) = lon_coords[flattened ? flat_index : static_cast<std::size_t>(i)];
            latitude_host(i, j) = lat_coords[flattened ? flat_index : static_cast<std::size_t>(global_j)];
            if (!std::isfinite(latitude_host(i, j)) || latitude_host(i, j) < -90.0 || latitude_host(i, j) > 90.0 ||
                !std::isfinite(longitude_host(i, j))) {
                reject_coordinates("grid coordinates must be finite and latitude must be in [-90, 90]");
                return;
            }
        }
    }
    Kokkos::deep_copy(latitude, latitude_host);
    Kokkos::deep_copy(longitude, longitude_host);
    internal_data->grid_latitude_degrees = latitude;
    internal_data->grid_longitude_degrees = longitude;

    // No timezone offsets are needed unless local_time is explicitly enabled.
    if (!internal_data->config.local_time.enabled) return;

    // LocalTimeService currently consumes rectilinear longitude and latitude axes.
    if (!rectilinear) {
        CECE_LOG_ERROR("cece_core_local_time_init: local_time.enabled currently requires rectilinear coordinate axes");
        *rc = -1;
        return;
    }

    std::vector<double> lon_vec(lon_coords, lon_coords + lon_len);
    std::vector<double> lat_vec(lat_coords, lat_coords + lat_len);
    const std::int64_t start_epoch = internal_data->clock ? internal_data->clock->StartEpochSeconds() : 0;
    const fs::path grid_file = internal_data->config.local_time.grid_file.empty() ? kDefaultUtcGridFile : internal_data->config.local_time.grid_file;

    try {
        auto dense = cece::DecodeUtcGridRle(grid_file);
        auto provider = std::make_unique<cece::StaticGridOffsetProvider>(std::move(dense));
        internal_data->local_time = cece::LocalTimeService::Create(std::move(provider), lon_vec, lat_vec, nx, band.j0, band.ny_local, start_epoch);
        CECE_LOG_INFO("[LOCAL_TIME] Local-time service initialized from '" + grid_file.string() + "' (nx=" + std::to_string(nx) +
                      ", band j0=" + std::to_string(band.j0) + ", ny_local=" + std::to_string(band.ny_local) + ")");
    } catch (const std::exception& e) {
        // The feature was explicitly enabled, so a missing or corrupt grid is a
        // configuration / deployment error: fail the run rather than quietly
        // scaling every layer in UTC mode.
        CECE_LOG_ERROR(std::string("[LOCAL_TIME] Failed to load UTC-offset grid '") + grid_file.string() + "': " + e.what());
        *rc = -1;
        return;
    }
}

}  // extern "C"
