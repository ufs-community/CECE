// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cece/cece_fire_input.hpp"
#include "cece_fire_amio.hpp"

namespace cece {
namespace {

constexpr int kGlobal = -1;

class AmioOutput {
   public:
    explicit AmioOutput(std::string path) : path_(std::move(path)) {}
    AmioOutput(const AmioOutput&) = delete;
    AmioOutput& operator=(const AmioOutput&) = delete;
    ~AmioOutput() {
        if (dataset_) {
            const auto status = amio_close_dataset(dataset_);
            if (status != AMIO_OK) fire_io::LogCleanupFailure("close", path_, status);
        }
        if (core_) {
            const auto status = amio_finalize(core_);
            if (status != AMIO_OK) fire_io::LogCleanupFailure("finalize", path_, status);
        }
    }

    int Dimension(std::string name, std::size_t extent) {
        dimensions_.emplace_back(std::move(name), extent);
        return static_cast<int>(dimensions_.size() - 1);
    }

    int Variable(std::string name, amio_dtype_t type, const std::vector<int>& dimensions) {
        VariableInfo info{std::move(name), type, {}, {}, {}};
        for (const int dimension : dimensions) {
            const auto& [axis, extent] = dimensions_.at(static_cast<std::size_t>(dimension));
            info.axes.push_back(axis);
            info.extents.push_back(extent);
        }
        variables_.push_back(std::move(info));
        return static_cast<int>(variables_.size() - 1);
    }

    void Text(int variable, std::string_view name, std::string_view value) {
        Attribute(variable, name) = "{type: text, value: \"" + detail::escape_yaml_double_quoted(value) + "\"}";
    }

    void Integer(int variable, std::string_view name, int value) {
        Attribute(variable, name) = "{type: i32, value: " + std::to_string(value) + "}";
    }

    void ByteValues(int variable, std::string_view name, const std::array<int, 4>& values) {
        std::ostringstream attribute;
        attribute << "{type: i8, values: [" << values[0] << ", " << values[1] << ", " << values[2] << ", " << values[3] << "]}";
        Attribute(variable, name) = attribute.str();
    }

    void Prepare() {
        std::ostringstream manifest;
        manifest << "backend: netcdf4\n"
                 << "path: \"" << detail::escape_yaml_double_quoted(path_) << "\"\n"
                 << "serial_io: true\n"
                 << "data_model: enhanced\n"
                 << "worker_pool:\n  threads: 0\n"
                 << "staging_pool:\n  buffer_count: 1\n  max_buffer_count: 1\n  buffer_capacity_bytes: " << kStagingBytes << '\n'
                 << "codec:\n  active_codec: deflate\n  lossless_allow_list: [deflate]\n"
                 << "variable_dimensions:\n";
        for (const auto& variable : variables_) {
            manifest << "  \"" << detail::escape_yaml_double_quoted(variable.name) << "\": [";
            for (std::size_t i = 0; i < variable.axes.size(); ++i) {
                if (i != 0) manifest << ", ";
                manifest << '"' << detail::escape_yaml_double_quoted(variable.axes[i]) << '"';
            }
            manifest << "]\n";
        }
        manifest << "global_attributes:\n";
        for (const auto& [name, value] : global_attributes_) {
            manifest << "  \"" << detail::escape_yaml_double_quoted(name) << "\": " << value << '\n';
        }
        manifest << "variables:\n";
        for (const auto& variable : variables_) {
            if (variable.attributes.empty()) continue;
            manifest << "  \"" << detail::escape_yaml_double_quoted(variable.name) << "\":\n    attributes:\n";
            for (const auto& [name, value] : variable.attributes) {
                manifest << "      \"" << detail::escape_yaml_double_quoted(name) << "\": " << value << '\n';
            }
        }
        const auto text = manifest.str();
        fire_io::Check(amio_init_from_string(text.c_str(), "yaml", &core_), "initializing AMIO for '" + path_ + "'");
        fire_io::Check(amio_open_dataset_from_string(core_, text.c_str(), "yaml", AMIO_MODE_WRITE, &dataset_),
                       "opening normalized fire output '" + path_ + "'");
        std::vector<amio_write_variable_t> schema(variables_.size());
        for (std::size_t i = 0; i < variables_.size(); ++i) {
            const auto& variable = variables_[i];
            auto& descriptor = schema[i];
            descriptor.struct_size = sizeof(descriptor);
            descriptor.version = AMIO_WRITE_VARIABLE_VERSION;
            descriptor.name = variable.name.c_str();
            descriptor.dtype = variable.type;
            descriptor.rank = static_cast<std::uint32_t>(variable.extents.size());
            for (std::size_t axis = 0; axis < variable.extents.size(); ++axis) {
                descriptor.global_extents[axis] = static_cast<std::int64_t>(variable.extents[axis]);
            }
        }
        fire_io::Check(amio_prepare_write_schema(dataset_, schema.data(), schema.size()), "defining normalized fire schema in '" + path_ + "'");
    }

