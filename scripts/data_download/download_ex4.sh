#!/bin/bash
set -euo pipefail
mkdir -p data
./scripts/download_hemco_data.py HEMCO/HTAPv3/v2022-12/2018/HTAPv3_NO_0.1x0.1_2018.nc -o "data/$(basename HEMCO/HTAPv3/v2022-12/2018/HTAPv3_NO_0.1x0.1_2018.nc)"
