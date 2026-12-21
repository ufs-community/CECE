import importlib.util
import sys
from pathlib import Path
from textwrap import dedent

import pytest

CONFIG_PATH = Path(__file__).parents[1] / "src" / "python" / "config.py"
SPEC = importlib.util.spec_from_file_location("cece_config_schema", CONFIG_PATH)
config = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = config
SPEC.loader.exec_module(config)


@pytest.fixture
def valid_config():
    return {
        "species": {
            "NOx": [
                {
                    "field": "NOX_EMIS",
                    "operation": "add",
                    "mask": "land_mask",
                    "category": "anthropogenic",
                    "hierarchy": 2,
                    "scale_fields": ["temperature"],
                    "diurnal_cycle": "traffic",
                    "weekly_cycle": "weekday",
                    "seasonal_cycle": "seasonal",
                    "vdist": {
                        "method": "height",
                        "h_start": 100.0,
                        "h_end": 500.0,
                    },
                }
            ]
        },
        "temporal_profiles": {
            "traffic": [1.0] * 24,
            "weekday": [1.0] * 7,
            "seasonal": [1.0] * 12,
        },
        "meteorology": {"temperature": "T2M"},
        "scale_factors": {"monthly": "MONTHLY_FACTOR"},
        "masks": {"land_mask": "LAND_FRACTION"},
        "met_registry": {"temperature": ["T2M", "TEMP"]},
        "physics_schemes": [
            {
                "name": "megan",
                "language": "cxx",
                "refresh_interval_seconds": 600,
                "options": {"input_mapping": {"temperature": "T2M"}},
            }
        ],
        "cece_data": {
            "debug_level": 1,
            "streams": [
                {
                    "name": "NOX_EMIS",
                    "file": "emissions.nc",
                    "variables": [
                        {"file": "NOX_FILE", "model": "NOX_EMIS", "levels": 3}
                    ],
                    "cadence": "monthly",
                    "time_units": "days since 2000-01-01",
                    "calendar": "gregorian",
                    "data_model": "classic",
                }
            ],
        },
        "driver": {
            "start_time": "2020-01-01T00:00:00",
            "end_time": "2020-01-02T00:00:00",
            "timestep_seconds": 3600,
            "grid": {"nx": 10, "ny": 5},
        },
        "diagnostics": {"output_interval": 3600, "variables": ["NOx"]},
        "vertical_grid": {"type": "fv3", "ak_field": "AK"},
        "output": {
            "enabled": True,
            "fields": [{"name": "NOx", "attributes": {"units": "kg/m2/s"}}],
        },
    }


def test_full_schema_round_trips_with_canonical_yaml_keys(valid_config):
    parsed = config.CeceConfig.from_dict(valid_config)

    assert parsed.validate().is_valid
    dumped = parsed.to_dict()
    layer = dumped["species"]["NOx"][0]
    assert layer["vdist"] == {
        "method": "height",
        "layer_start": 0,
        "layer_end": 0,
        "p_start": 0.0,
        "p_end": 0.0,
        "h_start": 100.0,
        "h_end": 500.0,
    }
    assert "vdist_method" not in layer
    assert dumped["cece_data"]["streams"][0]["variables"][0]["levels"] == 3
    assert config.CeceConfig.from_dict(dumped).to_dict() == dumped


def test_yaml_load_uses_nested_vertical_distribution():
    yaml_text = dedent(
        """\
species:
  CO:
    - field: CO
      operation: add
      vdist:
        method: range
        layer_start: 1
        layer_end: 3
        """
    )

    parsed = config.CeceConfig.from_yaml(yaml_text)

    assert parsed.species["CO"][0].vdist.layer_start == 1
    assert parsed.to_dict()["species"]["CO"][0]["vdist"]["method"] == "range"


def test_empty_config_round_trips():
    dumped = config.CeceConfig().to_dict()

    assert config.CeceConfig.from_dict(dumped).to_dict() == dumped


