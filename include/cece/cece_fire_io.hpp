// SPDX-License-Identifier: Apache-2.0
#pragma once

namespace cece {

/// Register the driver-provided target profile loader, including for coupled inputs.
void RegisterFireProfileLoader();

/**
 * Register the driver-provided prepared fire adapter before core initialization.
 * Repeated calls are safe; an existing conflicting factory is reported.
 */
void RegisterPreparedFireRuntimeAdapter();

}  // namespace cece