    template <typename T>
    void Write(int id, const T* data, std::size_t size) {
        const auto& variable = variables_.at(static_cast<std::size_t>(id));
        std::size_t expected = 1;
        for (const auto extent : variable.extents) {
            if (extent == 0 || expected > std::numeric_limits<std::size_t>::max() / extent) {
                throw std::invalid_argument("invalid normalized fire variable shape for '" + variable.name + "'");
            }
            expected *= extent;
        }
        if (size != expected || variable.extents.empty()) throw std::invalid_argument("invalid normalized fire data for '" + variable.name + "'");
        const std::size_t capacity = kStagingBytes / sizeof(T);
        std::size_t axis = variable.extents.size() - 1;
        std::size_t trailing = 1;
        while (axis > 0 && variable.extents[axis] <= capacity / trailing) {
            trailing *= variable.extents[axis];
            --axis;
        }
        std::size_t index = 0;
        while (index < size) {
            amio_shape_t shape{};
            amio_write_region_t region{};
            shape.rank = region.rank = static_cast<std::int32_t>(variable.extents.size());
            std::size_t remainder = index;
            for (std::size_t i = variable.extents.size(); i-- > 0;) {
                region.global_extents[i] = static_cast<std::int64_t>(variable.extents[i]);
                region.offsets[i] = static_cast<std::int64_t>(remainder % variable.extents[i]);
                remainder /= variable.extents[i];
                shape.extents[i] = i < axis ? 1 : static_cast<std::int64_t>(variable.extents[i]);
            }
            const auto start = static_cast<std::size_t>(region.offsets[axis]);
            const auto width = std::min(capacity / trailing, variable.extents[axis] - start);
            shape.extents[axis] = static_cast<std::int64_t>(width);
            amio_io_handle io = nullptr;
            fire_io::Check(amio_write_region(dataset_, variable.name.c_str(), data + index, variable.type, &shape, &region, &io),
                           "writing '" + variable.name + "' in '" + path_ + "'");
            fire_io::Check(amio_wait(io, 0), "completing '" + variable.name + "' in '" + path_ + "'");
            index += width * trailing;
        }
    }

    void Close() {
        const auto dataset = std::exchange(dataset_, nullptr);
        fire_io::Check(amio_close_dataset(dataset), "closing normalized fire output '" + path_ + "'");
        const auto core = std::exchange(core_, nullptr);
        fire_io::Check(amio_finalize(core), "finalizing AMIO for '" + path_ + "'");
    }

   private:
    struct VariableInfo {
        std::string name;
        amio_dtype_t type;
        std::vector<std::size_t> extents;
        std::vector<std::string> axes;
        std::map<std::string, std::string> attributes;
    };

    std::string& Attribute(int variable, std::string_view name) {
        if (variable == kGlobal) return global_attributes_[std::string(name)];
        return variables_.at(static_cast<std::size_t>(variable)).attributes[std::string(name)];
    }