@pytest.mark.parametrize(
    ("field", "value", "message"),
    [
        ("grid_name", None, "driver.grid.grid_name must be a non-empty string"),
        ("nx", True, "driver.grid.nx must be an integer"),
        ("ny", 1.0, "driver.grid.ny must be an integer"),
        ("nz", 0, "driver.grid.nz must be >= 1"),
        ("lon_min", "-1", "driver.grid.lon_min must be a number"),
        ("lat_min", float("nan"), "driver.grid.lat_min must be finite"),
        ("lat_max", 91, "driver.grid latitude bounds must be within [-90, 90]"),
    ],
)
def test_grid_validation_keeps_strict_types_and_error_messages(field, value, message):
    grid = config.GridConfig()
    setattr(grid, field, value)
    with pytest.raises(ValueError) as error:
        grid.validate()
    assert str(error.value) == message


def test_grid_validation_remains_deferred_and_preserves_round_trip():
    parsed = config.CeceConfig.from_dict({"driver": {"grid": {"nx": 3}}})
    assert parsed.driver is not None
    grid = parsed.driver.grid
    grid.nx = True
    result = parsed.validate()
    assert not result.is_valid
    assert "driver: driver.grid.nx must be an integer" in result.errors
    grid.nx = 5
    assert parsed.validate().is_valid
    assert parsed.to_dict()["driver"]["grid"]["nx"] == 5


def test_grid_validation_reports_first_error_in_field_order():
    grid = config.GridConfig(nx=0)
    grid.ny = "invalid"  # type: ignore[assignment]
    with pytest.raises(ValueError) as error:
        grid.validate()
    assert str(error.value) == "driver.grid.nx must be >= 1"


def test_grid_validation_preserves_large_integer_coordinate_order():
    grid = config.GridConfig(lon_min=2**53, lon_max=2**53 + 1)
    grid.validate()
    assert grid.lon_max == 2**53 + 1


def test_grid_validation_preserves_first_error_before_coordinate_overflow():
    grid = config.GridConfig(nx=0, lon_min=10**400)
    with pytest.raises(ValueError, match=r"driver\.grid\.nx must be >= 1"):
        grid.validate()

    grid.nx = 1
    with pytest.raises(OverflowError, match="int too large to convert to float"):
        grid.validate()


def test_runtime_driver_grid_name_and_log_file_round_trip():
    parsed = config.CeceConfig.from_dict({
        "driver": {
            "log_file": "cece.log",
            "earthaccess_helper": "scripts/cece_earthaccess_standalone_ingest.py",
            "grid": {"grid_name": "F360", "nz": 72},
        }
    })

    dumped = parsed.to_dict()["driver"]
    assert dumped["log_file"] == "cece.log"
    assert dumped["earthaccess_helper"] == (
        "scripts/cece_earthaccess_standalone_ingest.py"
    )
    assert dumped["grid"]["grid_name"] == "F360"
    assert config.CeceConfig.from_dict({"driver": dumped}).to_dict()["driver"] == dumped


def test_output_global_attributes_round_trip():
    parsed = config.CeceConfig.from_dict({
        "output": {
            "global_attributes": {"title": "Example run"},
            "amio_staging_buffer_count": 3,
            "amio_staging_buffer_capacity_bytes": 134217728,
            "amio_staging_timeout_ms": 30000,
        }
    })

    output = parsed.to_dict()["output"]
    assert output["global_attributes"] == {"title": "Example run"}
    assert output["amio_staging_buffer_count"] == 3
    assert output["amio_staging_buffer_capacity_bytes"] == 134217728
    assert output["amio_staging_timeout_ms"] == 30000
    assert config.CeceConfig.from_dict({"output": output}).to_dict()["output"] == output


def test_output_diagnostics_is_rejected_as_unsupported():
    with pytest.raises(ValueError, match="output: unknown key 'diagnostics'"):
        config.CeceConfig.from_dict({"output": {"diagnostics": True}})


