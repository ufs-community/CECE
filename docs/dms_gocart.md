# DMS (GOCART2G)

## Overview

Computes oceanic dimethyl sulfide (DMS) emissions with a native Kokkos replica
of `DMSemission` from the GOCART2G process library
([`GOCART2G_Process.F90`](https://github.com/GEOS-ESM/GOCART/blob/main/Process_Library/GOCART2G_Process.F90)).
The sea-to-air transfer depends on surface temperature and 10-m wind speed:

- Schmidt number of CO2 is taken as 600.
- Schmidt number of DMS follows Saltzman et al. (1993), with the temperature
  capped at 28 °C (the fit breaks down for high SST).
- Transfer velocity follows Liss and Merlivat (1986).

This scheme is separate from the HEMCO-based [`dms`](dms.md) scheme
(Nightingale et al. 2000 transfer velocity) and leaves it unchanged.

References:
- Liss, P.S., and Merlivat, L. (1986), Air-sea gas exchange rates: Introduction and synthesis, in *The Role of Air-Sea Exchange in Geochemical Cycling*, 113–127.
- Saltzman, E.S., et al. (1993), Experimental determination of the diffusion coefficient of dimethylsulfide in water, *J. Geophys. Res.*, 98(C9), 16481–16486.

## Registration Name

- Native C++ (Kokkos): `"dms_gocart"`

## Configuration Parameters

| YAML Key | Type | Default | Description |
| --- | --- | --- | --- |
| `mechanism_file` | string | `data/speciation/spc_gocart.yaml` | MICM mechanism file providing the species molecular weight (GOCART `fMassDMS`). |
| `speciation_file` | string | `data/speciation/map_gocart.yaml` | Map whose dataset selects the emitted species (GOCART `nDMS`) and its scale. |
| `speciation_dataset` | string | `DMS` | Dataset within the map; must hold exactly one identity mapping. |

The GOCART mechanism defines `DMS` with GOCART's `fMassDMS = 62 g/mol`
(`0.062 kg/mol`), and the GOCART map's `DMS` dataset maps it onto itself
(snippet from `data/speciation/map_gocart.yaml`, not a CECE config):

<!-- cece-validate: skip -->
```yaml
datasets:
  DMS:
    DMS:
      DMS: 1.0   # identity mapping; the value scales the emission
```

## Import Fields

Resolved through `input_mapping`. Only level 0 (the surface layer) is read.

| Internal Name | Units | Description |
| --- | --- | --- |
| `tmpu` | K | Surface-layer air temperature (GOCART uses the lowest model layer as a proxy for SST) |
| `u10m` | m/s | 10-m eastward wind |
| `v10m` | m/s | 10-m northward wind |
| `lwi` | 1 | Land/water/ice flag (0 = ocean, 1 = land, 2 = sea ice) |
| `dmso_conc` | nmol/L | Seawater DMS concentration (e.g. Lana et al. 2011 climatology) |

## Export Fields

| Field Name | Units | Description |
| --- | --- | --- |
| `dms_emis` | kg/m²/s | DMS emission flux (GOCART `SU_emis(:,:,nDMS)`) |

## Algorithm

For each cell, the flux is zero unless `lwi == 0` (ocean). For ocean cells:

1. `sst = min(tmpu − 273.15, 28)`; cells with `sst < −20` emit nothing.
2. `Sc = 2764.0 − 147.12·sst + 3.726·sst² − 0.038·sst³`. The constant 2764.0
   is kept verbatim from GOCART2G for parity; Saltzman et al. (1993) report
   2674.0, which the separate [`dms`](dms.md) scheme uses. With 2764.0 the
   Schmidt number is about 10% higher at 20 °C, giving a flux about 5% lower.
3. `w10m = sqrt(u10m² + v10m²)` and transfer velocity `kw` [cm/hr]:
   - `w10m ≤ 3.6`: `0.17·w10m·(600/Sc)^0.667`
   - `w10m ≤ 13`: `(2.85·w10m − 9.65)·(600/Sc)^0.5`
   - otherwise: `(5.90·w10m − 49.3)·(600/Sc)^0.5`
4. `flux = scale · kw/(100·3600) · (MW/1000) · dmso_conc·1e-6` [kg m⁻² s⁻¹],
   where `scale` is the map's identity scale factor (1.0 by default).

## Differences from the GOCART Fortran

- GOCART's `km` argument is dropped. GOCART indexes the surface as layer `km`
  (top-down vertical), and CECE reads level 0 of the surface imports.
- `nDMS` is replaced by the species selected in the map dataset, and `fMassDMS`
  is read from the mechanism file.
- Only the flux is exported. GOCART also adds `flux·cdt·grav/delp` to the DMS
  mixing ratio, but that tracer update belongs to the host model, so `cdt`,
  `grav`, and `delp` are not needed.
- Computations use double precision (GOCART uses default `real`).

## YAML Configuration Example

```yaml
physics_schemes:
  - name: dms_gocart
    options:
      mechanism_file: data/speciation/spc_gocart.yaml
      speciation_file: data/speciation/map_gocart.yaml
      speciation_dataset: DMS
      input_mapping:
        tmpu: TS
        u10m: U10M
        v10m: V10M
        lwi: LWI
        dmso_conc: DMSO
      output_mapping:
        dms_emis: DMS_EMIS
```

`lwi` is compared exactly against 0, so regrid it with nearest neighbour
(`mapalgo: nn`) to avoid fractional coastal values. The Lana et al. (2011)
DMSO climatology has cell centers only, so regridding it conservatively
(`mapalgo: consd`, as GOCART2G does) needs
`geometry_reconstruction: rectilinear_midpoint` on the stream, and on `driver`
when the destination is a generated lat/lon grid. See
`examples/cece_config_dms_gocart.yaml` for a complete configuration.