    static constexpr std::size_t kStagingBytes = 16L * 1024L * 1024L;
    std::string path_;
    std::map<std::string, std::string> global_attributes_;
    std::vector<std::pair<std::string, std::size_t>> dimensions_;
    std::vector<VariableInfo> variables_;
    amio_core_handle core_ = nullptr;
    amio_dataset_handle dataset_ = nullptr;
};

void TextAttribute(AmioOutput& file, int variable, std::string_view name, std::string_view value) {
    file.Text(variable, name, value);
}

int DefineVariable(AmioOutput& file, std::string_view name, amio_dtype_t type, const std::vector<int>& dimensions) {
    return file.Variable(std::string(name), type, dimensions);
}

void DefineAndWriteDouble(AmioOutput& file, int variable, const std::vector<double>& values) {
    file.Write(variable, values.data(), values.size());
}

std::string QuantityKindName(FireProductQuantityKind kind) {
    switch (kind) {
        case FireProductQuantityKind::IntervalMass:
            return "interval_mass";
        case FireProductQuantityKind::MeanRate:
            return "mean_rate";
        case FireProductQuantityKind::Flux:
            return "flux";
    }
    throw std::invalid_argument("fire product has an invalid source quantity kind");
}

}  // namespace

void WriteNormalizedFireProductFile(const FireProductEmissionsInterval& product, const FireNormalizedProductWriteOptions& options,
                                    const std::string& path) {
    if (options.source_id.empty()) throw std::invalid_argument("normalized fire product requires a source_id");
    if (options.time_allocation != "uniform" && options.time_allocation != "source_resolved" && options.time_allocation != "profile") {
        throw std::invalid_argument("normalized fire product requires a supported temporal allocation policy");
    }
    if ((options.time_allocation == "profile") != options.time_profile.has_value()) {
        throw std::invalid_argument("normalized fire product profile identity must match its temporal allocation policy");
    }

    const auto& data = product.Data();
    if (data.chemistry_state != FireProductChemistryState::Bulk) {
        throw std::invalid_argument("normalized product writer currently requires bulk chemistry");
    }
    const auto& metadata = data.product_identity.common_identity.Metadata();
    const auto& grid = metadata.grid_definition->Definition();
    if (grid.nx == 0 || grid.ny == 0 || grid.nx > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        grid.ny > static_cast<std::size_t>(std::numeric_limits<int>::max()) || grid.nx > std::numeric_limits<std::size_t>::max() / grid.ny ||
        grid.nx * grid.ny != grid.area_m2.size()) {
        throw std::invalid_argument("normalized fire product has an invalid grid shape");
    }
    const std::size_t cells = grid.nx * grid.ny;

    AmioOutput file(path);
    const int schema_version = 1;
    file.Integer(kGlobal, "fire_normalized_schema_version", schema_version);
    file.Integer(kGlobal, "source_identity_schema_version", metadata.schema_version);
    const int time_dim = file.Dimension("time", 1);
    const int y_dim = file.Dimension("y", grid.ny);
    const int x_dim = file.Dimension("x", grid.nx);
    const int vertex_dim = file.Dimension("vertex", 4);
    const int time_bound_dim = file.Dimension("time_bound", 2);

    const std::array<int, 1> time_dims{time_dim};
    const std::array<int, 2> horizontal_dims{y_dim, x_dim};
    const std::array<int, 3> bounds_dims{y_dim, x_dim, vertex_dim};
    const std::array<int, 2> time_bounds_dims{time_dim, time_bound_dim};
    const std::array<int, 3> species_dims{time_dim, y_dim, x_dim};
    const int time_var = DefineVariable(file, "time", AMIO_DTYPE_F64, std::vector<int>(time_dims.begin(), time_dims.end()));
    const int time_bounds_var =
        DefineVariable(file, "time_bounds", AMIO_DTYPE_F64, std::vector<int>(time_bounds_dims.begin(), time_bounds_dims.end()));
    const int longitude_var = DefineVariable(file, "longitude", AMIO_DTYPE_F64, std::vector<int>(horizontal_dims.begin(), horizontal_dims.end()));
    const int latitude_var = DefineVariable(file, "latitude", AMIO_DTYPE_F64, std::vector<int>(horizontal_dims.begin(), horizontal_dims.end()));
    const int longitude_bounds_var =
        DefineVariable(file, "longitude_bounds", AMIO_DTYPE_F64, std::vector<int>(bounds_dims.begin(), bounds_dims.end()));
    const int latitude_bounds_var = DefineVariable(file, "latitude_bounds", AMIO_DTYPE_F64, std::vector<int>(bounds_dims.begin(), bounds_dims.end()));
    const int area_var = DefineVariable(file, "cell_area", AMIO_DTYPE_F64, std::vector<int>(horizontal_dims.begin(), horizontal_dims.end()));
    const int coverage_var =
        DefineVariable(file, "coverage_fraction", AMIO_DTYPE_F64, std::vector<int>(horizontal_dims.begin(), horizontal_dims.end()));
    const int quality_var = DefineVariable(file, "quality_state", AMIO_DTYPE_I8, std::vector<int>(horizontal_dims.begin(), horizontal_dims.end()));
    const int crs_var = DefineVariable(file, "crs", AMIO_DTYPE_I32, {});

    TextAttribute(file, kGlobal, "title", "Normalized CECE fire product interval");
    TextAttribute(file, kGlobal, "source_id", metadata.source_id);
    TextAttribute(file, kGlobal, "source_manifest_id", options.source_id);
    TextAttribute(file, kGlobal, "delivery_id", metadata.delivery_id);
    TextAttribute(file, kGlobal, "product_id", data.product_identity.product_id);
    TextAttribute(file, kGlobal, "product_version", data.product_identity.version);
    TextAttribute(file, kGlobal, "product_variant", data.product_identity.variant);
    TextAttribute(file, kGlobal, "algorithm_version", metadata.algorithm_version);
    TextAttribute(file, kGlobal, "source_content_sha256", metadata.content_sha256);
    TextAttribute(file, kGlobal, "interval_start", metadata.interval_start.ToString());
    TextAttribute(file, kGlobal, "interval_end", metadata.interval_end.ToString());
    TextAttribute(file, kGlobal, "acquired_at", metadata.acquired_at.ToString());
    TextAttribute(file, kGlobal, "available_at", metadata.available_at.ToString());
    TextAttribute(file, kGlobal, "availability_cutoff", metadata.availability_cutoff.ToString());
    TextAttribute(file, kGlobal, "cutoff_mode", metadata.cutoff_mode == FireCutoffMode::Fixed ? "fixed" : "host_supplied");
    TextAttribute(file, kGlobal, "grid_id", grid.grid_id);
    TextAttribute(file, kGlobal, "grid_sha256", grid.grid_sha256);
    TextAttribute(file, kGlobal, "crs", grid.crs);
    TextAttribute(file, kGlobal, "longitude_convention",
                  grid.longitude_convention == FireLongitudeConvention::ZeroTo360 ? "0_to_360" : "minus180_to_180");
    TextAttribute(file, kGlobal, "chemistry_state", "bulk");
    if (data.fill_policy != FireProductFillPolicy::Unavailable && data.fill_policy != FireProductFillPolicy::AssumeZero) {
        throw std::invalid_argument("unsupported fire product fill policy");
    }
    TextAttribute(file, kGlobal, "product_fill_policy", data.fill_policy == FireProductFillPolicy::AssumeZero ? "assume_zero" : "unavailable");
    TextAttribute(file, kGlobal, "scaling_state", data.scaling_state.kind == FireProductScalingKind::Applied ? "applied" : "unscaled");
    if (data.scaling_state.profile) {
        TextAttribute(file, kGlobal, "scaling_profile_id", data.scaling_state.profile->id);
        TextAttribute(file, kGlobal, "scaling_profile_version", data.scaling_state.profile->version);
        TextAttribute(file, kGlobal, "scaling_profile_sha256", data.scaling_state.profile->content_sha256);
    }
    TextAttribute(file, kGlobal, "product_time_allocation", options.time_allocation);
    if (options.time_profile) {
        TextAttribute(file, kGlobal, "product_time_profile_id", options.time_profile->id);
        TextAttribute(file, kGlobal, "product_time_profile_version", options.time_profile->version);
        TextAttribute(file, kGlobal, "product_time_profile_sha256", options.time_profile->content_sha256);
    }
    std::string available_species;
    std::string unavailable_species;
    for (const auto& [species, availability] : data.species_availability) {
        std::string& list = availability == FireProductSpeciesAvailability::Available ? available_species : unavailable_species;
        if (!list.empty()) list += ',';
        list += FireSpeciesName(species);
    }
    TextAttribute(file, kGlobal, "available_species", available_species);
    if (!unavailable_species.empty()) TextAttribute(file, kGlobal, "unavailable_species", unavailable_species);

    TextAttribute(file, time_var, "standard_name", "time");
    TextAttribute(file, time_var, "units", "seconds since 1970-01-01 00:00:00 UTC");
    TextAttribute(file, time_var, "calendar", "proleptic_gregorian");
    TextAttribute(file, time_var, "bounds", "time_bounds");
    TextAttribute(file, time_bounds_var, "units", "seconds since 1970-01-01 00:00:00 UTC");
    TextAttribute(file, longitude_var, "standard_name", "longitude");
    TextAttribute(file, longitude_var, "units", "degrees_east");
    TextAttribute(file, longitude_var, "bounds", "longitude_bounds");
    TextAttribute(file, latitude_var, "standard_name", "latitude");
    TextAttribute(file, latitude_var, "units", "degrees_north");
    TextAttribute(file, latitude_var, "bounds", "latitude_bounds");
    TextAttribute(file, area_var, "standard_name", "cell_area");
    TextAttribute(file, area_var, "units", "m2");
    TextAttribute(file, coverage_var, "long_name", "fraction of valid product coverage");
    TextAttribute(file, coverage_var, "units", "1");
    TextAttribute(file, quality_var, "long_name", "normalized fire product quality state");
    file.ByteValues(quality_var, "flag_values", {0, 1, 2, 3});
    TextAttribute(file, quality_var, "flag_meanings", "observed reconstructed valid_zero unavailable");
    file.Integer(crs_var, "epsg_code", 4326);
    TextAttribute(file, crs_var, "grid_mapping_name", "latitude_longitude");
    TextAttribute(file, crs_var, "spatial_ref", grid.crs);

    std::vector<int> species_variables;
    species_variables.reserve(data.species.size());
    for (const auto species : data.species) {
        const std::string name = "fire_mass_" + std::string(FireSpeciesName(species));
        const int variable = DefineVariable(file, name, AMIO_DTYPE_F64, std::vector<int>(species_dims.begin(), species_dims.end()));
        TextAttribute(file, variable, "long_name", "fire " + std::string(FireSpeciesName(species)) + " interval mass");
        TextAttribute(file, variable, "units", "kg cell-1 interval-1");
        TextAttribute(file, variable, "coordinates", "latitude longitude");
        TextAttribute(file, variable, "cell_measures", "area: cell_area");
        TextAttribute(file, variable, "grid_mapping", "crs");
        const auto semantics = data.quantity_semantics.find(species);
        if (semantics == data.quantity_semantics.end()) throw std::invalid_argument("fire product is missing source quantity semantics");
        TextAttribute(file, variable, "source_units", semantics->second.units);
        TextAttribute(file, variable, "source_quantity_kind", QuantityKindName(semantics->second.kind));
        species_variables.push_back(variable);
    }

    int frp_var = -1;
    if (data.optional_diagnostics.frp_mw) {
        frp_var = DefineVariable(file, "fire_frp_mean", AMIO_DTYPE_F64, std::vector<int>(species_dims.begin(), species_dims.end()));
        TextAttribute(file, frp_var, "long_name", "product mean fire radiative power diagnostic");
        TextAttribute(file, frp_var, "units", "MW");
    }
    int fre_var = -1;
    if (data.optional_diagnostics.fre_mj) {
        fre_var = DefineVariable(file, "fire_fre", AMIO_DTYPE_F64, std::vector<int>(species_dims.begin(), species_dims.end()));
        TextAttribute(file, fre_var, "long_name", "product fire radiative energy diagnostic");
        TextAttribute(file, fre_var, "units", "MJ");
    }
    int dry_matter_var = -1;
    if (data.optional_diagnostics.dry_matter_kg) {
        dry_matter_var = DefineVariable(file, "fire_dry_matter", AMIO_DTYPE_F64, std::vector<int>(species_dims.begin(), species_dims.end()));
        TextAttribute(file, dry_matter_var, "long_name", "product dry matter diagnostic");
        TextAttribute(file, dry_matter_var, "units", "kg cell-1 interval-1");
    }

    file.Prepare();
    const double interval_start = static_cast<double>(metadata.interval_start.EpochSeconds());
    const double interval_end = static_cast<double>(metadata.interval_end.EpochSeconds());
    const std::array<double, 1> time{interval_start + (interval_end - interval_start) / 2.0};
    const std::array<double, 2> time_bounds{interval_start, interval_end};
    DefineAndWriteDouble(file, time_var, {time.begin(), time.end()});
    DefineAndWriteDouble(file, time_bounds_var, {time_bounds.begin(), time_bounds.end()});
    DefineAndWriteDouble(file, longitude_var, grid.longitude_deg);
    DefineAndWriteDouble(file, latitude_var, grid.latitude_deg);
    std::vector<double> longitude_bounds;
    std::vector<double> latitude_bounds;
    longitude_bounds.reserve(cells * 4);
    latitude_bounds.reserve(cells * 4);
    for (const auto& bounds : grid.longitude_bounds_deg) longitude_bounds.insert(longitude_bounds.end(), bounds.begin(), bounds.end());
    for (const auto& bounds : grid.latitude_bounds_deg) latitude_bounds.insert(latitude_bounds.end(), bounds.begin(), bounds.end());
    DefineAndWriteDouble(file, longitude_bounds_var, longitude_bounds);
    DefineAndWriteDouble(file, latitude_bounds_var, latitude_bounds);
    DefineAndWriteDouble(file, area_var, grid.area_m2);
    DefineAndWriteDouble(file, coverage_var, data.coverage_fraction);

    std::vector<signed char> quality(cells);
    for (std::size_t cell = 0; cell < cells; ++cell) {
        switch (data.quality_state[cell]) {
            case FireQualityState::Observed:
                quality[cell] = 0;
                break;
            case FireQualityState::Reconstructed:
                quality[cell] = 1;
                break;
            case FireQualityState::ValidZero:
                quality[cell] = 2;
                break;
            case FireQualityState::Unavailable:
                quality[cell] = 3;
                break;
            default:
                throw std::invalid_argument("fire product contains an unsupported quality state");
        }
    }
    file.Write(quality_var, quality.data(), quality.size());
    const auto& masses = product.MassKg();
    for (std::size_t species_index = 0; species_index < species_variables.size(); ++species_index) {
        file.Write(species_variables[species_index], masses.data() + species_index * cells, cells);
    }
    if (data.optional_diagnostics.frp_mw) DefineAndWriteDouble(file, frp_var, data.optional_diagnostics.frp_mw.value());
    if (data.optional_diagnostics.fre_mj) DefineAndWriteDouble(file, fre_var, data.optional_diagnostics.fre_mj.value());
    if (data.optional_diagnostics.dry_matter_kg) DefineAndWriteDouble(file, dry_matter_var, data.optional_diagnostics.dry_matter_kg.value());
    file.Close();
}

}  // namespace cece
