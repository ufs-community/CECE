/**
 * @file cece_run_info.cpp
 * @brief Shared run-log setup and startup banner for CECE.
 *
 * Provides a single C-linkage entry point, cece_run_log_setup(), used by both
 * the standalone driver and the NUOPC cap so that logging behaves identically
 * regardless of how CECE is launched:
 *   - Optional run-log file (driver.log_file / output.log_file) tee'd from
 *     rank 0's stdout, so `> cece.log` redirection is no longer required.
 *   - Informational stdout suppressed on non-root MPI ranks to keep logs clean.
 *   - A descriptive startup banner (MPI tasks, threads, execution space, grid,
 *     simulation window, species, output fields, and input streams).
 *
 * Fatal errors continue to be routed through cece::LogFatal so they always
 * reach the log on every rank (see cece_fatal.hpp).
 */

#include <mpi.h>

#include <conf/conf.hpp>
#include <cstdlib>
#include <dagr/logging.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

#include "cece/cece_config.hpp"
#include "cece/cece_fatal.hpp"
#include "cece/cece_log_setup.hpp"
#include "cece/cece_logger.hpp"
#include "cece/cece_mpi_env.hpp"
#include "cece/cece_string_utils.hpp"

#if defined(__has_include)
#if __has_include(<Kokkos_Core.hpp>)
#include <Kokkos_Core.hpp>
#define CECE_HAVE_KOKKOS 1
#endif
#endif

namespace fs = std::filesystem;

using namespace std::literals::string_literals;

namespace {

std::string RowLabel(const std::string& label) {
    std::string s = "  " + label;
    while (s.size() < 24) s += ' ';
    s += ": ";
    return s;
}

}  // namespace

