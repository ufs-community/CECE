// SPDX-License-Identifier: Apache-2.0
/** @file cece_fire_runtime.hpp
 * @brief Adapter interface and registration for fire runtime input.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

#include "cece/cece_config.hpp"
#include "cece/physics/cece_fire.hpp"

namespace cece {

/// Time window and availability constraint for one transactional fire step.
struct FireRuntimeIntervalRequest {
    /// Inclusive start of the requested interval.
    FireUtcTime interval_start;
    /// Exclusive end of the requested interval.
    FireUtcTime interval_end;
    /// Fixed availability cutoff, when configured.
    std::optional<FireUtcTime> fixed_cutoff;
    /// Elapsed model seconds at the interval end.
    std::int64_t elapsed_end_seconds;
};

/// Borrowed inventory, valid until the adapter commits or aborts the step.
using FireRuntimeInventoryView =
    std::variant<std::reference_wrapper<const FireBulkInventory>, std::reference_wrapper<const FireTargetSpecificInventory>>;

/**
 * Provider-specific I/O and metadata handling for the shared fire runtime.
 *
 * Implementations own their bounded provider window and return borrowed
 * inventories that remain valid until CommitInterval() or AbortInterval().
 * PrepareInterval() runs from FireScheme's step-preparation hook before Run;
 * file, network and host-field access must not be placed in FireScheme::Run.
 */
class FireRuntimeAdapter {
   public:
    virtual ~FireRuntimeAdapter() = default;

    /// Supply the target grid before initialization, when required by the provider.
    /// @param target_grid Target grid for allocation or runtime output.
    virtual void SetTargetGrid(std::shared_ptr<const FireGrid> target_grid) {
        (void)target_grid;
    }
    /// Validate provider configuration and grid dimensions.
    /// @param config Configuration for the operation.
    /// @param nx Number of grid columns.
    /// @param ny Number of grid rows.
    /// @param nz Number of vertical levels.
    virtual void Initialize(const FireConfig& config, int nx, int ny, int nz) = 0;
    /// Prepare a borrowed inventory without advancing the committed watermark.
    /// @param request Interval and cutoff to prepare.
    /// @return A borrowed inventory for the requested interval.
    virtual FireRuntimeInventoryView PrepareInterval(const FireRuntimeIntervalRequest& request) = 0;
    /// Commit the successfully exported interval.
    virtual void CommitInterval() = 0;
    /// Discard an uncommitted interval.
    virtual void AbortInterval() noexcept = 0;
    /// Release provider resources.
    virtual void Finalize() = 0;
};

/// Factory for a provider-specific runtime adapter.
using FireRuntimeAdapterFactory = std::function<std::unique_ptr<FireRuntimeAdapter>()>;

/// Load and validate a target profile outside the core library.
using FireTargetProfileLoader = std::function<FireTargetProfile(const std::string&, const std::string&, const std::string&)>;
/// Register the driver-provided target profile loader.
/// @param loader Profile loader to register.
void RegisterFireTargetProfileLoader(FireTargetProfileLoader loader);
/// Load a target profile using the registered loader.
/// @param path Path to the target profile.
/// @param target_id Target mechanism identifier.
/// @param target_version Target mechanism version.
/// @return The loaded target profile.
FireTargetProfile LoadRegisteredFireTargetProfile(const std::string& path, const std::string& target_id, const std::string& target_version);

/// Register one adapter factory for a provider.
/// @param provider Input provider to register or construct.
/// @param factory Adapter factory to register.
void RegisterFireRuntimeAdapter(FireInputProvider provider, FireRuntimeAdapterFactory factory);
/// Construct the registered adapter for a provider.
/// @param provider Input provider to register or construct.
/// @return The constructed runtime adapter.
std::unique_ptr<FireRuntimeAdapter> CreateFireRuntimeAdapter(FireInputProvider provider);
/// Validate units and names of fire exports against enabled output surfaces.
/// @param config Configuration for the operation.
/// @param scheme Fire scheme whose exports are checked.
void ValidateFireExportDescriptors(const CeceConfig& config, const FireScheme& scheme);

}  // namespace cece
