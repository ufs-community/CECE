#!/bin/bash
set -euo pipefail
mkdir -p data
./scripts/download_hemco_data.py HEMCO/MACCITY/v2014-07/MACCity_4x5.nc -o "data/$(basename HEMCO/MACCITY/v2014-07/MACCity_4x5.nc)"