extern "C" {

/**
 * @brief Configure run logging and print the startup banner.
 *
 * Safe to call once early in initialization. Determines MPI rank/size from
 * MPI_COMM_WORLD (if MPI is initialized) and reads logging/grid/stream options
 * from the YAML configuration file.
 *
 * @param config_path Path to the YAML control file.
 * @param path_len    Length of config_path (Fortran-friendly); pass 0 to use
 *                    the C string length.
 * @param mpi_comm_f  Communicator to use to determine rank
 */
void cece_run_log_setup(const char* config_path, int path_len, int mpi_comm_f) {
    std::string config_file = (path_len > 0) ? std::string(config_path, static_cast<std::size_t>(path_len)) : std::string(config_path);
    // Trim any trailing null/whitespace that may arrive from Fortran.
    while (!config_file.empty() && (config_file.back() == '\0' || config_file.back() == ' ')) {
        config_file.pop_back();
    }

    const bool mpi_live = cece::mpi_environment_ready();
    int my_rank = 0;
    int num_ranks = 1;
    MPI_Comm mpi_comm_c;
    if (mpi_live) {
        mpi_comm_c = MPI_Comm_f2c(mpi_comm_f);
        MPI_Comm_rank(mpi_comm_c, &my_rank);
        MPI_Comm_size(mpi_comm_c, &num_ranks);
    }

    // Load configuration (best effort; a parse failure should not be fatal here).
    bool config_ok = false;
    cece::CeceConfig config;
    try {
        config = cece::ParseConfig(config_file);
        config_ok = true;
    } catch (const std::exception&) {
        config_ok = false;
        std::cout << RowLabel("Config") << "(could not be parsed for banner details)\n";
    }

    if (!config_ok) {
        return;
    }

    // Determine optional log file path.
    fs::path log_file_path;
    if (config_ok) {
        auto opt = config.driver_config.log_file;
        if (!opt.empty()) {
            log_file_path = opt;
        }
    }

    // On rank 0, tee stdout to the log file (if requested).
    //
    // The log stream, tee streambuf, and (non-root) /dev/null sink are
    // intentionally leaked (heap-allocated and never freed). They must outlive
    // the destruction of std::cout's standard stream objects (ios_base::Init)
    // at process exit: because we point std::cout.rdbuf() at the tee/null
    // streambuf, the final flush performed by ios_base::Init::~Init() would
    // otherwise dereference an already-destroyed streambuf and segfault. Since
    // these objects live for the entire process, leaking them is harmless and
    // is the standard idiom for redirecting a standard stream's buffer.
    static bool stdout_redirected = false;
    std::streambuf* const console_buf = std::cout.rdbuf();
    if (!stdout_redirected && my_rank == 0 && !log_file_path.empty()) {
        auto* log_file_stream = new std::ofstream(log_file_path);
        if (log_file_stream->is_open()) {
            auto* tee_buf = new cece::TeeStreambuf(console_buf, log_file_stream->rdbuf());
            std::cout.rdbuf(tee_buf);
            stdout_redirected = true;
        } else {
            CECE_LOG_WARNING("WARNING: Could not open log file '"s + log_file_path.string() + "' - continuing with console output only."s);
            delete log_file_stream;
        }
    }

    if (!config.driver_config.log_level.empty()) {
        const std::string log_level = cece::to_lower(config.driver_config.log_level);
        dagr::Log_Level dagr_log_level = dagr::Log_Level::info;
        if (log_level == "error") {
            cece::CeceLogger::GetInstance().SetLogLevel(cece::LogLevel::ERROR);
            dagr_log_level = dagr::Log_Level::error;
        } else if (log_level == "warning") {
            cece::CeceLogger::GetInstance().SetLogLevel(cece::LogLevel::WARNING);
            dagr_log_level = dagr::Log_Level::warning;
        } else if (log_level == "info") {
            cece::CeceLogger::GetInstance().SetLogLevel(cece::LogLevel::INFO);
            dagr_log_level = dagr::Log_Level::info;
        } else if (log_level == "debug") {
            cece::CeceLogger::GetInstance().SetLogLevel(cece::LogLevel::DEBUG);
            dagr_log_level = dagr::Log_Level::debug;
        } else {
            CECE_LOG_ERROR("Unrecognized log_level: "s + config.driver_config.log_level);
        }
        if (mpi_live) {
            dagr::configure_logging(mpi_comm_c, dagr_log_level);
        }
    }

    // Capture the real stdout (rank-0 tee or console) for fatal-error reporting.
    cece::SetRealStdoutBuf(std::cout.rdbuf());

    // Only rank 0 renders the banner (others are suppressed anyway).
    if (my_rank != 0) {
        return;
    }

    // The banner is a process-wide, once-only artifact: both the driver entry
    // point and the shared-core initialization (CeceSimulation::create) may
    // call this function, and the log-redirect state above is already
    // idempotent. Re-rendering the table on the second call would duplicate
    // it in the run log, so print it only the first time.
    static bool banner_printed = false;
    if (banner_printed) {
        return;
    }
    banner_printed = true;

    // Gather thread / execution-space info.
    std::string omp_threads = "(all available)";
    if (const char* env = std::getenv("OMP_NUM_THREADS")) {
        omp_threads = env;
    }
    std::string exec_space = "(initialized during setup)";
#ifdef CECE_HAVE_KOKKOS
    if (Kokkos::is_initialized()) {
        exec_space = Kokkos::DefaultExecutionSpace::name();
    }
#endif

    // Print startup banner to rank-0 stdout (which is tee'd to log file if configured).
    // std::cout is used directly here rather than CeceLogger to preserve fixed table formatting
    // and avoid logger timestamp/rank prefixes on each table row.
    std::cout << "========================================================================\n";
    std::cout << "  CECE - Community Emissions Computing Engine\n";
    std::cout << "========================================================================\n";
    std::cout << RowLabel("Config file") << config_file << "\n";
    if (!log_file_path.empty()) {
        std::cout << RowLabel("Log file") << log_file_path << "\n";
    }
    std::cout << RowLabel("MPI tasks") << num_ranks << "\n";
    std::cout << RowLabel("Threads/task") << omp_threads << "\n";
    std::cout << RowLabel("Execution space") << exec_space << "\n";

    // Grid.
    if (true) {
        const std::string& grid_name = config.driver_config.grid.grid_name;
        std::cout << RowLabel("Grid");
        if (!grid_name.empty()) {
            std::cout << grid_name;
        } else {
            std::cout << config.driver_config.grid.nx << " x " << config.driver_config.grid.ny;
        }
        if (config.driver_config.grid.nz) {
            std::cout << " x " << config.driver_config.grid.nz << " (nz)";
        }
        std::cout << "\n";
    }

    // Simulation window.
    if (true) {
        const std::string& start = config.driver_config.start_time;
        const std::string& end = config.driver_config.end_time;
        int ts = config.driver_config.timestep_seconds;
        if (!start.empty() && !end.empty()) {
            std::cout << RowLabel("Simulation window") << start << "  ->  " << end << "\n";
        }
        if (ts > 0) {
            std::cout << RowLabel("Timestep") << ts << " s\n";
        }
    }

    // Species.
    if (config.species_layers.size() > 0) {
        std::cout << RowLabel("Species");
        const auto& species = config.species_layers;
        bool first = true;
        for (const auto& [sp, layer] : species) {
            if (!first) std::cout << ", ";
            std::cout << sp;
            first = false;
        }
        std::cout << "\n";
    }

    // Output fields. Entries are either a scalar field name or a map
    // with "name" (and optional "attributes").
    if (config.output_config.fields.size() > 0) {
        std::cout << RowLabel("Output fields");
        const auto& fields = config.output_config.fields;
        bool first = true;
        for (const auto& f : fields) {
            if (!first) std::cout << ", ";
            std::cout << (f.name.empty() ? "(unnamed)" : f.name);
            first = false;
        }
        std::cout << "\n";
    }

    // Input streams.
    if (config.cece_data.streams.size() > 0) {
        const auto& streams = config.cece_data.streams;
        std::cout << RowLabel("Input streams") << streams.size() << "\n";
        for (std::size_t i = 0; i < streams.size(); ++i) {
            const auto& s = streams[i];
            std::string name = (s.name.empty() ? "(unnamed)" : s.name);
            const auto& file_paths = s.file_paths;
            std::cout << "      - " << name;
            if (file_paths.size() > 0) {
                for (const auto& file_name : file_paths) {
                    std::cout << "  <-  " << file_name;
                }
            }
            std::cout << "\n";
        }
    }

    std::cout << "========================================================================\n";
}

}  // extern "C"
