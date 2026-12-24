# AGENTS.md — CECE

CECE (Community Emissions Computing Engine) is a C++20, Kokkos-based emissions component for Earth system models. It runs through a standalone C++ driver or a coupled ESMF/NUOPC Fortran cap. Both use the shared `cece_sim_*` C ABI. Optional Python bindings use pybind11.

## Architecture

| Area | Location or service | Guidance |
| --- | --- | --- |
| Core compute and stacking | `include/cece/`, `src/core/` | Keep emission stacking, category resolution, masks, and scale factors in the core. Keep device code free of host services, ESMF/NUOPC types, and MPI calls. |
| Physics schemes | `src/core/physics/` | Use device-accessible Kokkos Views, grid fields, and typed time and configuration inputs. Keep file I/O, YAML parsing, clock mutation, and logging outside kernels. Use supplied grid geometry. |
| Inventory and diagnostic I/O | HELM AMIO | Route new inventory reads, staging, and NetCDF diagnostic writes through AMIO. Keep species chemistry in CECE. |
| Grid geometry and regridding | HELM AXIS | Use AXIS for named grids, coordinate and corner geometry, and conservative regridding. Keep remapping out of physics schemes and mode entry points. |
| Time and calendar | HELM TICK and existing CECE time helpers | Reuse existing helpers for simulation time, calendar operations, and stream time bounds. Translate ESMF clock values at the cap boundary. |
| MPI and domain communication | HELM HALO and host adapters | Pass the scoped communicator into shared code and reuse HALO for communication. Keep raw MPI lifecycle calls at the host boundary and avoid introducing new `MPI_COMM_WORLD` references in shared code. |
| Pipeline orchestration | HELM DAGR and the shared CECE lifecycle | Use the existing DAGR integration for graph configuration. Emission computation currently runs synchronously through the shared run loop. Keep new stage dependencies explicit and avoid hidden ordering through globals or ad hoc thread pools. |
| Configuration | HELM CONF | Parse YAML through CONF during initialization and pass typed values into compute code. Reuse the existing parser for each configuration domain, such as `cece_data.streams`. Avoid direct `yaml-cpp` calls in production code and YAML parsing in the timestep loop. |
| Logging | `include/cece/cece_logger.hpp`, backed by HELM LOGS | Use CECE's logging wrappers for rank-aware host diagnostics. Keep logging outside Kokkos kernels. |
| Drivers and NUOPC cap | `src/main.cpp`, `src/driver/nuopc/cece_cap.F90` | Keep mode-specific setup and ESMF state translation at the entry points. Put shared lifecycle sequencing in `src/driver/cece_simulation.cpp` and keep the C declarations and Fortran bindings aligned when changing the `cece_sim_*` interface. |
| Python bindings | `src/python/` | Reuse the C++ implementation and preserve exception translation. Preserve buffer ownership, lifetime, layout, and memory-space semantics when sharing or copying NumPy buffers. Release the GIL for native work that does not access Python objects. |

When a HELM limitation blocks CECE work, identify the responsible HELM library and propose an upstream bug report or feature request before adding a CECE workaround. Describe the missing or incorrect behavior, how it affects CECE, and what change in HELM would address it. If CECE needs a temporary workaround, explain why, keep it narrowly scoped, and document when it can be removed.

## Implementation rules

- Reuse existing C and C++ code where possible. When multiple callers need the same implementation, factor it into an appropriate shared header or library.
- Keep host-only containers, filesystem paths, host service objects, heap allocation, and virtual dispatch out of device code.
- Ensure Views are accessible from the execution space that uses them. Use host mirrors and explicit copies or existing synchronization mechanisms when crossing memory spaces.
- Use `std::filesystem::path` for host-side paths. Convert to strings at API boundaries that require them.
- Keep container-specific MPI flags behind `CECE_MPIEXEC_CONTAINER_FLAGS`. Leave it `OFF` for HPC builds and follow the launcher guidance in [Running the CECE test suite on Slurm](scripts/run-tests-slurm.README.md).
- Keep dependency changes and edits under `spack/` and `modulefiles/` outside the change scope unless explicitly requested.

## Build, test, and lint

On a fresh checkout, initialize the pinned submodules.

```bash
git submodule update --init --recursive
```

Use the container helper for a targeted standalone build while iterating.

```bash
python3 scripts/build-and-test-container.py --no-test --target cece_standalone_driver --jobs 4
```

Build and run the registered tests for the container configuration.

```bash
python3 scripts/build-and-test-container.py --jobs 4
```

For a manual build inside the `./setup.sh` container, run these commands from the repository root.

```bash
cmake -S . -B build -DCECE_MPIEXEC_CONTAINER_FLAGS=ON
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

For coupled verification, configure with `-DENABLE_ESMF=ON` in an environment with ESMF and a Fortran compiler. Build both drivers and the test tools. When the CEDS fixture is available, confirm that `test_driver_nuopc_parity` is registered and run it.

```bash
ctest --test-dir build -N -R '^test_driver_nuopc_parity$'
ctest --test-dir build -R '^test_driver_nuopc_parity$' --output-on-failure
```

Run the default pre-commit hooks. Run the manual C++ similarity hook to highlight duplicated C or C++ code.

```bash
pre-commit run --all-files
pre-commit run symilar-cpp --hook-stage manual --all-files
```

## Verification and pull requests

1. Check that new code uses the designated host services and keeps device code portable.
2. For shared lifecycle, core interface, or physics changes, build the standalone driver and the NUOPC cap. Run the parity test when its prerequisites are available. Report which modes and tests you verified.
3. Add a focused test for a new physics scheme, configuration option, or diagnostic export. Test numerical behavior with a small CPU/Kokkos case and exercise configuration changes with a minimal YAML fixture where applicable.
4. When adding or renaming a YAML key, update [the configuration reference](docs/configuration.md) and verify the affected [examples](examples/).
5. Use Conventional Commit titles with a scope where useful, such as `feat(lightning): add a scheme option` or `fix(driver-config): validate timestep bounds`.
