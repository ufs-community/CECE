import copy
import hashlib
import importlib.util
import re
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "cece_fire_config_schema", ROOT / "src/python/config.py"
)
config = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = config
SPEC.loader.exec_module(config)
FIXTURES = yaml.safe_load((ROOT / "tests/data/fire/config_cases.yaml").read_text())


@pytest.mark.parametrize("case", FIXTURES["cases"], ids=lambda case: case["id"])
def test_shared_fire_configuration_cases(case):
    options = copy.deepcopy(FIXTURES["base_options"])
    options.update(case.get("set", {}))
    for key in case.get("unset", []):
        options.pop(key, None)
    schemes = [{"name": "fire", "options": options}]
    if case.get("duplicate_fire"):
        schemes.append(copy.deepcopy(schemes[0]))
    data = {"physics_schemes": schemes}
    if case["valid"]:
        result = config.CeceConfig.from_dict(data)
        assert result.validate().is_valid
        assert result.to_dict()["physics_schemes"][0]["options"] == options
    else:
        with pytest.raises(ValueError, match=case["error"]):
            config.CeceConfig.from_dict(data)


def test_fire_manifest_aliases_are_rejected(tmp_path):
    source = tmp_path / "source.yaml"
    source.write_text("raw input")
    alias = tmp_path / "alias.yaml"
    alias.symlink_to(source)
    options = dict(
        FIXTURES["base_options"], source_manifest=str(source), input_manifest=str(alias)
    )
    with pytest.raises(ValueError, match="source_manifest"):
        config.PhysicsSchemeConfig(name="fire", options=options).validate()


def test_nuopc_fire_exports_require_fire_and_allow_output_mapping():
    nuopc = {
        "export_fields": {
            "FIRE_CO": {"standard_name": "fire_co_flux"},
            "mapped_fire": {"standard_name": "mapped_fire_flux"},
        }
    }
    options = dict(FIXTURES["base_options"], output_mapping={"FIRE_CO": "mapped_fire"})
    parsed = config.CeceConfig.from_dict({
        "physics_schemes": [{"name": "fire", "options": options}],
        "nuopc": nuopc,
    })
    assert set(parsed.nuopc.export_fields) == {"FIRE_CO", "mapped_fire"}
    with pytest.raises(ValueError, match="not a configured"):
        config.CeceConfig.from_dict({"nuopc": nuopc})


def test_cb6_factor_manifest_matches_pinned_excerpt_without_enabling_production():
    factor_manifest = yaml.safe_load(
        (ROOT / "data/fire/cb6_fire_factors_manifest.yaml").read_text()
    )
    registry = yaml.safe_load((ROOT / "data/fire/asset_registry.yaml").read_text())
    asset = next(item for item in registry["assets"] if item["asset_id"] == "fire-CB6")
    source_path = ROOT / "data/fire/cb6_fire_config.txt"

    assert factor_manifest["factor_semantics_verified"] is True
    assert factor_manifest["production_eligible"] is False
    assert factor_manifest["factor_verification"]["status"] == "verified"
    assert factor_manifest["mechanism_version"] == "r5"
    assert factor_manifest["mechanism_configuration"] == "cb6r5_ae7_aq"
    assert asset["status"] == "verified"
    assert asset["production_use"] is False
    assert registry["production_support"] is False
    assert (
        hashlib.sha256(source_path.read_bytes()).hexdigest() == asset["content_sha256"]
    )

    source_rows = {"PM2.5": {}, "CO": {}}
    row_pattern = re.compile(r"^\s*([A-Z0-9]+)\s+([0-9.]+)\s+(PM2\.5|CO)\s+KG/M2/S\s*$")
    for line in source_path.read_text().splitlines():
        match = row_pattern.match(line)
        if match:
            species, value, base = match.groups()
            source_rows[base][species] = float(value)

    for base, key, expected_count, expected_sum in (
        ("PM2.5", "species_mapping_pm25", 17, 1.0),
        ("CO", "species_mapping_co", 26, 1.1247),
    ):
        factors = factor_manifest[key]["factors"]
        actual = {str(species): float(row["value"]) for species, row in factors.items()}
        assert actual == source_rows[base]
        assert len(actual) == expected_count
        assert sum(actual.values()) == pytest.approx(expected_sum, abs=1e-12)
    assert "NO" in factor_manifest["species_mapping_co"]["factors"]


