#include <sys/stat.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>

#include "cece/cece_config.hpp"
#include "cece/cece_geometry_config.hpp"
#include "cece/cece_string_utils.hpp"
#include "conf/config.hpp"

namespace fs = std::filesystem;

namespace cece {

namespace io {
ReconstructionModel parse_reconstruction_model(const std::string& name) {
    const std::string value = cece::to_lower(name);
    if (value.empty() || value == "none") return ReconstructionModel::None;
    if (value == "rectilinear_midpoint") return ReconstructionModel::RectilinearMidpoint;
    if (value == "gaussian_latlon") return ReconstructionModel::GaussianLatLon;
    if (value == "curvilinear_approximate") return ReconstructionModel::CurvilinearApproximate;
    throw std::invalid_argument("unsupported geometry reconstruction policy '" + name + "'");
}

std::optional<RegridMethodSettings> parse_regrid_method(const std::string& method_name) {
    const std::string name = cece::to_lower(method_name);
    RegridMethodSettings result;
    if (name == "nearest" || name == "near" || name == "nn") {
        result.method = RegridMethod::Nearest;
        result.canonical_name = "nearest";
    } else if (name == "bilinear" || name == "bilin" || name == "bi") {
        result.method = RegridMethod::Bilinear;
        result.canonical_name = "bilinear";
    } else if (name == "cubic" || name == "bicubic" || name == "cu") {
        result.method = RegridMethod::Bicubic;
        result.canonical_name = "bicubic";
    } else if (name == "conss" || name == "conservative2nd" || name == "cons2nd") {
        result.method = RegridMethod::Conservative2;
        result.canonical_name = "conservative2nd";
    } else if (name == "consd" || name == "conservative" || name == "cons" || name == "conservative1st") {
        result.method = RegridMethod::Conservative1;
        result.canonical_name = "conservative1st";
    } else if (name == "passthrough") {
        result.method = RegridMethod::Passthrough;
        result.canonical_name = "passthrough";
    } else {
        return std::nullopt;
    }
    return result;
}

}  // namespace io

static inline std::string string_or(const conf::Value& node, const std::string& key, const std::string& fallback = std::string{}) {
    return node[key].string_or(fallback);
}

CeceConfig ParseConfigFromValue(const conf::Value root) {
    CeceConfig config;
    conf::Value species = root["species"];
    if (species && species.kind() == conf::Node_Kind::Map) {
        for (const auto& species_name : species.keys()) {
            conf::Value entries = species[species_name];
            std::vector<EmissionLayer> layers;
            for (std::size_t i = 0; i < entries.size(); ++i) {
                conf::Value node = entries[i];
                EmissionLayer layer;
                layer.operation = node["operation"].as_string();
                layer.field_name = node["field"].as_string();
                conf::Value masks = node["mask"];
                if (masks)
                    layer.masks = masks.kind() == conf::Node_Kind::Sequence ? masks.as_string_list() : std::vector<std::string>{masks.as_string()};
                layer.scale = node["scale"].double_or(layer.scale);
                layer.hierarchy = node["hierarchy"].int_or(layer.hierarchy);
                layer.category = string_or(node, "category", layer.category);
                if (node["scale_fields"]) layer.scale_fields = node["scale_fields"].as_string_list();
                layer.diurnal_cycle = string_or(node, "diurnal_cycle");
                layer.weekly_cycle = string_or(node, "weekly_cycle");
                layer.seasonal_cycle = string_or(node, "seasonal_cycle");
                layer.use_local_time = node["use_local_time"].bool_or(layer.use_local_time);
                conf::Value vdist = node["vdist"];
                if (vdist && vdist.is_defined()) {
                    std::string method = string_or(vdist, "method");
                    if (method == "single" || method.empty())
                        layer.vdist_method = VerticalDistributionMethod::SINGLE;
                    else if (method == "range")
                        layer.vdist_method = VerticalDistributionMethod::RANGE;
                    else if (method == "pressure")
                        layer.vdist_method = VerticalDistributionMethod::PRESSURE;
                    else if (method == "height")
                        layer.vdist_method = VerticalDistributionMethod::HEIGHT;
                    else if (method == "pbl")
                        layer.vdist_method = VerticalDistributionMethod::PBL;
                    else
                        throw std::invalid_argument("Unknown vertical distribution method '" + method + "' in species '" + species_name + "'");
                    layer.vdist_layer_start = vdist["layer_start"].int_or(layer.vdist_layer_start);
                    layer.vdist_layer_end = vdist["layer_end"].int_or(layer.vdist_layer_end);
                    layer.vdist_p_start = vdist["p_start"].double_or(layer.vdist_p_start);
                    layer.vdist_p_end = vdist["p_end"].double_or(layer.vdist_p_end);
                    layer.vdist_h_start = vdist["h_start"].double_or(layer.vdist_h_start);
                    layer.vdist_h_end = vdist["h_end"].double_or(layer.vdist_h_end);
                }
                layers.push_back(std::move(layer));
            }
            config.species_layers[species_name] = std::move(layers);
        }
    }

    auto read_string_map = [](const conf::Value& node, auto& output) {
        if (!node || node.kind() != conf::Node_Kind::Map) return;
        for (const auto& key : node.keys()) output[key] = node[key].as_string();
    };
    read_string_map(root["meteorology"], config.met_mapping);
    read_string_map(root["scale_factors"], config.scale_factor_mapping);
    read_string_map(root["masks"], config.mask_mapping);
    conf::Value registry = root["met_registry"];
    if (registry && registry.kind() == conf::Node_Kind::Map)
        for (const auto& key : registry.keys()) {
            conf::Value value = registry[key];
            config.met_registry[key] =
                value.kind() == conf::Node_Kind::Sequence ? value.as_string_list() : std::vector<std::string>{value.as_string()};
        }
    auto read_cycles = [](const conf::Value& node, auto& output) {
        if (!node || node.kind() != conf::Node_Kind::Map) return;
        for (const auto& key : node.keys()) output[key].factors = node[key].as_double_list();
    };
    read_cycles(root["temporal_cycles"], config.temporal_cycles);
    read_cycles(root["temporal_profiles"], config.temporal_profiles);

    conf::Value local_time = root["local_time"];
    if (local_time && local_time.kind() == conf::Node_Kind::Map) {
        config.local_time.enabled = local_time["enabled"].bool_or(config.local_time.enabled);
        config.local_time.grid_file = string_or(local_time, "grid_file", config.local_time.grid_file);
    }

    // A layer that explicitly opts into local-time scaling while the feature is
    // disabled would silently fall back to UTC scaling; reject it instead.
    if (!config.local_time.enabled) {
        for (const auto& [species_name, layers] : config.species_layers) {
            for (const auto& layer : layers) {
                if (layer.use_local_time) {
                    throw std::invalid_argument("Species '" + species_name + "' layer '" + layer.field_name +
                                                "' sets use_local_time but local_time.enabled is false. Enable the local_time section or remove "
                                                "use_local_time from the layer.");
                }
            }
        }
    }

    conf::Value schemes = root["physics_schemes"];
    for (std::size_t i = 0; schemes && i < schemes.size(); ++i) {
        conf::Value node = schemes[i];
        PhysicsSchemeConfig scheme;
        scheme.name = node["name"].as_string();
        scheme.language = string_or(node, "language", "cpp");
        scheme.language_type = StringToSchemeLanguage(scheme.language);
        if (node["options"]) scheme.options = node["options"];
        scheme.refresh_interval_seconds = node["refresh_interval_seconds"].int_or(0);
        config.physics_schemes.push_back(std::move(scheme));
    }

    conf::Value diagnostics = root["diagnostics"];
    if (diagnostics) {
        if (diagnostics.kind() == conf::Node_Kind::Sequence) {
            config.diagnostics.variables = diagnostics.as_string_list();
        } else {
            // Primary key plus the deprecated alias; when both are present
            // output_interval_seconds wins.
            const bool has_seconds_key = diagnostics["output_interval_seconds"].is_defined();
            if (has_seconds_key) {
                config.diagnostics.output_interval_seconds = diagnostics["output_interval_seconds"].as_int();
            } else {
                config.diagnostics.output_interval_seconds = diagnostics["output_interval"].int_or(0);
            }
            config.diagnostics.grid_type = string_or(diagnostics, "grid_type", config.diagnostics.grid_type);
            config.diagnostics.grid_file = string_or(diagnostics, "grid_file");
            config.diagnostics.nx = diagnostics["nx"].int_or(0);
            config.diagnostics.ny = diagnostics["ny"].int_or(0);
            if (diagnostics["variables"]) config.diagnostics.variables = diagnostics["variables"].as_string_list();
        }
    }

    conf::Value vertical = root["vertical_grid"];
    if (vertical && vertical.is_defined()) {
        std::string type = string_or(vertical, "type");
        if (type == "fv3")
            config.vertical_config.type = VerticalCoordType::FV3;
        else if (type == "mpas")
            config.vertical_config.type = VerticalCoordType::MPAS;
        else if (type == "wrf")
            config.vertical_config.type = VerticalCoordType::WRF;
        else if (type == "none" || type.empty())
            config.vertical_config.type = VerticalCoordType::NONE;
        else
            throw std::invalid_argument("Unknown vertical_grid type: '" + type + "'. Supported types: 'fv3', 'mpas', 'wrf', 'none'");
        config.vertical_config.ak_field = string_or(vertical, "ak_field", config.vertical_config.ak_field);
        config.vertical_config.bk_field = string_or(vertical, "bk_field", config.vertical_config.bk_field);
        config.vertical_config.p_surf_field = string_or(vertical, "p_surf_field", config.vertical_config.p_surf_field);
        config.vertical_config.z_field = string_or(vertical, "z_field", config.vertical_config.z_field);
        config.vertical_config.pbl_field = string_or(vertical, "pbl_field", config.vertical_config.pbl_field);
    }

    conf::Value data = root["cece_data"];
    if (data) {
        config.cece_data.debug_level = data["debug_level"].int_or(0);
        conf::Value streams = data["streams"];
        for (std::size_t i = 0; i < streams.size(); ++i) {
            conf::Value node = streams[i];
            CeceDataStreamConfig stream;
            stream.name = string_or(node, "name");
            if (string_or(node, "source") == EARTHACCESS_SOURCE) {
                if (node["use_local_time"].bool_or(false)) {
                    throw std::invalid_argument("cece_data.streams[" + std::to_string(i) +
                                                "]: use_local_time is not supported for earthaccess streams.");
                }
                stream.source = EARTHACCESS_SOURCE;
                config.cece_data.streams.push_back(std::move(stream));
                continue;
            }
            conf::Value files = node["file"];
            if (files) {
                if (files.kind() == conf::Node_Kind::Sequence) {
                    std::vector<std::string> tmp_paths = files.as_string_list();
                    stream.file_paths.assign(tmp_paths.begin(), tmp_paths.end());
                } else {
                    stream.file_paths.assign(1, fs::path(files.as_string()));
                }
            }
            conf::Value variables = node["variables"];
            if (!variables || variables.kind() == conf::Node_Kind::Null || (variables.kind() == conf::Node_Kind::Sequence && variables.size() == 0)) {
                if (stream.name.empty()) {
                    throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "] requires a name for automatic variable mapping");
                }
                stream.variables.push_back({stream.name, stream.name});
            } else if (variables.kind() != conf::Node_Kind::Sequence) {
                throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "].variables must be a list");
            }
            if (node["interpolation"]) {
                throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "]: unknown key 'interpolation'; use 'tintalgo'");
            }
            for (std::size_t j = 0; variables && j < variables.size(); ++j) {
                conf::Value value = variables[j];
                CeceDataVariableConfig variable;
                if (value.kind() == conf::Node_Kind::Scalar) {
                    variable.name_in_file = variable.name_in_model = value.as_string();
                } else if (value.kind() == conf::Node_Kind::Map) {
                    variable.name_in_model = string_or(value, "model");
                    if (variable.name_in_model.empty()) {
                        throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "].variables[" + std::to_string(j) +
                                                    "] requires a non-empty 'model'");
                    }
                    variable.name_in_file = string_or(value, "file", variable.name_in_model);
                    variable.field_levels = value["levels"].int_or(-1);
                } else {
                    throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "].variables[" + std::to_string(j) +
                                                "] must be a string or mapping");
                }
                if (variable.name_in_file.empty() || variable.name_in_model.empty()) {
                    throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "].variables[" + std::to_string(j) +
                                                "] requires non-empty file and model names");
                }
                stream.variables.push_back(std::move(variable));
            }
            stream.taxmode = string_or(node, "taxmode", stream.taxmode);
            stream.tintalgo = string_or(node, "tintalgo", stream.tintalgo);

            stream.kind = to_lower(string_or(node, "kind", "grid"));
            if (stream.kind != "grid" && stream.kind != "point") {
                throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "]: invalid kind '" + stream.kind +
                                            "'. Must be 'grid' or 'point'.");
            }

            stream.format = to_lower(string_or(node, "format"));
            if (stream.kind == "point") {
                if (stream.format != "point_nc" && stream.format != "volcano_rc") {
                    throw std::invalid_argument("cece_data.streams[" + std::to_string(i) +
                                                "]: point stream requires format 'point_nc' or 'volcano_rc'.");
                }
                if (node["mapalgo"] && to_lower(node["mapalgo"].as_string()) != "passthrough") {
                    throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "]: mapalgo must be passthrough on point streams.");
                }
                if (node["meshfile"] && (node["meshfile"].kind() != conf::Node_Kind::Scalar || !node["meshfile"].as_string().empty())) {
                    throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "]: meshfile must be empty on point streams.");
                }
                if (node["use_local_time"].bool_or(false)) {
                    throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "]: use_local_time is not supported on point streams.");
                }
                stream.mapalgo = "passthrough";
            } else {
                if (!stream.format.empty()) {
                    throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "]: format is not permitted on grid streams.");
                }
                stream.mapalgo = to_lower(string_or(node, "mapalgo", stream.mapalgo));
            }

            stream.dtlimit = node["dtlimit"].int_or(stream.dtlimit);
            stream.yearFirst = node["yearFirst"].int_or(stream.yearFirst);
            stream.yearLast = node["yearLast"].int_or(stream.yearLast);
            stream.yearAlign = node["yearAlign"].int_or(stream.yearAlign);
            stream.offset = node["offset"].int_or(stream.offset);
            stream.meshfile = string_or(node, "meshfile");
            const std::string input_gridspec = string_or(node, "input_gridspec_file");
            const std::string gridspec_alias = string_or(node, "gridspec_file");
            if (!input_gridspec.empty() && !gridspec_alias.empty() && input_gridspec != gridspec_alias)
                throw std::invalid_argument("cece_data.streams[" + std::to_string(i) +
                                            "]: input_gridspec_file and gridspec_file specify different paths");
            stream.input_gridspec_file = input_gridspec.empty() ? gridspec_alias : input_gridspec;
            stream.geometry_reconstruction = to_lower(string_or(node, "geometry_reconstruction", stream.geometry_reconstruction));
            try {
                if (stream.geometry_reconstruction.empty()) throw std::invalid_argument("empty policy");
                (void)io::parse_reconstruction_model(stream.geometry_reconstruction);
            } catch (const std::invalid_argument&) {
                throw std::invalid_argument("cece_data.streams[" + std::to_string(i) + "]: unsupported geometry_reconstruction '" +
                                            stream.geometry_reconstruction + "'");
            }
            stream.lev_dimname = string_or(node, "lev_dimname", stream.lev_dimname);
            stream.time_var = string_or(node, "time_var", stream.time_var);
            stream.lon_var = string_or(node, "lon_var", stream.lon_var);
            stream.lat_var = string_or(node, "lat_var", stream.lat_var);
            stream.longitude_variable = string_or(node, "longitude_variable");
            stream.latitude_variable = string_or(node, "latitude_variable");
            stream.refresh_interval_seconds = node["refresh_interval_seconds"].int_or(0);
            stream.use_local_time = node["use_local_time"].bool_or(false);
            if (stream.use_local_time) {
                const std::string where = "cece_data.streams[" + std::to_string(i) + "] ('" + stream.name + "')";
                if (!config.local_time.enabled) {
                    throw std::invalid_argument(where +
                                                " sets use_local_time but local_time.enabled is false. Enable the local_time section or "
                                                "remove use_local_time from the stream.");
                }
                if (to_lower(string_or(node, "cadence")) != "weekly") {
                    throw std::invalid_argument(where + ": use_local_time is only supported with cadence: weekly.");
                }
                if (to_lower(stream.tintalgo) != "nearest") {
                    throw std::invalid_argument(where + ": use_local_time requires tintalgo: nearest.");
                }
            }
            stream.cadence = string_or(node, "cadence");
            stream.time_label = string_or(node, "time_label");
            stream.time_units = string_or(node, "time_units");
            stream.calendar = string_or(node, "calendar", "gregorian");
            stream.data_model = to_lower(string_or(node, "data_model", "auto"));
            config.cece_data.streams.push_back(std::move(stream));
        }
    }

    conf::Value output = root["output"];
    if (output) {
        config.output_config.enabled = output["enabled"] ? output["enabled"].as_bool() : true;
        // Master opt-in for writing scheme diagnostics into the output file.
        // Default false keeps emissions-only output byte-identical.
        config.output_config.include_diagnostics = output["include_diagnostics"].bool_or(false);
        config.output_config.directory = string_or(output, "directory", config.output_config.directory);
        config.output_config.filename_pattern = string_or(output, "filename_pattern", config.output_config.filename_pattern);
        config.output_config.frequency_steps = output["frequency_steps"].int_or(config.output_config.frequency_steps);
        conf::Value global_attributes = output["global_attributes"];
        if (global_attributes && global_attributes.kind() != conf::Node_Kind::Map) {
            throw std::invalid_argument("output.global_attributes must be a mapping");
        }
        if (global_attributes) {
            for (const auto& key : global_attributes.keys()) {
                if (global_attributes[key].kind() != conf::Node_Kind::Scalar) {
                    throw std::invalid_argument("output.global_attributes." + key + " must be a string, number, or boolean");
                }
                const std::string value = global_attributes[key].as_string();
                const auto has_control = [](const std::string& text) {
                    return std::any_of(text.begin(), text.end(), [](unsigned char character) { return character < 0x20 || character == 0x7f; });
                };
                if (key.find_first_not_of(" \t\r\n") == std::string::npos || has_control(key) || has_control(value)) {
                    throw std::invalid_argument(
                        "output.global_attributes keys must be non-empty and keys/values must not contain control characters");
                }
                config.output_config.global_attributes[key] = value;
            }
        }
        conf::Value fields = output["fields"];
        for (std::size_t i = 0; i < fields.size(); ++i) {
            conf::Value value = fields[i];
            CeceOutputField field;
            field.name = value.kind() == conf::Node_Kind::Scalar ? value.as_string() : value["name"].as_string();
            conf::Value attributes = value["attributes"];
            if (attributes.kind() == conf::Node_Kind::Map)
                for (const auto& key : attributes.keys()) field.attributes[key] = attributes[key].as_string();
            config.output_config.fields.push_back(std::move(field));
        }
        if (output["amio_worker_threads"]) {
            int threads = output["amio_worker_threads"].as_int();
            if (threads < 1) {
                throw std::invalid_argument("output.amio_worker_threads must be >= 1; got " + std::to_string(threads) + ".");
            }
            config.output_config.amio_worker_threads = threads;
        }
        if (output["amio_staging_buffer_count"]) {
            int count = output["amio_staging_buffer_count"].as_int();
            if (count < 1 || count > 4096) {
                throw std::invalid_argument("output.amio_staging_buffer_count must be in [1, 4096]; got " + std::to_string(count) + ".");
            }
            config.output_config.amio_staging_buffer_count = count;
        }
        if (output["amio_staging_buffer_capacity_bytes"]) {
            int capacity = output["amio_staging_buffer_capacity_bytes"].as_int();
            if (capacity < 1 || capacity > 1073741824) {
                throw std::invalid_argument("output.amio_staging_buffer_capacity_bytes must be in [1, 1073741824]; got " + std::to_string(capacity) +
                                            ".");
            }
            config.output_config.amio_staging_buffer_capacity_bytes = capacity;
        }
        if (output["amio_staging_timeout_ms"]) {
            int timeout = output["amio_staging_timeout_ms"].as_int();
            if (timeout < 1 || timeout > 60000) {
                throw std::invalid_argument("output.amio_staging_timeout_ms must be in [1, 60000]; got " + std::to_string(timeout) + ".");
            }
            config.output_config.amio_staging_timeout_ms = timeout;
        }
    }

    conf::Value driver = root["driver"];
    if (driver) {
        config.driver_config.start_time = string_or(driver, "start_time", config.driver_config.start_time);
        config.driver_config.end_time = string_or(driver, "end_time", config.driver_config.end_time);
        if (driver["timestep_seconds"]) {
            int timestep = driver["timestep_seconds"].as_int();
            if (timestep < 1) {
                throw std::invalid_argument("driver.timestep_seconds must be >= 1; got " + std::to_string(timestep) + ".");
            }
            config.driver_config.timestep_seconds = timestep;
        }
        config.driver_config.gridspec_file = string_or(driver, "gridspec_file");
        config.driver_config.longitude_variable = string_or(driver, "longitude_variable");
        config.driver_config.latitude_variable = string_or(driver, "latitude_variable");
        config.driver_config.geometry_reconstruction = to_lower(string_or(driver, "geometry_reconstruction", "none"));
        try {
            if (config.driver_config.geometry_reconstruction.empty()) throw std::invalid_argument("empty policy");
            (void)io::parse_reconstruction_model(config.driver_config.geometry_reconstruction);
        } catch (const std::invalid_argument&) {
            throw std::invalid_argument("driver.geometry_reconstruction has unsupported value '" + config.driver_config.geometry_reconstruction +
                                        "'");
        }
        conf::Value grid = driver["grid"];
        config.driver_config.grid.nx = grid["nx"].int_or(config.driver_config.grid.nx);
        config.driver_config.grid.ny = grid["ny"].int_or(config.driver_config.grid.ny);
        config.driver_config.grid.nz = grid["nz"].int_or(config.driver_config.grid.nz);
        config.driver_config.grid.lon_min = grid["lon_min"].double_or(config.driver_config.grid.lon_min);
        config.driver_config.grid.lon_max = grid["lon_max"].double_or(config.driver_config.grid.lon_max);
        config.driver_config.grid.lat_min = grid["lat_min"].double_or(config.driver_config.grid.lat_min);
        config.driver_config.grid.lat_max = grid["lat_max"].double_or(config.driver_config.grid.lat_max);
        config.driver_config.stacking_refresh_interval_seconds = driver["stacking_refresh_interval_seconds"].int_or(0);
        if (driver["amio_worker_threads"]) {
            int threads = driver["amio_worker_threads"].as_int();
            if (threads < 1) {
                throw std::invalid_argument("driver.amio_worker_threads must be >= 1; got " + std::to_string(threads) + ".");
            }
            config.driver_config.amio_worker_threads = threads;
        }
        if (driver["amio_staging_buffer_count"]) {
            int count = driver["amio_staging_buffer_count"].as_int();
            if (count < 1) {
                throw std::invalid_argument("driver.amio_staging_buffer_count must be >= 1; got " + std::to_string(count) + ".");
            }
            config.driver_config.amio_staging_buffer_count = count;
        }
        if (driver["amio_staging_buffer_capacity_bytes"]) {
            int cap = driver["amio_staging_buffer_capacity_bytes"].as_int();
            if (cap < 1) {
                throw std::invalid_argument("driver.amio_staging_buffer_capacity_bytes must be >= 1; got " + std::to_string(cap) + ".");
            }
            config.driver_config.amio_staging_buffer_capacity_bytes = cap;
        }
        if (driver["amio_prefetch_depth"]) {
            int depth = driver["amio_prefetch_depth"].as_int();
            if (depth < 1) {
                throw std::invalid_argument("driver.amio_prefetch_depth must be >= 1; got " + std::to_string(depth) + ".");
            }
            config.driver_config.amio_prefetch_depth = depth;
        }
        if (driver["earthaccess_helper"]) {
            fs::path helper_path = string_or(driver, "earthaccess_helper");
            if (!fs::exists(helper_path)) {
                throw std::runtime_error("Earthaccess standalone ingest helper script not found");
            }
            config.driver_config.earthaccess_helper = helper_path;
        }
        config.driver_config.log_file = string_or(driver, "log_file");
        std::string log_level = cece::to_lower(string_or(driver, "log_level", "INFO"));
        if (log_level != "error" && log_level != "warning" && log_level != "info" && log_level != "debug") {
            throw std::invalid_argument("driver.log_level must be error, warning, info, or debug");
        }
        config.driver_config.log_level = log_level;
    }

    // Optional NUOPC field-coupling section. Declares the fields CECE advertises
    // to a host component. An absent section, or an empty `nuopc:` map, leaves
    // both lists empty, so CECE advertises nothing and behaves exactly as before
    // coupling support. Entries are validated against the sections they reference
    // and sorted alphabetically by key so every rank advertises in identical order
    // regardless of YAML document order.
    conf::Value nuopc = root["nuopc"];
    if (nuopc && nuopc.kind() == conf::Node_Kind::Map) {
        // The set of input names a host may provide: keys of the meteorology,
        // scale-factor, and mask mappings (surface met-style inputs). Emission
        // inventory stream variables are not host-importable in this section.
        std::set<std::string> input_keys;
        for (const auto& [k, v] : config.met_mapping) input_keys.insert(k);
        for (const auto& [k, v] : config.scale_factor_mapping) input_keys.insert(k);
        for (const auto& [k, v] : config.mask_mapping) input_keys.insert(k);

        auto read_field_map = [&](const conf::Value& node, const std::string& section, const std::set<std::string>& valid_keys,
                                  const std::string& key_kind, std::vector<std::pair<std::string, NuopcFieldSpec>>& output) {
            if (!node || node.kind() != conf::Node_Kind::Map) return;
            for (const auto& key : node.keys()) {
                if (!valid_keys.count(key)) {
                    throw std::invalid_argument("nuopc." + section + ": '" + key + "' is not a configured " + key_kind + ".");
                }
                conf::Value entry = node[key];
                if (entry.kind() != conf::Node_Kind::Map) {
                    throw std::invalid_argument("nuopc." + section + "." + key + " must be a mapping of field attributes.");
                }
                for (const auto& sub : entry.keys()) {
                    if (sub != "standard_name" && sub != "units" && sub != "name") {
                        throw std::invalid_argument("nuopc." + section + "." + key + ": unknown attribute '" + sub + "'.");
                    }
                }
                NuopcFieldSpec spec;
                spec.standard_name = string_or(entry, "standard_name");
                spec.units = string_or(entry, "units");
                spec.name = string_or(entry, "name");
                if (spec.standard_name.empty()) {
                    throw std::invalid_argument("nuopc." + section + "." + key + ": 'standard_name' is required and must be non-empty.");
                }
                if (spec.standard_name.find('/') != std::string::npos || spec.name.find('/') != std::string::npos) {
                    throw std::invalid_argument("nuopc." + section + "." + key + ": 'standard_name' and 'name' must not contain '/'.");
                }
                output.emplace_back(key, std::move(spec));
            }
            std::sort(output.begin(), output.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        };

        std::set<std::string> species_keys;
        for (const auto& [species_name, layers] : config.species_layers) species_keys.insert(species_name);
        read_field_map(nuopc["export_fields"], "export_fields", species_keys, "emission species", config.nuopc.export_fields);
        read_field_map(nuopc["import_fields"], "import_fields", input_keys, "meteorology/scale-factor/mask input", config.nuopc.import_fields);
    }

    // Validation of the diagnostics surface. Only runs when the channel
    // is live: a dormant block stays inert so existing example configs keep
    // loading unchanged. Placed after both the output and driver blocks so
    // driver.timestep_seconds is always known regardless of document order.
    if (config.output_config.include_diagnostics) {
        const int interval = config.diagnostics.output_interval_seconds;
        if (interval < 0) {
            throw std::invalid_argument("diagnostics.output_interval_seconds must be >= 0; got " + std::to_string(interval) + ".");
        }
        const int timestep = config.driver_config.timestep_seconds;
        if (interval > 0 && interval % timestep != 0) {
            throw std::invalid_argument("diagnostics.output_interval_seconds (" + std::to_string(interval) +
                                        ") must be a multiple of driver.timestep_seconds (" + std::to_string(timestep) + ").");
        }
        for (const auto& name : config.diagnostics.variables) {
            if (IsWriterManagedName(name)) {
                throw std::invalid_argument("diagnostics:variables entry '" + name + "' collides with a reserved coordinate variable name.");
            }
            if (config.species_layers.contains(name)) {
                throw std::invalid_argument("diagnostics:variables entry '" + name + "' collides with a declared species name.");
            }
        }
    }

    config.output_config.fields.SetTimeUnits(config.driver_config.start_time);
    return config;
}

