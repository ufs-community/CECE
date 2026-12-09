/**
 * @file cece_config_validator.cpp
 * @brief Implementation of configuration validation for CECE
 */

#include "cece/cece_config_validator.hpp"

#include <filesystem>
#include <sstream>
#include <stdexcept>

#include "cece/cece_date_tokens.hpp"
#include "cece/cece_logger.hpp"

namespace fs = std::filesystem;

namespace {

constexpr int kMinOutputStagingBufferCount = 1;
constexpr int kMaxOutputStagingBufferCount = 4096;
constexpr int kMinOutputStagingBufferCapacityBytes = 1;
constexpr int kMaxOutputStagingBufferCapacityBytes = 1073741824;
constexpr int kMinOutputStagingTimeoutMs = 1;
constexpr int kMaxOutputStagingTimeoutMs = 60000;

}  // namespace

namespace cece {

ValidationResult ConfigValidator::ValidateConfig(const conf::Value& config) {
    ValidationResult result;

    // Validate species definitions
    ValidateSpecies(config, result);

    // Validate layer configurations
    ValidateLayers(config, result);

    // Validate vertical distribution settings
    ValidateVerticalDistribution(config, result);

    // Validate data stream configuration
    ValidateDataStreams(config, result);

    // Validate physics scheme configurations
    ValidatePhysicsSchemes(config, result);

    // Validate output configuration
    ValidateOutput(config, result);

    result.is_valid = result.errors.empty();
    return result;
}

void ConfigValidator::ValidateSpecies(const conf::Value& config, ValidationResult& result) {
    if (!config["species"]) {
        result.errors.push_back({"species", "No species defined in configuration", "Add a 'species' section with at least one emission species"});
        return;
    }

    const auto& species_node = config["species"];
    if (species_node.kind() != conf::Node_Kind::Sequence) {
        result.errors.push_back({"species", "Species must be a list", "Change 'species' to a YAML list (use '-' for each item)"});
        return;
    }

    if (species_node.size() == 0) {
        result.errors.push_back({"species", "Species list is empty", "Add at least one species to the 'species' list"});
        return;
    }

    for (size_t i = 0; i < species_node.size(); ++i) {
        const auto& species = species_node[i];

        if (!species["name"]) {
            result.errors.push_back({"species[" + std::to_string(i) + "].name", "Species name is missing", "Add a 'name' field to each species"});
        }

        if (!species["units"]) {
            result.warnings.push_back("species[" + std::to_string(i) + "].units: Units not specified");
        }
    }
}

void ConfigValidator::ValidateLayers(const conf::Value& config, ValidationResult& result) {
    if (!config["layers"]) {
        result.warnings.push_back("No layers defined in configuration");
        return;
    }

    const auto& layers_node = config["layers"];
    if (layers_node.kind() != conf::Node_Kind::Sequence) {
        result.errors.push_back({"layers", "Layers must be a list", "Change 'layers' to a YAML list (use '-' for each item)"});
        return;
    }

    for (size_t i = 0; i < layers_node.size(); ++i) {
        const auto& layer = layers_node[i];

        if (!layer["name"]) {
            result.errors.push_back({"layers[" + std::to_string(i) + "].name", "Layer name is missing", "Add a 'name' field to each layer"});
        }

        if (!layer["species"]) {
            result.errors.push_back({"layers[" + std::to_string(i) + "].species", "Layer species is missing",
                                     "Add a 'species' field specifying which species this layer contributes to"});
        }

        if (!layer["file"]) {
            result.errors.push_back({"layers[" + std::to_string(i) + "].file", "Layer file path is missing",
                                     "Add a 'file' field with the path to the emission data file"});
        } else {
            fs::path file_path = layer["file"].as_string();
            if (!FileExists(file_path)) {
                result.errors.push_back({"layers[" + std::to_string(i) + "].file", "File not found: " + file_path.string(),
                                         "Verify the file path is correct and the file exists"});
            }
        }

        if (!layer["variable"]) {
            result.errors.push_back({"layers[" + std::to_string(i) + "].variable", "Variable name is missing",
                                     "Add a 'variable' field specifying the NetCDF variable name"});
        }

        if (!layer["operation"]) {
            result.warnings.push_back("layers[" + std::to_string(i) + "].operation: Operation not specified, defaulting to 'add'");
        } else {
            std::string op = layer["operation"].as_string();
            if (op != "add" && op != "replace") {
                result.errors.push_back(
                    {"layers[" + std::to_string(i) + "].operation", "Invalid operation: " + op, "Operation must be either 'add' or 'replace'"});
            }
        }
    }
}

void ConfigValidator::ValidateVerticalDistribution(const conf::Value& config, ValidationResult& result) {
    if (!config["layers"]) {
        return;
    }

    const auto& layers_node = config["layers"];
    for (size_t i = 0; i < layers_node.size(); ++i) {
        const auto& layer = layers_node[i];

        if (!layer["vertical_distribution"]) {
            result.warnings.push_back("layers[" + std::to_string(i) + "].vertical_distribution: Not specified, defaulting to SINGLE");
            continue;
        }

        const auto& vdist = layer["vertical_distribution"];

        if (!vdist["method"]) {
            result.errors.push_back({"layers[" + std::to_string(i) + "].vertical_distribution.method", "Vertical distribution method is missing",
                                     "Add a 'method' field: SINGLE, RANGE, PRESSURE, HEIGHT, or PBL"});
        } else {
            std::string method = vdist["method"].as_string();
            if (method != "SINGLE" && method != "RANGE" && method != "PRESSURE" && method != "HEIGHT" && method != "PBL") {
                result.errors.push_back({"layers[" + std::to_string(i) + "].vertical_distribution.method",
                                         "Invalid vertical distribution method: " + method,
                                         "Method must be one of: SINGLE, RANGE, PRESSURE, HEIGHT, PBL"});
            }
        }
    }
}

void ConfigValidator::ValidateDataStreams(const conf::Value& config, ValidationResult& result) {
    if (!config["cece_data"]) {
        return;
    }

    const auto& cece_data = config["cece_data"];

    if (cece_data["streams_yaml"]) {
        fs::path streams_file = cece_data["streams_yaml"].as_string();
        if (!FileExists(streams_file)) {
            result.errors.push_back({"cece_data.streams_yaml", "Streams file not found: " + streams_file.string(),
                                     "Verify the streams file path is correct and the file exists"});
        }
    }

    if (cece_data["data_root"]) {
        std::string data_root = cece_data["data_root"].as_string();
        if (!std::filesystem::exists(data_root)) {
            result.errors.push_back({"cece_data.data_root", "Data root directory not found: " + data_root,
                                     "Verify the data root path is correct and the directory exists"});
        }
    }

    const auto streams = cece_data["streams"];
    if (!streams || streams.kind() != conf::Node_Kind::Sequence) return;
    for (std::size_t i = 0; i < streams.size(); ++i) {
        const auto stream = streams[i];
        if (stream.kind() != conf::Node_Kind::Map || stream["source"].string_or("") == "earthaccess") continue;
        const auto file = stream["file"];
        if (!file) continue;
        const std::string field = "cece_data.streams[" + std::to_string(i) + "].file";
        const bool is_list = file.kind() == conf::Node_Kind::Sequence;
        const auto validate_path = [&](const conf::Value& entry, const std::string& location) {
            if (entry.kind() != conf::Node_Kind::Scalar) return;
            const std::string path = entry.as_string();
            if (path.find('%') == std::string::npos) return;
            try {
                validate_stream_file_pattern(path, stream["yearFirst"].int_or(0), stream["yearLast"].int_or(0), stream["yearAlign"].int_or(0),
                                             location, is_list);
            } catch (const std::invalid_argument& error) {
                result.errors.push_back({location, error.what(), "Correct the file pattern or the date-templated stream options"});
            }
        };
        if (is_list) {
            for (std::size_t j = 0; j < file.size(); ++j) validate_path(file[j], field + "[" + std::to_string(j) + "]");
        } else {
            validate_path(file, field);
        }
    }
}

void ConfigValidator::ValidatePhysicsSchemes(const conf::Value& config, ValidationResult& result) {
    if (!config["physics_schemes"]) {
        result.warnings.push_back("No physics schemes configured");
        return;
    }

    const auto& schemes_node = config["physics_schemes"];
    if (schemes_node.kind() != conf::Node_Kind::Sequence) {
        result.errors.push_back(
            {"physics_schemes", "Physics schemes must be a list", "Change 'physics_schemes' to a YAML list (use '-' for each item)"});
        return;
    }

    for (size_t i = 0; i < schemes_node.size(); ++i) {
        const auto& scheme = schemes_node[i];

        if (!scheme["name"]) {
            result.errors.push_back(
                {"physics_schemes[" + std::to_string(i) + "].name", "Scheme name is missing", "Add a 'name' field to each physics scheme"});
        }

        if (scheme["enabled"] && !scheme["enabled"].as_bool()) {
            result.warnings.push_back("physics_schemes[" + std::to_string(i) + "]: Scheme is disabled");
        }
    }
}

void ConfigValidator::ValidateOutput(const conf::Value& config, ValidationResult& result) {
    if (!config["output"]) {
        return;
    }

    const auto& output = config["output"];

    if (output["directory"]) {
        fs::path dir = output["directory"].as_string();
        if (!DirectoryIsWritable(dir)) {
            result.warnings.push_back("output.directory: Directory not writable or does not exist: " + dir.string());
        }
    }

    if (output["frequency_steps"]) {
        int freq = output["frequency_steps"].as_int();
        if (freq <= 0) {
            result.errors.push_back({"output.frequency_steps", "Output frequency must be positive", "Set frequency_steps to a positive integer"});
        }
    }

    if (output["amio_staging_buffer_count"]) {
        int count = output["amio_staging_buffer_count"].as_int();
        if (count < kMinOutputStagingBufferCount || count > kMaxOutputStagingBufferCount) {
            result.errors.push_back({"output.amio_staging_buffer_count", "Output staging buffer count must be in [1, 4096]",
                                     "Set amio_staging_buffer_count between 1 and 4096"});
        }
    }

    if (output["amio_staging_buffer_capacity_bytes"]) {
        int capacity = output["amio_staging_buffer_capacity_bytes"].as_int();
        if (capacity < kMinOutputStagingBufferCapacityBytes || capacity > kMaxOutputStagingBufferCapacityBytes) {
            result.errors.push_back({"output.amio_staging_buffer_capacity_bytes", "Output staging buffer capacity must be in [1, 1073741824]",
                                     "Set capacity to at least the largest output field and no more than 1 GiB"});
        }
    }

    if (output["amio_staging_timeout_ms"]) {
        int timeout = output["amio_staging_timeout_ms"].as_int();
        if (timeout < kMinOutputStagingTimeoutMs || timeout > kMaxOutputStagingTimeoutMs) {
            result.errors.push_back({"output.amio_staging_timeout_ms", "Output staging timeout must be in [1, 60000] milliseconds",
                                     "Set amio_staging_timeout_ms between 1 and 60000"});
        }
    }
}

bool ConfigValidator::FileExists(const fs::path& path) {
    return std::filesystem::exists(path) && std::filesystem::is_regular_file(path);
}

bool ConfigValidator::DirectoryIsWritable(const fs::path& path) {
    if (!std::filesystem::exists(path)) {
        return true;  // Directory doesn't exist yet, can be created
    }
    return std::filesystem::is_directory(path);
}

}  // namespace cece
