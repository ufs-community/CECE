#!/bin/bash
# setup_hemco_examples.sh
# Sets up CECE configuration files mimicking all 6 basic examples from HEMCO documentation.

set -euo pipefail

mkdir -p examples
mkdir -p scripts/data_download
script_dir="$(dirname "$0")"

# Helper to generate download script for an example
generate_download_script() {
    local ex_num=$1
    local script_file="scripts/data_download/download_ex${ex_num}.sh"
    shift
    cat <<EOF > "$script_file"
#!/bin/bash
set -euo pipefail
mkdir -p data
EOF
    for path in "$@"; do
        echo "\"${script_dir}/download_hemco_data.py\" \"${path}\" -o \"data/\$(basename \"${path}\")\"" >> "$script_file"
    done
    chmod +x "$script_file"
}

# Example 1: Add global anthropogenic emissions (MACCity CO)
cat <<EOF > examples/cece_config_ex1.yaml
driver:
  start_time: "2014-07-01T00:00:00"
  end_time: "2014-07-01T05:00:00"
  timestep_seconds: 3600
  # The regular target grid is specified by its edge extents below.
  geometry_reconstruction: "rectilinear_midpoint"
  grid:
    # Global rectilinear target; the driver regrids the 4x5 MACCity
    # source onto it. lon/lat_min/max are cell edges.
    nx: 72
    ny: 46
    lon_min: -180.0
    lon_max: 180.0
    lat_min: -90.0
    lat_max: 90.0

meteorology:
  hourly_scalfact: HOURLY_SCALFACT

species:
  co:
    - field: "MACCITY"
      operation: "add"
      scale: 1.0
      scale_fields: ["hourly_scalfact"]

cece_data:
  streams:
    - name: "MACCITY"
      file: "data/MACCity_4x5.nc"
      # MACCity supplies cell centres without CF bounds; its regular 4x5
      # geometry is reconstructed from the coordinate midpoints.
      geometry_reconstruction: "rectilinear_midpoint"
      variables:
        - file: "MACCity"
          model: "MACCITY"
    - name: "HOURLY_SCALFACT"
      file: "data/hourly.nc"
      geometry_reconstruction: "rectilinear_midpoint"
EOF
generate_download_script 1 "HEMCO/MACCITY/v2014-07/MACCity_4x5.nc"

# Example 2: Overlay regional emissions
cat <<EOF > examples/cece_config_ex2.yaml
driver:
  start_time: "2020-01-01T00:00:00"
  end_time: "2020-01-01T02:00:00"
  timestep_seconds: 3600
  geometry_reconstruction: "rectilinear_midpoint"
  grid:
    nx: 8
    ny: 6
    lon_min: -20.0
    lon_max: 40.0
    lat_min: 35.0
    lat_max: 70.0

meteorology:
  hourly_scalfact: HOURLY_SCALFACT
  mask_europe: MASK_EUROPE

species:
  co:
    - field: "MACCITY_CO"
      category: "anthropogenic"
      hierarchy: 1
      operation: "add"
      scale_fields: ["hourly_scalfact"]
    - field: "EMEP_CO"
      category: "anthropogenic"
      hierarchy: 2
      operation: "replace"
      mask: "mask_europe"
      scale_fields: ["hourly_scalfact"]

cece_data:
  streams:
    - name: "MACCITY_CO"
      file: "data/MACCity_4x5.nc"
      geometry_reconstruction: "rectilinear_midpoint"
      variables:
        - file: "MACCity"
          model: "MACCITY_CO"
    - name: "EMEP_CO"
      file: "data/EMEP_2000.nc"
      geometry_reconstruction: "rectilinear_midpoint"
    - name: "HOURLY_SCALFACT"
      file: "data/hourly.nc"
    - name: "MASK_EUROPE"
      file: "data/Canada_mask.gen.1x1.nc"
      geometry_reconstruction: "rectilinear_midpoint"
EOF
generate_download_script 2 "HEMCO/MACCITY/v2014-07/MACCity_4x5.nc" "HEMCO/MASKS/v2014-07/Canada_mask.gen.1x1.nc"

# Example 3: Adding the AEIC aircraft emissions
cat <<EOF > examples/cece_config_ex3.yaml
driver:
  start_time: "2020-01-01T00:00:00"
  end_time: "2020-01-01T01:00:00"
  timestep_seconds: 3600
  geometry_reconstruction: "rectilinear_midpoint"
  grid:
    nx: 2
    ny: 2
    lon_min: -180.0
    lon_max: 180.0
    lat_min: -90.0
    lat_max: 90.0

species:
  co:
    - field: "MACCITY_CO"
      category: "anthropogenic"
      hierarchy: 1
      operation: "add"
    - field: "AEIC_CO"
      category: "aircraft"
      hierarchy: 1
      operation: "add"