def test_diagnostics_publication_keys_round_trip():
    parsed = config.CeceConfig.from_dict({
        "diagnostics": {
            "output_interval_seconds": 7200,
            "variables": ["temperature_anomaly"],
        },
        "output": {"enabled": True, "include_diagnostics": True},
    })

    diagnostics = parsed.to_dict()["diagnostics"]
    output = parsed.to_dict()["output"]
    assert diagnostics["output_interval_seconds"] == 7200
    assert output["include_diagnostics"] is True
    assert config.CeceConfig.from_dict(parsed.to_dict()).to_dict() == parsed.to_dict()


def test_deprecated_output_interval_alias_still_parses_and_canonical_wins():
    parsed = config.CeceConfig.from_dict({
        "diagnostics": {"output_interval": 3600, "output_interval_seconds": 7200}
    })
    assert parsed.diagnostics.output_interval_seconds == 7200

    alias_only = config.CeceConfig.from_dict({"diagnostics": {"output_interval": 3600}})
    assert alias_only.diagnostics.output_interval_seconds == 3600


def test_stream_defaults_match_runtime_and_are_omitted_when_serialized():
    parsed = config.CeceConfig.from_dict({
        "cece_data": {
            "streams": [
                {
                    "name": "CO",
                    "file": "co.nc",
                    "variables": [{"file": "CO_FILE", "model": "CO"}],
                }
            ]
        }
    })

    stream = parsed.cece_data["streams"][0]
    assert (stream.mapalgo, stream.tintalgo) == ("consd", "nearest")
    assert (stream.yearFirst, stream.yearLast, stream.yearAlign) == (0, 0, 0)
    serialized = parsed.to_dict()["cece_data"]["streams"][0]
    assert serialized == {
        "name": "CO",
        "file": "co.nc",
        "variables": [{"file": "CO_FILE", "model": "CO"}],
    }
    assert config.CeceConfig.from_dict(parsed.to_dict()).to_dict() == parsed.to_dict()


def test_stream_variables_default_to_the_stream_name():
    for variables in (None, []):
        stream = {"name": "CO", "file": "co.nc"}
        if variables is not None:
            stream["variables"] = variables
        parsed = config.CeceConfig.from_dict({"cece_data": {"streams": [stream]}})
        mapping = parsed.cece_data["streams"][0].variables[0]
        assert (mapping.file, mapping.model) == ("CO", "CO")

    programmatic = config.CeceConfig()
    programmatic.add_data_stream("CO", "co.nc")
    mapping = programmatic.cece_data["streams"][0].variables[0]
    assert (mapping.file, mapping.model) == ("CO", "CO")


def test_variable_mapping_requires_model_name():
    with pytest.raises(ValueError, match="missing required key 'model'"):
        config.CeceConfig.from_dict({
            "cece_data": {
                "streams": [
                    {
                        "name": "CO",
                        "file": "co.nc",
                        "variables": [{"file": "CO_FILE"}],
                    }
                ]
            }
        })


def test_variable_mapping_defaults_file_name_to_model_name():
    parsed = config.DataVariableConfig.from_dict({"model": "CO"})

    assert parsed.file == "CO"
    assert parsed.model == "CO"


def test_interpolation_alias_is_rejected():
    with pytest.raises(ValueError, match="unknown key 'interpolation'"):
        config.CeceConfig.from_dict({
            "cece_data": {
                "streams": [
                    {
                        "name": "CO",
                        "file": "co.nc",
                        "variables": ["CO"],
                        "interpolation": "linear",
                    }
                ]
            }
        })


def test_global_attribute_values_reject_control_characters():
    with pytest.raises(ValueError, match="must not contain control characters"):
        config.CeceConfig.from_dict({
            "output": {"global_attributes": {"title": "bad\nvalue"}}
        })