def test_generated_cb6_profiles_and_product_examples_match_factor_manifest():
    factor_manifest = yaml.safe_load(
        (ROOT / "data/fire/cb6_fire_factors_manifest.yaml").read_text()
    )
    factor_profile = yaml.safe_load(
        (ROOT / "data/fire/cb6_fire_speciation_profile.yaml").read_text()
    )
    target_species = yaml.safe_load(
        (ROOT / "data/fire/cb6_fire_target_species.yaml").read_text()
    )
    native_profile = yaml.safe_load(
        (ROOT / "data/fire/cb6_fire_native_profile.yaml").read_text()
    )

    assert factor_profile["mapping_factor_semantics"] == "independent_coefficients"
    assert factor_profile["production_eligible"] is False
    expected_mappings = []
    for source_species, factor_key in (
        ("CO", "species_mapping_co"),
        ("PM25", "species_mapping_pm25"),
    ):
        for name, row in factor_manifest[factor_key]["factors"].items():
            expected_mappings.append((source_species, name, float(row["value"]), "kg"))
    actual_mappings = [
        (
            row["source_species"],
            row["target_species"],
            float(row["factor"]),
            row["output_unit"],
        )
        for row in factor_profile["typed_mappings"]
    ]
    assert actual_mappings == expected_mappings
    assert len(target_species["species"]) == 43
    assert sum(
        row["factor"]
        for row in factor_profile["typed_mappings"]
        if row["source_species"] == "CO"
    ) == pytest.approx(1.1247)
    assert sum(
        row["factor"]
        for row in factor_profile["typed_mappings"]
        if row["source_species"] == "PM25"
    ) == pytest.approx(1.0)
    assert factor_profile["source_disposition"]["SO2"]["kind"] == "excluded"
    assert native_profile["source_disposition"]["PM25"]["kind"] == "excluded"
    assert native_profile["source_disposition"]["CO"]["kind"] == "mapped"
    for profile in (factor_profile, native_profile):
        for asset in profile["assets"]:
            asset_path = ROOT / "data/fire" / asset["path"]
            assert (
                hashlib.sha256(asset_path.read_bytes()).hexdigest() == asset["sha256"]
            )

    for product in ("rave", "gbbepx"):
        for mode in ("native", "speciation"):
            path = ROOT / f"examples/cece_config_fire_{product}_cb6_{mode}.yaml"
            data = yaml.safe_load(path.read_text())
            assert config.CeceConfig.from_dict(data).validate().is_valid
            options = data["physics_schemes"][0]["options"]
            assert options["product_adapter"] == (
                "rave-v2r0" if product == "rave" else "gbbepx-v4r0"
            )
            assert data["driver"]["grid"]["nz"] == 1
            assert all(
                field["attributes"]["units"] == "kg m-2 s-1"
                for field in data["output"]["fields"]
            )
            expected_profile = (
                "cb6_fire_speciation_profile.yaml"
                if mode == "speciation"
                else "cb6_fire_native_profile.yaml"
            )
            assert options["fire_mapping_file"] == f"data/fire/{expected_profile}"
            expected_diagnostics = (
                (
                    ["PM25", "TPM", "NOX", "VOC"]
                    if product == "rave"
                    else ["PM25", "NOX"]
                )
                if mode == "native"
                else []
            )
            assert options.get("native_diagnostic_species", []) == expected_diagnostics
            assert {
                field["name"]
                for field in data["output"]["fields"]
                if field["name"].startswith("FIRE_NATIVE_")
            } == {f"FIRE_NATIVE_{name}" for name in expected_diagnostics}

    subprocess.run(
        [
            sys.executable,
            str(ROOT / "scripts/generate_fire_cb6_examples.py"),
            "--check",
        ],
        check=True,
    )


def test_gocart2g_profile_asset_hashes_match():
    profile_dir = ROOT / "data/fire"
    profile = yaml.safe_load(
        (profile_dir / "ufschem_gocart2g_profile.yaml").read_text()
    )
    for asset in profile["assets"]:
        assert (
            hashlib.sha256((profile_dir / asset["path"]).read_bytes()).hexdigest()
            == asset["sha256"]
        )


def test_formatted_fire_fixture_manifest_hashes_match():
    fixture_dir = ROOT / "tests/data/fire/product_samples"
    cases = yaml.safe_load((fixture_dir.parent / "product_cases.yaml").read_text())
    registry = yaml.safe_load((ROOT / "data/fire/asset_registry.yaml").read_text())
    synthetic = next(
        asset
        for asset in registry["assets"]
        if asset["asset_id"] == "synthetic-constant-power-v1"
    )
    assert (
        hashlib.sha256(
            (ROOT / "data/fire" / synthetic["local_path"]).read_bytes()
        ).hexdigest()
        == synthetic["content_sha256"]
    )
    reference = cases["chemistry_profile_reference"]
    assert (
        hashlib.sha256(
            (fixture_dir.parent / reference["factor_manifest"]).read_bytes()
        ).hexdigest()
        == reference["factor_manifest_sha256"]
    )
    rave, gbbepx = cases["cases"]
    assert (
        hashlib.sha256(
            (fixture_dir / rave["reference_series_manifest"]).read_bytes()
        ).hexdigest()
        == rave["reference_series_manifest_sha256"]
    )
    assert (
        hashlib.sha256(
            (fixture_dir / gbbepx["decoder_fixture_manifest"]).read_bytes()
        ).hexdigest()
        == gbbepx["decoder_fixture_manifest_sha256"]
    )
    series = yaml.safe_load(
        (fixture_dir / gbbepx["decoder_fixture_manifest"]).read_text()
    )["reference_series"][0]
    assert (
        hashlib.sha256((fixture_dir / series["manifest"]).read_bytes()).hexdigest()
        == series["manifest_sha256"]
    )


def test_t027_product_acceptance_record_matches_verified_examples():
    cases = yaml.safe_load((ROOT / "tests/data/fire/product_cases.yaml").read_text())
    acceptance = yaml.safe_load(
        (ROOT / "tests/data/fire/product_acceptance.yaml").read_text()
    )

    assert (
        cases["status"] == "nonproduction_examples_preflighted_normalized_and_executed"
    )
    assert (
        acceptance["status"]
        == "nonproduction_examples_preflighted_normalized_and_executed"
    )
    assert acceptance["scope"].startswith("US1 nonproduction product examples")
    assert (
        acceptance["evidence"]["local_validation"]["new_conservation_tests_executed"]
        is True
    )
    assert acceptance["evidence"]["local_validation"]["standalone_driver"] == (
        "4 of 4 native/factor product configurations completed and wrote NetCDF output."
    )

    for relative_path in acceptance["artifacts"]["runtime_configurations"]:
        assert (ROOT / "tests/data/fire" / relative_path).resolve().is_file()
    # These are historical generated outputs, not files included in a clean checkout.
    assert len(acceptance["artifacts"]["normalized_output_manifests"]) == 2
    assert len(acceptance["artifacts"]["standalone_outputs"]) == 4

    assert acceptance["unsupported_or_failed"]
    assert len(acceptance["artifacts"]["required_before_acceptance"]) == 3