cece_data:
  streams:
    - name: "MACCITY_CO"
      file: "data/MACCity_4x5.nc"
      geometry_reconstruction: "rectilinear_midpoint"
      variables:
        - file: "MACCity"
          model: "MACCITY_CO"
    - name: "AEIC_CO"
      file: "data/AEIC.nc"
      geometry_reconstruction: "rectilinear_midpoint"
      variables:
        - file: CO
          model: AEIC_CO
EOF
generate_download_script 3 "HEMCO/MACCITY/v2014-07/MACCity_4x5.nc" "HEMCO/AEIC/v2015-01/AEIC.nc"

# Example 4: Add biomass burning emissions
cat <<EOF > examples/cece_config_ex4.yaml
driver:
  start_time: "2020-01-01T00:00:00"
  end_time: "2020-01-02T00:00:00"
  timestep_seconds: 3600
  geometry_reconstruction: "rectilinear_midpoint"
  grid:
    nx: 6
    ny: 4

species:
  co:
    - field: "MACCITY_CO"
      category: "anthropogenic"
      hierarchy: 1
      operation: "add"

cece_data:
  streams:
    - name: "MACCITY_CO"
      file: "data/MACCity_4x5.nc"
      variables:
        - file: "MACCity"
          model: "MACCITY_CO"
      geometry_reconstruction: "rectilinear_midpoint"
    - name: "GFED_WDL"
      file: "data/GFED4_gen.025x025.199701.nc"
      geometry_reconstruction: "rectilinear_midpoint"
      variables:
        - file: "DM_TOTL"
          model: "GFED_WDL"
EOF
generate_download_script 4 "HEMCO/MACCITY/v2014-07/MACCity_4x5.nc" "HEMCO/GFED4/v2015-10/1997/GFED4_gen.025x025.199701.nc"

# Example 5: Tell HEMCO to use additional species
cat <<EOF > examples/cece_config_ex5.yaml
driver:
  start_time: "2020-01-01T00:00:00"
  end_time: "2020-01-01T06:00:00"
  timestep_seconds: 3600
  geometry_reconstruction: "rectilinear_midpoint"
  grid:
    nx: 270
    ny: 135

species:
  co:
    - field: "MACCITY_CO"
      operation: "add"
  "no":
    - field: "MACCITY_NO"
      operation: "add"
  so2:
    - field: "MACCITY_SO2"
      operation: "add"

cece_data:
  streams:
    - name: "MACCITY_CO"
      file: "data/MACCity_4x5.nc"
      geometry_reconstruction: "rectilinear_midpoint"
      variables:
        - file: "MACCity"
          model: "MACCITY_CO"
    - name: "MACCITY_NO"
      file: "data/MACCity_anthro_NOx_2000-2010_16080.nc"
      geometry_reconstruction: "rectilinear_midpoint"
      time_var: "date"
      variables:
        - file: "MACCity"
          model: "MACCITY_NO"
    - name: "MACCITY_SO2"
      file: "data/MACCity_anthro_SO2_2000-2010_16080.nc"
      geometry_reconstruction: "rectilinear_midpoint"
      time_var: "date"
      variables:
        - file: "MACCity"
          model: "MACCITY_SO2"
EOF
generate_download_script 5 "HEMCO/MACCITY/v2014-07/MACCity_4x5.nc" "HEMCO/MACCITY/v2014-07/MACCity_anthro_NOx_2000-2010_16080.nc" "HEMCO/MACCITY/v2014-07/MACCity_anthro_SO2_2000-2010_16080.nc"

# Example 6: Non-separated inventories
cat <<EOF > examples/cece_config_ex6.yaml
driver:
  start_time: "2020-01-01T00:00:00"
  end_time: "2020-01-01T04:00:00"
  timestep_seconds: 3600
  geometry_reconstruction: "rectilinear_midpoint"
  grid:
    nx: 4
    ny: 4

species:
  "no":
    - field: "EDGAR_NO_POW"
      category: "anthropogenic"
      operation: "add"
    - field: "CEDS_NO_AGR"
      category: "anthropogenic"
      operation: "add"

cece_data:
  streams:
    - name: "EDGAR_NO_POW"
      file: "data/EDGAR_v43.NOx.POW.0.1x0.1.nc"
      geometry_reconstruction: "rectilinear_midpoint"
      variables:
        - file: "emi_nox"
          model: "EDGAR_NO_POW"
    - name: "CEDS_NO_AGR"
      file: "data/ALK4_butanes-em-total-anthro_CEDS_1970.nc"
      geometry_reconstruction: "rectilinear_midpoint"
      variables:
        - file: "ALK4_butanes_agr"
          model: "CEDS_NO_AGR"
EOF
generate_download_script 6 "HEMCO/EDGARv43/v2016-11/EDGAR_v43.NOx.POW.0.1x0.1.nc" "HEMCO/CEDS/v2020-08/1970/ALK4_butanes-em-total-anthro_CEDS_1970.nc"

echo "All 6 CECE example configurations created in the 'examples/' directory."