def test_global_attributes_accept_scalars_and_preserve_types():
    attributes = {"id": 42, "geospatial_lat_min": -90.5, "summary": True}
    parsed = config.CeceConfig.from_dict({"output": {"global_attributes": attributes}})

    assert parsed.to_dict()["output"]["global_attributes"] == attributes


@pytest.mark.parametrize("value", [None, ["a"], {"a": "b"}, float("nan")])
def test_global_attributes_reject_non_scalar_or_non_finite_values(value):
    with pytest.raises(ValueError, match=r"global_attributes\.title must be"):
        config.CeceConfig.from_dict({"output": {"global_attributes": {"title": value}}})


def test_unknown_and_legacy_flat_vertical_keys_are_rejected():
    invalid = {
        "species": {"CO": [{"field": "CO", "operation": "add", "vdist_method": "pbl"}]},
        "driver": {"nx": 4},
    }

    with pytest.raises(ValueError) as error:
        config.CeceConfig.from_dict(invalid)

    message = str(error.value)
    assert "vdist_method" in message
    assert "driver" in message and "unknown key 'nx'" in message


def test_scheme_mappings_must_be_nested_under_options():
    with pytest.raises(ValueError, match="put 'input_mapping' under 'options'"):
        config.CeceConfig.from_dict({
            "physics_schemes": [{"name": "megan", "input_mapping": {}}]
        })


def test_temporal_cycle_references_and_lengths_are_validated(valid_config):
    invalid = valid_config
    invalid["temporal_profiles"]["traffic"] = [1.0] * 23

    with pytest.raises(ValueError, match=r"diurnal_cycle.*must have 24 factors"):
        config.CeceConfig.from_dict(invalid)

    programmatic = config.CeceConfig()
    programmatic.add_species(
        "CO",
        [config.EmissionLayer(field_name="CO", diurnal_cycle="missing")],
    )
    result = programmatic.validate()
    assert not result.is_valid
    assert "undefined cycle 'missing'" in str(result)


def _local_time_config(enabled):
    return {
        "local_time": {"enabled": enabled, "grid_file": "data/utc_grid_720r.rle"},
        "species": {
            "CO": [{"field": "CO", "operation": "add", "use_local_time": True}]
        },
    }


def test_local_time_round_trips():
    parsed = config.CeceConfig.from_dict(_local_time_config(True))

    assert parsed.local_time.enabled
    assert parsed.species["CO"][0].use_local_time
    dumped = parsed.to_dict()
    assert dumped["local_time"] == {
        "enabled": True,
        "grid_file": "data/utc_grid_720r.rle",
    }
    assert config.CeceConfig.from_dict(dumped).to_dict() == dumped


def test_local_time_defaults_are_omitted():
    dumped = config.CeceConfig.from_dict({
        "species": {"CO": [{"field": "CO", "operation": "add"}]}
    }).to_dict()

    assert "local_time" not in dumped
    assert "use_local_time" not in dumped["species"]["CO"][0]


def test_use_local_time_requires_enabled_local_time():
    with pytest.raises(ValueError, match=r"local_time\.enabled is false"):
        config.CeceConfig.from_dict(_local_time_config(False))


def test_local_time_rejects_unknown_keys():
    with pytest.raises(ValueError, match="local_time: unknown key 'grid'"):
        config.CeceConfig.from_dict({"local_time": {"grid": "x.rle"}})


def _stream_local_time_config(enabled, **stream_keys):
    return {
        "local_time": {"enabled": enabled},
        "cece_data": {
            "streams": [
                {
                    "name": "weekly",
                    "file": "weekly.nc",
                    "variables": ["FW"],
                    "cadence": "weekly",
                    "use_local_time": True,
                    **stream_keys,
                }
            ]
        },
    }


