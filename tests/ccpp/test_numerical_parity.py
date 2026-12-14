"""Compare actual generated CCPP calls against Python over the same native kernels."""

import json
import os
import subprocess
from pathlib import Path

import cece
import numpy as np
import pytest

ROOT = Path(__file__).resolve().parents[2]
EXE = Path(
    os.environ.get(
        "CECE_CCPP_SUITE_EXE",
        str(ROOT / "build/src/driver/ccpp/tests/test_cece_ccpp_suite"),
    )
)


@pytest.mark.skipif(
    not EXE.exists(), reason="build the real CCPP generated-suite target first"
)
def test_generated_ccpp_fluxes_match_python(tmp_path):
    output = tmp_path / "flux.txt"
    subprocess.run(
        [str(EXE), str(ROOT), str(output)], check=True, capture_output=True, text=True
    )
    reference = np.loadtxt(output)
    manifest = json.loads(
        (ROOT / "tests/data/interfaces/megan3-cb6-species-v1.json").read_text()
    )
    assert reference.shape == (len(manifest["species"]) + 1, 3)
    # The Fortran host stores forcing as kind_phys=c_float and widens it at
    # the C ABI boundary; round-trip the Python forcing through float32 so
    # both sides consume bit-identical values.
    forcing = {
        name: np.full(3, np.float32(value), dtype=np.float64)
        for name, value in {
            "temperature": 303.0,
            "leaf_area_index": 3.0,
            "leaf_area_index_prev": 3.0,
            "par_direct": 300.0,
            "par_diffuse": 100.0,
            "solar_cosine": 0.8,
            "soil_moisture_root": 0.2,
            "wind_speed": 2.0,
            "soil_temperature": 303.0,
            "soil_moisture": 0.2,
        }.items()
    }
    # Effective histories must match tests/ccpp/host.F90 exactly; the PAR
    # history in particular feeds GammaPAR and differs from the Python
    # MeganHistory defaults (400 vs 84 W m-2).
    with cece.Model(
        ["bdsnp", "megan3"],
        grid=cece.Grid.columns([0, 1, 2], [30, 31, 32]),
        options={
            "bdsnp": {"soil_no_method": "yl95"},
            "megan3": {
                "temperature_history_k": 297.0,
                "par_history_wm2": 400.0,
                "days_between_lai": 30.0,
                "day_of_year": 180,
            },
        },
    ) as model:
        model.set_inputs(forcing)
        result = model.step(time=0, dt=3600)
    # Host results round-trip through kind_phys=c_float, so agreement is
    # bounded by float32 output rounding (~1e-6 relative), not float64.
    for i, name in enumerate(manifest["species"]):
        np.testing.assert_allclose(
            result[name], reference[i], rtol=1e-6, atol=1e-27, err_msg=name
        )
    np.testing.assert_allclose(
        result.soil_nox_emissions, reference[-1], rtol=1e-6, atol=1e-27
    )