CeceConfig ParseConfig(const fs::path& filename) {
    struct stat buffer;
    if (stat(filename.c_str(), &buffer) != 0) throw std::runtime_error("File not found: " + filename.string());
    conf::Config parsed = conf::Config::from_file(filename);
    conf::Value root = parsed.root();
    CeceConfig config = ParseConfigFromValue(root);
    if (!config.driver_config.earthaccess_helper.empty() && config.driver_config.earthaccess_helper.is_relative()) {
        config.driver_config.earthaccess_helper = fs::path(filename).parent_path() / config.driver_config.earthaccess_helper;
    } else {
        const fs::path cwd_helper = fs::current_path() / "scripts" / "cece_earthaccess_standalone_ingest.py";
        if (fs::exists(cwd_helper)) {
            config.driver_config.earthaccess_helper = cwd_helper;
        } else {
            fs::path config_path = filename;
            for (fs::path dir = config_path.parent_path(); !dir.empty(); dir = dir.parent_path()) {
                const fs::path candidate = dir / "scripts" / "cece_earthaccess_standalone_ingest.py";
                if (fs::exists(candidate)) {
                    config.driver_config.earthaccess_helper = candidate;
                    break;
                }
                if (dir == dir.root_path()) break;
            }
        }
    }
    return config;
}

void AddSpecies(CeceConfig& config, const std::string& species_name, std::vector<EmissionLayer> layers) {
    config.species_layers[species_name] = std::move(layers);
}
void AddScaleFactor(CeceConfig& config, const std::string& internal_name, const std::string& external_name) {
    config.scale_factor_mapping[internal_name] = external_name;
}
void AddMask(CeceConfig& config, const std::string& internal_name, const std::string& external_name) {
    config.mask_mapping[internal_name] = external_name;
}

}  // namespace cece