def test_stream_use_local_time_round_trips():
    parsed = config.CeceConfig.from_dict(_stream_local_time_config(True))

    dumped = parsed.to_dict()
    assert dumped["cece_data"]["streams"][0]["use_local_time"] is True
    assert config.CeceConfig.from_dict(dumped).to_dict() == dumped


def test_stream_use_local_time_requires_enabled_local_time():
    with pytest.raises(ValueError, match=r"streams\[0\].*local_time\.enabled is false"):
        config.CeceConfig.from_dict(_stream_local_time_config(False))


@pytest.mark.parametrize(
    ("stream_keys", "message"),
    [
        ({"cadence": "hourly"}, "only supported with cadence: weekly"),
        ({"tintalgo": "linear"}, "requires tintalgo: nearest"),
    ],
)
def test_stream_use_local_time_rejects_unsupported_options(stream_keys, message):
    with pytest.raises(ValueError, match=message):
        config.CeceConfig.from_dict(_stream_local_time_config(True, **stream_keys))


def test_stream_enum_types_fail_as_configuration_errors():
    invalid = {
        "cece_data": {
            "streams": [
                {"name": "CO", "file": "co.nc", "variables": ["CO"], "cadence": []}
            ]
        }
    }

    with pytest.raises(
        ValueError, match=r"cece_data.streams\[0\].*cadence must be a non-empty string"
    ):
        config.CeceConfig.from_dict(invalid)


def test_mapalgo_is_normalized_to_lowercase():
    parsed = config.CeceConfig.from_dict({
        "cece_data": {
            "streams": [
                {
                    "name": "CO",
                    "file": "co.nc",
                    "variables": ["CO"],
                    "mapalgo": "BILINEAR",
                }
            ]
        }
    })

    assert parsed.cece_data["streams"][0].mapalgo == "bilinear"


def _nuopc_config():
    return {
        "species": {"oc": [{"field": "OC_ANTHRO", "operation": "add"}]},
        "meteorology": {"temperature": "air_temperature"},
        "nuopc": {
            "export_fields": {
                "oc": {
                    "standard_name": "agent_count_emission_flux_of_particulate_organic_matter",
                    "units": "kg m-2 s-1",
                }
            },
            "import_fields": {
                "temperature": {"standard_name": "air_temperature", "units": "K"}
            },
        },
    }


def test_nuopc_round_trips():
    parsed = config.CeceConfig.from_dict(_nuopc_config())

    assert parsed.nuopc.export_fields["oc"].standard_name == (
        "agent_count_emission_flux_of_particulate_organic_matter"
    )
    assert parsed.nuopc.import_fields["temperature"].name == ""
    dumped = parsed.to_dict()
    assert dumped["nuopc"] == _nuopc_config()["nuopc"]
    assert config.CeceConfig.from_dict(dumped).to_dict() == dumped


def test_nuopc_absent_or_empty_advertises_nothing():
    for extra in ({}, {"nuopc": {}}):
        base = _nuopc_config()
        base.pop("nuopc", None)
        base.update(extra)
        dumped = config.CeceConfig.from_dict(base).to_dict()

        assert "nuopc" not in dumped


def test_nuopc_entries_sort_alphabetically():
    parsed = config.CeceConfig.from_dict({
        "species": {
            "nox": [{"field": "NOX", "operation": "add"}],
            "oc": [{"field": "OC", "operation": "add"}],
        },
        "nuopc": {
            "export_fields": {
                "nox": {"standard_name": "nox_flux"},
                "oc": {"standard_name": "oc_flux"},
            }
        },
    })

    assert list(parsed.nuopc.export_fields) == ["nox", "oc"]


def test_nuopc_rejects_unknown_section_key():
    with pytest.raises(ValueError, match=r"nuopc: unknown key 'bogus'"):
        config.CeceConfig.from_dict({"nuopc": {"bogus": {}}})


def test_nuopc_export_key_must_be_configured_species():
    with pytest.raises(
        ValueError,
        match=r"nuopc\.export_fields: 'dust' is not a configured emission species",
    ):
        config.CeceConfig.from_dict({
            "species": {"oc": [{"field": "OC", "operation": "add"}]},
            "nuopc": {"export_fields": {"dust": {"standard_name": "x"}}},
        })


def test_nuopc_import_key_must_be_configured_input():
    with pytest.raises(
        ValueError,
        match=r"nuopc\.import_fields: 'pressure' is not a configured meteorology/scale-factor/mask input",
    ):
        config.CeceConfig.from_dict({
            "meteorology": {"temperature": "T"},
            "nuopc": {"import_fields": {"pressure": {"standard_name": "x"}}},
        })


def test_nuopc_requires_non_empty_standard_name():
    with pytest.raises(ValueError, match="standard_name must be a non-empty string"):
        config.CeceConfig.from_dict({
            "species": {"oc": [{"field": "OC", "operation": "add"}]},
            "nuopc": {"export_fields": {"oc": {"units": "kg"}}},
        })


def test_nuopc_rejects_slash_in_names():
    with pytest.raises(ValueError, match="must not contain '/'"):
        config.CeceConfig.from_dict({
            "species": {"oc": [{"field": "OC", "operation": "add"}]},
            "nuopc": {"export_fields": {"oc": {"standard_name": "a/b"}}},
        })


def test_nuopc_rejects_unknown_attribute():
    with pytest.raises(ValueError, match="unknown attribute 'rank'"):
        config.CeceConfig.from_dict({
            "species": {"oc": [{"field": "OC", "operation": "add"}]},
            "nuopc": {"export_fields": {"oc": {"standard_name": "x", "rank": 2}}},
        })


def _live_diagnostics(**diagnostics):
    return {
        "driver": {"timestep_seconds": 3600},
        "diagnostics": diagnostics,
        "output": {"enabled": True, "include_diagnostics": True},
    }


def test_diagnostics_interval_must_be_multiple_of_timestep():
    with pytest.raises(
        ValueError,
        match=r"diagnostics\.output_interval_seconds \(5400\) must be a multiple "
        r"of driver\.timestep_seconds \(3600\)",
    ):
        config.CeceConfig.from_dict(_live_diagnostics(output_interval_seconds=5400))


def test_diagnostics_valid_interval_is_accepted():
    parsed = config.CeceConfig.from_dict(
        _live_diagnostics(output_interval_seconds=10800)
    )
    assert parsed.validate().is_valid


def test_diagnostics_rejects_reserved_coordinate_name():
    with pytest.raises(
        ValueError,
        match=r"diagnostics:variables entry 'lat' collides with a reserved "
        r"coordinate variable name",
    ):
        config.CeceConfig.from_dict(
            _live_diagnostics(output_interval_seconds=3600, variables=["lat"])
        )


def test_diagnostics_rejects_declared_species_name():
    with pytest.raises(
        ValueError,
        match=r"diagnostics:variables entry 'NOx' collides with a declared "
        r"species name",
    ):
        config.CeceConfig.from_dict({
            "species": {"NOx": [{"field": "NOx", "operation": "add"}]},
            **_live_diagnostics(output_interval_seconds=3600, variables=["NOx"]),
        })


def test_diagnostics_collision_rules_are_dormant_without_opt_in():
    # Same colliding content, but include_diagnostics is off: the block stays
    # inert so existing configs keep loading unchanged.
    parsed = config.CeceConfig.from_dict({
        "species": {"NOx": [{"field": "NOx", "operation": "add"}]},
        "driver": {"timestep_seconds": 3600},
        "diagnostics": {"output_interval_seconds": 5400, "variables": ["NOx", "lat"]},
        "output": {"enabled": True, "include_diagnostics": False},
    })
    result = parsed.validate()
    assert result.is_valid
    assert not result.errors


def test_dormant_species_selection_warns_without_failing():
    # A pre-migration config that still lists species names in
    # diagnostics:variables is only advisory while the channel is off.
    parsed = config.CeceConfig.from_dict({
        "species": {"NOx": [{"field": "NOx", "operation": "add"}]},
        "driver": {"timestep_seconds": 3600},
        "diagnostics": {"output_interval_seconds": 3600, "variables": ["NOx"]},
        "output": {"enabled": True, "include_diagnostics": False},
    })
    result = parsed.validate()
    assert result.is_valid
    assert any("NOx" in warning and "species" in warning for warning in result.warnings)

    # Enabling the channel turns the same entry into an error.
    enabled = parsed.to_dict()
    enabled["output"]["include_diagnostics"] = True
    with pytest.raises(ValueError, match="collides with a declared species name"):
        config.CeceConfig.from_dict(enabled)


@pytest.mark.parametrize(
    "policy", [member.value for member in config.GeometryReconstruction]
)
def test_geometry_reconstruction_policies_are_shared(valid_config, policy):
    valid_config["driver"]["geometry_reconstruction"] = policy
    valid_config["cece_data"]["streams"][0]["geometry_reconstruction"] = policy
    result = config.CeceConfig.from_dict(valid_config)
    assert result.driver.geometry_reconstruction == policy
    assert (
        result.to_dict()["cece_data"]["streams"][0].get(
            "geometry_reconstruction", "none"
        )
        == policy
    )


@pytest.mark.parametrize("location", ["driver", "stream"])
def test_invalid_geometry_reconstruction_is_rejected(valid_config, location):
    node = (
        valid_config["driver"]
        if location == "driver"
        else valid_config["cece_data"]["streams"][0]
    )
    node["geometry_reconstruction"] = "invalid"
    with pytest.raises(ValueError, match="geometry_reconstruction"):
        config.CeceConfig.from_dict(valid_config)


@pytest.mark.parametrize("mapalgo", [None, "passthrough", "PASSTHROUGH"])
def test_point_stream_valid(mapalgo):
    source = {
        "name": "volcano",
        "file": "volc.nc",
        "kind": "point",
        "format": "volcano_rc",
    }
    if mapalgo is not None:
        source["mapalgo"] = mapalgo
    parsed = config.CeceConfig.from_dict({"cece_data": {"streams": [source]}})
    stream = parsed.cece_data["streams"][0]
    assert stream.kind == "point"
    assert stream.format == "volcano_rc"
    assert stream.mapalgo == "passthrough"
    dumped = parsed.to_dict()
    assert dumped["cece_data"]["streams"][0]["mapalgo"] == "passthrough"
    assert config.CeceConfig.from_dict(dumped).to_dict() == dumped
    assert config.CeceConfig.from_yaml(parsed.to_yaml()).to_dict() == dumped


def test_point_stream_programmatic_default_and_serialization():
    stream = config.DataStreamConfig(
        name="point",
        file_paths=["point.nc"],
        variables=[config.DataVariableConfig(file="point", model="point")],
        kind="point",
        format="point_nc",
    )
    stream.validate()
    assert stream.mapalgo == "passthrough"
    assert stream.to_dict()["mapalgo"] == "passthrough"
    assert "meshfile" not in stream.to_dict()

    cfg = config.CeceConfig()
    cfg.add_data_stream("point", "point.nc", kind="point", format="point_nc")
    assert cfg.to_dict()["cece_data"]["streams"][0]["mapalgo"] == "passthrough"
    cfg.add_data_stream(
        "point2", "point.nc", kind="point", format="point_nc", mapalgo="passthrough"
    )
    assert cfg.cece_data["streams"][1].mapalgo == "passthrough"

    stream.mapalgo = "consd"
    with pytest.raises(
        ValueError, match="mapalgo must be passthrough on point streams"
    ):
        stream.to_dict()


def test_stream_rejects_invalid_kind():
    stream = config.DataStreamConfig(
        name="stream",
        file_paths=["stream.nc"],
        variables=[config.DataVariableConfig(file="field", model="field")],
        kind="raster",
    )

    with pytest.raises(ValueError, match="Invalid kind: raster"):
        stream.validate()


def test_point_stream_rejects_invalid_format():
    with pytest.raises(ValueError, match="Invalid format for point stream: bad_format"):
        config.CeceConfig.from_dict({
            "cece_data": {
                "streams": [
                    {
                        "name": "volcano",
                        "file": "volc.nc",
                        "kind": "point",
                        "format": "bad_format",
                    }
                ]
            }
        })


def test_point_stream_rejects_mapalgo_meshfile_use_local_time():
    base_stream = {
        "name": "volcano",
        "file": "volc.nc",
        "kind": "point",
        "format": "point_nc",
    }

    with pytest.raises(
        ValueError, match="mapalgo must be passthrough on point streams"
    ):
        config.CeceConfig.from_dict({
            "cece_data": {"streams": [{**base_stream, "mapalgo": "consd"}]}
        })

    with pytest.raises(ValueError, match="meshfile is not permitted on point streams"):
        config.CeceConfig.from_dict({
            "cece_data": {"streams": [{**base_stream, "meshfile": "mesh.nc"}]}
        })

    with pytest.raises(
        ValueError, match="use_local_time is not supported on point streams"
    ):
        config.CeceConfig.from_dict({
            "cece_data": {"streams": [{**base_stream, "use_local_time": True}]}
        })


def test_point_stream_accepts_empty_meshfile():
    source = {
        "name": "point",
        "file": "point.nc",
        "kind": "point",
        "format": "point_nc",
        "meshfile": "",
    }
    stream = config.DataStreamConfig.from_dict(source)
    assert "meshfile" not in stream.to_dict()
    cfg = config.CeceConfig()
    cfg.add_data_stream(
        "point", "point.nc", kind="point", format="point_nc", meshfile=""
    )
    assert "meshfile" not in cfg.to_dict()["cece_data"]["streams"][0]


def test_point_stream_rejects_null_meshfile():
    with pytest.raises(ValueError, match="meshfile"):
        config.DataStreamConfig.from_dict({
            "name": "point",
            "file": "point.nc",
            "kind": "point",
            "format": "point_nc",
            "meshfile": None,
        })


def test_direct_point_stream_rejects_meshfile():
    stream = config.DataStreamConfig(
        name="point",
        file_paths=["point.nc"],
        variables=[config.DataVariableConfig(file="point", model="point")],
        kind="point",
        format="point_nc",
        meshfile="mesh.nc",
    )
    with pytest.raises(ValueError, match="meshfile is not permitted on point streams"):
        stream.validate()
    with pytest.raises(ValueError, match="meshfile is not permitted on point streams"):
        stream.to_dict()


def test_grid_stream_rejects_format():
    with pytest.raises(ValueError, match="format is not permitted on grid streams"):
        config.CeceConfig.from_dict({
            "cece_data": {
                "streams": [
                    {
                        "name": "grid_stream",
                        "file": "grid.nc",
                        "kind": "grid",
                        "format": "point_nc",
                    }
                ]
            }
        })


def test_add_data_stream_point_rejects_explicit_mapalgo():
    cfg = config.CeceConfig()
    with pytest.raises(
        ValueError, match="mapalgo must be passthrough on point streams"
    ):
        cfg.add_data_stream(
            "v", "v.nc", kind="point", format="point_nc", mapalgo="bilinear"
        )


@pytest.mark.parametrize("mapalgo", ["", "consd", 123])
def test_point_stream_rejects_invalid_mapalgo(mapalgo):
    with pytest.raises(ValueError, match="mapalgo"):
        config.DataStreamConfig.from_dict({
            "name": "point",
            "file": "point.nc",
            "kind": "point",
            "format": "point_nc",
            "mapalgo": mapalgo,
        })
