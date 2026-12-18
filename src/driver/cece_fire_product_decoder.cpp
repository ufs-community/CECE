// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "cece/cece_fire_input.hpp"
#include "cece_fire_amio.hpp"

namespace cece {
namespace {

constexpr double kEarthRadiusM = 6371008.8;

class NetcdfFile : public fire_io::Input {
   public:
    using fire_io::Input::Input;

    std::string GlobalText(std::string_view name) const {
        return TextAttribute({}, name);
    }

    std::string TextAttribute(const std::string& variable, std::string_view name) const {
        auto value = fire_io::Input::TextAttribute(variable, name);
        if (value.empty()) throw std::invalid_argument("Fire product '" + Path() + "': attribute '" + std::string(name) + "' must be nonempty");
        return value;
    }

    double NumericAttribute(const std::string& variable, std::string_view name) const {
        const auto value = fire_io::Input::NumericAttribute(variable, name);
        if (!std::isfinite(value)) {
            throw std::invalid_argument("Fire product '" + Path() + "': attribute '" + std::string(name) + "' must be finite");
        }
        return value;
    }
};

bool IsFillValue(double value, double fill, amio_dtype_t variable_type) {
    if (std::isnan(fill)) return std::isnan(value);
    if (variable_type == AMIO_DTYPE_F32) {
        const float float_value = static_cast<float>(value);
        const float float_fill = static_cast<float>(fill);
        return std::isfinite(value) && std::isfinite(float_fill) && float_value == float_fill;
    }
    return value == fill;
}

struct GridWindow {
    std::size_t x_start;
    std::size_t y_start;
    std::size_t width;
    std::size_t height;
};

GridWindow ResolveWindow(const std::optional<FireProductDecodeWindow>& requested, std::size_t nx, std::size_t ny) {
    const GridWindow window =
        requested ? GridWindow{requested->x_start, requested->y_start, requested->width, requested->height} : GridWindow{0, 0, nx, ny};
    if (window.width == 0 || window.height == 0 || window.x_start > nx || window.y_start > ny || window.width > nx - window.x_start ||
        window.height > ny - window.y_start || window.width > std::numeric_limits<std::size_t>::max() / window.height) {
        throw std::invalid_argument("Fire product decode window is empty or outside the source grid");
    }
    return window;
}

void RequireUnits(const NetcdfFile& file, std::string_view variable_name, std::string_view expected) {
    const auto variable = file.Variable(variable_name);
    const auto units = file.TextAttribute(variable, "units");
    if (units != expected) {
        throw std::invalid_argument("Fire product '" + file.Path() + "': variable '" + std::string(variable_name) + "' has unsupported units '" +
                                    units + "'");
    }
}

std::vector<double> Coordinates(const NetcdfFile& file, std::string_view name, std::size_t start, std::size_t count, std::string_view dimension) {
    auto values = file.ReadVector(name, start, count, dimension);
    if (!std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); })) {
        throw std::invalid_argument("Fire product '" + file.Path() + "': coordinate variable '" + std::string(name) + "' has nonfinite values");
    }
    return values;
}

double SphericalCellArea(const std::array<double, 4>& longitude, const std::array<double, 4>& latitude) {
    double sum = 0;
    for (std::size_t corner = 0; corner < 4; ++corner) {
        const std::size_t next = (corner + 1) % 4;
        const double delta_lon = std::remainder(longitude[next] - longitude[corner], 360.0) * std::numbers::pi / 180.0;
        const double lat_a = latitude[corner] * std::numbers::pi / 180.0;
        const double lat_b = latitude[next] * std::numbers::pi / 180.0;
        sum += delta_lon * (std::sin(lat_a) + std::sin(lat_b));
    }
    const double area = std::abs(sum) * (kEarthRadiusM * kEarthRadiusM) / 2.0;
    if (!std::isfinite(area) || area <= 0) throw std::invalid_argument("Fire product grid contains a degenerate geographic cell");
    return area;
}

std::shared_ptr<const FireGrid> MakeGrid(FireGridDefinition definition, const GridWindow& window) {
    std::ostringstream identity;
    identity << std::setprecision(std::numeric_limits<double>::max_digits10) << definition.grid_id << ':' << definition.crs << ':'
             << static_cast<int>(definition.longitude_convention) << ':' << window.x_start << ':' << window.y_start << ':' << window.width << ':'
             << window.height;
    const auto append_values = [&identity](const auto& values) {
        for (const auto& value : values) identity << ':' << value;
    };
    append_values(definition.longitude_deg);
    append_values(definition.latitude_deg);
    for (const auto& bounds : definition.longitude_bounds_deg) append_values(bounds);
    for (const auto& bounds : definition.latitude_bounds_deg) append_values(bounds);
    append_values(definition.area_m2);
    definition.grid_sha256 = FireContentSha256(identity.str());
    return std::make_shared<const FireGrid>(std::move(definition));
}

double NormalizeLongitude(double longitude) {
    longitude = std::fmod(longitude, 360.0);
    if (longitude < 0) longitude += 360.0;
    return longitude;
}

double CanonicalGbbepxCoordinate(double coordinate, std::string_view axis) {
    const double canonical = std::round(coordinate * 10.0) / 10.0;
    if (std::abs(coordinate - canonical) > 5e-5) {
        throw std::invalid_argument("GBBEPx " + std::string(axis) + " coordinate is not aligned to the supported 0.1-degree grid");
    }
    return canonical;
}

std::shared_ptr<const FireGrid> MakeGbbepxGrid(const NetcdfFile& file, const GridWindow& window, std::string_view version) {
    FireGridDefinition definition;
    definition.grid_id = "GBBEPx-all01GRID-" + std::string(version);
    definition.nx = window.width;
    definition.ny = window.height;
    definition.crs = "EPSG:4326";
    definition.longitude_convention = FireLongitudeConvention::ZeroTo360;

    auto source_latitudes = Coordinates(file, "Latitude", 0, file.Dimension("Latitude"), "Latitude");
    auto source_longitudes = Coordinates(file, "Longitude", 0, file.Dimension("Longitude"), "Longitude");
    const auto validate_spacing = [](const std::vector<double>& axis, std::string_view name) {
        for (std::size_t index = 1; index < axis.size(); ++index) {
            if (std::abs((axis[index] - axis[index - 1]) - 0.1) > 5e-5) {
                throw std::invalid_argument("GBBEPx " + std::string(name) + " coordinates are not the supported 0.1-degree grid");
            }
        }
    };
    validate_spacing(source_latitudes, "Latitude");
    validate_spacing(source_longitudes, "Longitude");
    for (auto& latitude : source_latitudes) latitude = CanonicalGbbepxCoordinate(latitude, "Latitude");
    for (auto& longitude : source_longitudes) longitude = CanonicalGbbepxCoordinate(longitude, "Longitude");
    if (source_latitudes.size() == 1801 && (std::abs(source_latitudes.front() + 90.0) > 5e-5 || std::abs(source_latitudes.back() - 90.0) > 5e-5)) {
        throw std::invalid_argument("GBBEPx latitude coordinates do not match the supported global grid");
    }
    if (source_longitudes.size() == 3600 &&
        (std::abs(source_longitudes.front() + 180.0) > 5e-5 || std::abs(source_longitudes.back() - 179.9) > 5e-5)) {
        throw std::invalid_argument("GBBEPx longitude coordinates do not match the supported global grid");
    }

    const auto latitudes = std::vector<double>(source_latitudes.begin() + static_cast<std::ptrdiff_t>(window.y_start),
                                               source_latitudes.begin() + static_cast<std::ptrdiff_t>(window.y_start + window.height));
    auto longitudes = std::vector<double>(source_longitudes.begin() + static_cast<std::ptrdiff_t>(window.x_start),
                                          source_longitudes.begin() + static_cast<std::ptrdiff_t>(window.x_start + window.width));
    for (auto& longitude : longitudes) longitude = NormalizeLongitude(longitude);
    const auto cells = window.width * window.height;
    definition.longitude_deg.resize(cells);
    definition.latitude_deg.resize(cells);
    definition.longitude_bounds_deg.resize(cells);
    definition.latitude_bounds_deg.resize(cells);
    definition.area_m2.resize(cells);
    for (std::size_t row = 0; row < window.height; ++row) {
        const double latitude = latitudes[row];
        const double lower_latitude = std::max(-90.0, latitude - 0.05);
        const double upper_latitude = std::min(90.0, latitude + 0.05);
        if (!(upper_latitude > lower_latitude)) throw std::invalid_argument("GBBEPx latitude coordinates define a degenerate cell");
        for (std::size_t column = 0; column < window.width; ++column) {
            const auto cell = row * window.width + column;
            const double longitude = longitudes[column];
            const double lower_longitude = NormalizeLongitude(longitude - 0.05);
            const double upper_longitude = NormalizeLongitude(longitude + 0.05);
            definition.longitude_deg[cell] = longitude;
            definition.latitude_deg[cell] = latitude;
            definition.longitude_bounds_deg[cell] = {lower_longitude, upper_longitude, upper_longitude, lower_longitude};
            definition.latitude_bounds_deg[cell] = {lower_latitude, lower_latitude, upper_latitude, upper_latitude};
            definition.area_m2[cell] = SphericalCellArea(definition.longitude_bounds_deg[cell], definition.latitude_bounds_deg[cell]);
        }
    }
    return MakeGrid(std::move(definition), window);
}

std::shared_ptr<const FireGrid> MakeRaveGrid(const NetcdfFile& file, const GridWindow& window) {
    FireGridDefinition definition;
    definition.grid_id = "RAVE-HrlyEmiss-13km-v2r0";
    definition.nx = window.width;
    definition.ny = window.height;
    definition.crs = "EPSG:4326";
    definition.longitude_convention = FireLongitudeConvention::ZeroTo360;

    const auto centers_lon = file.ReadGrid("grid_lont", window.x_start, window.y_start, window.width, window.height, "grid_yt", "grid_xt");
    const auto centers_lat = file.ReadGrid("grid_latt", window.x_start, window.y_start, window.width, window.height, "grid_yt", "grid_xt");
    const auto corners_lon = file.ReadGrid("grid_lon", window.x_start, window.y_start, window.width + 1, window.height + 1, "grid_y", "grid_x");
    const auto corners_lat = file.ReadGrid("grid_lat", window.x_start, window.y_start, window.width + 1, window.height + 1, "grid_y", "grid_x");
    const std::size_t corner_width = window.width + 1;
    const std::size_t cells = window.width * window.height;
    definition.longitude_deg = centers_lon;
    definition.latitude_deg = centers_lat;
    definition.longitude_bounds_deg.resize(cells);
    definition.latitude_bounds_deg.resize(cells);
    definition.area_m2.resize(cells);
    for (std::size_t row = 0; row < window.height; ++row) {
        for (std::size_t column = 0; column < window.width; ++column) {
            const auto cell = row * window.width + column;
            const auto top_left = row * corner_width + column;
            const auto top_right = top_left + 1;
            const auto bottom_left = (row + 1) * corner_width + column;
            const auto bottom_right = bottom_left + 1;
            definition.longitude_bounds_deg[cell] = {corners_lon[top_left], corners_lon[top_right], corners_lon[bottom_right],
                                                     corners_lon[bottom_left]};
            definition.latitude_bounds_deg[cell] = {corners_lat[top_left], corners_lat[top_right], corners_lat[bottom_right],
                                                    corners_lat[bottom_left]};
            definition.area_m2[cell] = FireGreatCirclePolygonArea(definition.longitude_bounds_deg[cell], definition.latitude_bounds_deg[cell]);
        }
    }
    return MakeGrid(std::move(definition), window);
}

struct IntervalMetadata {
    FireUtcTime start;
    FireUtcTime end;
    FireUtcTime available_at;
};

IntervalMetadata ReadIntervalMetadata(const NetcdfFile& file, std::int64_t expected_duration_seconds) {
    const FireUtcTime start(file.GlobalText("time_coverage_start"));
    const FireUtcTime inclusive_end(file.GlobalText("time_coverage_end"));
    if (inclusive_end.EpochSeconds() < start.EpochSeconds()) {
        throw std::invalid_argument("Fire product '" + file.Path() + "': time_coverage_end precedes time_coverage_start");
    }
    const auto end = FireUtcTime::FromEpochSeconds(inclusive_end.EpochSeconds() + 1);
    if (end.EpochSeconds() - start.EpochSeconds() != expected_duration_seconds) {
        throw std::invalid_argument("Fire product '" + file.Path() + "': time coverage does not match the supported product interval");
    }
    return {start, end, FireUtcTime(file.GlobalText("date_created"))};
}

FireInputIdentity MakeInputIdentity(const NetcdfFile& file, const std::string& product_id, const std::string& product_version,
                                    const std::string& content_hash, const IntervalMetadata& interval, const FireProductDecodeOptions& options,
                                    std::shared_ptr<const FireGrid> grid) {
    if (!options.availability_cutoff) {
        throw std::invalid_argument("Fire product decode requires an explicit availability cutoff timestamp");
    }
    if (options.cutoff_mode != FireCutoffMode::Fixed && options.cutoff_mode != FireCutoffMode::HostSupplied) {
        throw std::invalid_argument("Fire product decode requires a fixed or host-supplied availability cutoff mode");
    }
    return FireInputIdentity({1, product_id, product_version, product_version, std::filesystem::path(file.Path()).filename().string(), content_hash,
                              interval.start, interval.end, interval.available_at, interval.available_at, *options.availability_cutoff,
                              options.cutoff_mode, std::move(grid)});
}

void SetAvailability(FireProductEmissionsIntervalData& data) {
    for (std::size_t species = 0; species < 11; ++species) {
        const auto canonical = static_cast<FireBulkSpecies>(species);
        const bool present = std::find(data.species.begin(), data.species.end(), canonical) != data.species.end();
        data.species_availability.emplace(canonical,
                                          present ? FireProductSpeciesAvailability::Available : FireProductSpeciesAvailability::Unavailable);
    }
}

std::vector<double> ReadRaveField(const NetcdfFile& file, const std::string& name, const std::string& units, const GridWindow& window) {
    const auto variable = file.Variable(name);
    file.RequireDimensions(variable, {"time", "grid_yt", "grid_xt"});
    if (file.TextAttribute(variable, "units") != units) {
        throw std::invalid_argument("RAVE variable '" + name + "' must use units '" + units + "'");
    }
    return file.ReadSpecies(name, window.y_start, window.x_start, window.width, window.height, "time", "grid_yt", "grid_xt");
}

std::vector<double> ReadGbbepxField(const NetcdfFile& file, const std::string& name, const GridWindow& window) {
    const auto variable = file.Variable(name);
    file.RequireDimensions(variable, {"Time", "Latitude", "Longitude"});
    if (file.TextAttribute(variable, "units") != "kg s-1 m-2") {
        throw std::invalid_argument("GBBEPx variable '" + name + "' must use units 'kg s-1 m-2'");
    }
    return file.ReadSpecies(name, window.y_start, window.x_start, window.width, window.height, "Time", "Latitude", "Longitude");
}

void ValidateWindowValues(const std::vector<double>& values, double fill_value, amio_dtype_t variable_type, std::string_view source,
                          std::vector<double>& output, std::vector<bool>& missing) {
    if (values.size() != output.size() || values.size() != missing.size()) {
        throw std::logic_error("Fire product field size does not match the selected grid window");
    }
    for (std::size_t cell = 0; cell < values.size(); ++cell) {
        const double value = values[cell];
        if (IsFillValue(value, fill_value, variable_type)) {
            output[cell] = 0;
            missing[cell] = true;
        } else if (!std::isfinite(value) || value < 0) {
            throw std::invalid_argument("Fire product '" + std::string(source) + "' contains a negative or nonfinite emission value");
        } else {
            output[cell] = value;
        }
    }
}

std::vector<double> ReadRaveDiagnostic(const NetcdfFile& file, const std::string& name, const std::string& units, const GridWindow& window) {
    auto values = ReadRaveField(file, name, units, window);
    const auto variable = file.Variable(name);
    const double fill = file.FillValue(variable);
    const auto variable_type = file.VariableType(variable);
    for (auto& value : values) {
        if (IsFillValue(value, fill, variable_type)) {
            value = 0;
        } else if (!std::isfinite(value) || value < 0) {
            throw std::invalid_argument("RAVE diagnostic '" + name + "' contains a negative or nonfinite value");
        }
    }
    return values;
}

std::vector<double> ReadGbbepxFrp(const NetcdfFile& file, const GridWindow& window) {
    const auto variable = file.Variable("MeanFRP");
    file.RequireDimensions(variable, {"Time", "Latitude", "Longitude"});
    if (file.TextAttribute(variable, "units") != "MW") {
        throw std::invalid_argument("GBBEPx MeanFRP diagnostic must use units 'MW'");
    }
    auto values = file.ReadSpecies("MeanFRP", window.y_start, window.x_start, window.width, window.height, "Time", "Latitude", "Longitude");
    const double fill = file.FillValue(variable);
    const auto variable_type = file.VariableType(variable);
    for (auto& value : values) {
        if (IsFillValue(value, fill, variable_type)) value = 0;
        if (!std::isfinite(value) || value < 0) throw std::invalid_argument("GBBEPx MeanFRP contains a negative or nonfinite value");
    }
    return values;
}

}  // namespace

FireProductEmissionsInterval DecodeRaveProductFile(const std::string& path, const FireProductDecodeOptions& options) {
    if (options.fill_policy != FireProductFillPolicy::Unavailable && options.fill_policy != FireProductFillPolicy::AssumeZero) {
        throw std::invalid_argument("unsupported fire product fill policy");
    }
    NetcdfFile file(path);
    constexpr std::string_view product_id = "RAVE-HrlyEmiss-13km";
    constexpr std::string_view version = "v2r0";
    if (file.GlobalText("PRODUCT_ALGORITHM_VERSION") != version || file.GlobalText("TIME_RANGE") != "1 hour") {
        throw std::invalid_argument("RAVE decoder supports only the v2r0 one-hour product");
    }
    if (file.Dimension("time") != 1 || file.Dimension("grid_yt") + 1 != file.Dimension("grid_y") ||
        file.Dimension("grid_xt") + 1 != file.Dimension("grid_x")) {
        throw std::invalid_argument("RAVE decoder requires one timestep with edge coordinates one larger than cell dimensions");
    }
    if (options.scaling != FireProductScalingKind::Unscaled && options.scaling != FireProductScalingKind::Applied) {
        throw std::invalid_argument("RAVE decoder received an invalid scaling selection");
    }
    const auto window = ResolveWindow(options.window, file.Dimension("grid_xt"), file.Dimension("grid_yt"));
    const auto content_hash = FireFileSha256(path);
    auto grid = MakeRaveGrid(file, window);
    const auto interval = ReadIntervalMetadata(file, 3600);
    auto identity = MakeInputIdentity(file, std::string(product_id), std::string(version), content_hash, interval, options, std::move(grid));

    FireProductIdentity product_identity{std::string(product_id), std::string(version),
                                         options.scaling == FireProductScalingKind::Applied ? "scaled" : "unscaled", std::move(identity)};
    FireProductEmissionsIntervalData data(std::move(product_identity));
    data.fill_policy = options.fill_policy;
    const std::array<std::pair<std::string_view, FireBulkSpecies>, 11> species{{
        {"CO2", FireBulkSpecies::CO2},
        {"CO", FireBulkSpecies::CO},
        {"CH4", FireBulkSpecies::CH4},
        {"PM25", FireBulkSpecies::PM25},
        {"OC", FireBulkSpecies::OC},
        {"BC", FireBulkSpecies::BC},
        {"SO2", FireBulkSpecies::SO2},
        {"TPM", FireBulkSpecies::TPM},
        {"NH3", FireBulkSpecies::NH3},
        {"NOx", FireBulkSpecies::NOX},
        {"VOCs", FireBulkSpecies::VOC},
    }};
    const std::size_t cells = window.width * window.height;
    data.quality_state.assign(cells, FireQualityState::ValidZero);
    data.coverage_fraction.assign(cells, 1.0);
    data.species.reserve(species.size());
    data.source_values.assign(species.size() * cells, 0);
    std::vector<bool> missing_union(cells, false);
    std::vector<bool> missing_intersection(cells, true);
    bool known_zero_sentinel = true;
    for (std::size_t index = 0; index < species.size(); ++index) {
        const std::string base(species[index].first);
        const std::string variable = options.scaling == FireProductScalingKind::Applied ? base + "_scaled" : base;
        const auto values = ReadRaveField(file, variable, "kg", window);
        const auto variable_id = file.Variable(variable);
        const double fill = file.FillValue(variable_id);
        const auto variable_type = file.VariableType(variable_id);
        known_zero_sentinel = known_zero_sentinel && IsFillValue(-1.0, fill, variable_type);
        std::vector<bool> missing(cells, false);
        std::vector<double> output(cells, 0);
        ValidateWindowValues(values, fill, variable_type, variable, output, missing);
        for (std::size_t cell = 0; cell < cells; ++cell) {
            missing_union[cell] = missing_union[cell] || missing[cell];
            missing_intersection[cell] = missing_intersection[cell] && missing[cell];
            data.source_values[index * cells + cell] = output[cell];
            if (output[cell] > 0) data.quality_state[cell] = FireQualityState::Observed;
        }
        data.species.push_back(species[index].second);
        data.quantity_semantics.emplace(species[index].second,
                                        FireProductQuantitySemantics{FireProductQuantityKind::IntervalMass, "kg/cell/interval"});
    }
    for (std::size_t cell = 0; cell < cells; ++cell) {
        if (missing_union[cell] != missing_intersection[cell]) {
            throw std::invalid_argument("RAVE mass species have inconsistent fill coverage; cannot normalize this interval safely");
        }
        if (missing_intersection[cell] && data.quality_state[cell] == FireQualityState::Observed) {
            throw std::invalid_argument("RAVE marks an active emission cell as missing for another mass species");
        }
        if (missing_intersection[cell] && !(options.fill_policy == FireProductFillPolicy::AssumeZero && known_zero_sentinel)) {
            data.quality_state[cell] = FireQualityState::Unavailable;
            data.coverage_fraction[cell] = 0.0;
        }
    }
    data.optional_diagnostics.frp_mw = ReadRaveDiagnostic(file, "FRP_MEAN", "MW", window);
    data.optional_diagnostics.fre_mj = ReadRaveDiagnostic(file, "FRE", "MJ", window);
    if (options.scaling == FireProductScalingKind::Applied) {
        data.scaling_state = {FireProductScalingKind::Applied,
                              FireProfileIdentity{"RAVE-embedded-scaled-variant", std::string(version), content_hash}};
    }
    SetAvailability(data);
    return FireProductEmissionsInterval(std::move(data));
}

FireProductEmissionsInterval DecodeGbbepxProductFile(const std::string& path, const FireProductDecodeOptions& options) {
    if (options.fill_policy != FireProductFillPolicy::Unavailable && options.fill_policy != FireProductFillPolicy::AssumeZero) {
        throw std::invalid_argument("unsupported fire product fill policy");
    }
    NetcdfFile file(path);
    constexpr std::string_view product_id = "GBBEPx-all01GRID";
    const auto version = file.GlobalText("PRODUCT_ALGORITHM_VERSION");
    if ((version != "v4r0" && version != "v5r0") || file.GlobalText("TIME_RANGE") != "day") {
        throw std::invalid_argument("GBBEPx decoder supports only the v4r0 and v5r0 daily products");
    }
    if (options.scaling != FireProductScalingKind::Unscaled) {
        throw std::invalid_argument("GBBEPx does not provide a scaled variant");
    }
    if (file.Dimension("Time") != 1) throw std::invalid_argument("GBBEPx decoder requires exactly one daily timestep per file");
    const auto window = ResolveWindow(options.window, file.Dimension("Longitude"), file.Dimension("Latitude"));
    const auto content_hash = FireFileSha256(path);
    auto grid = MakeGbbepxGrid(file, window, version);
    const auto interval = ReadIntervalMetadata(file, 86400);
    auto identity = MakeInputIdentity(file, std::string(product_id), std::string(version), content_hash, interval, options, std::move(grid));

    FireProductEmissionsIntervalData data({std::string(product_id), std::string(version), "unscaled", std::move(identity)});
    data.fill_policy = options.fill_policy;
    const std::array<std::pair<std::string_view, FireBulkSpecies>, 8> species{{
        {"CO2", FireBulkSpecies::CO2},
        {"CO", FireBulkSpecies::CO},
        {"SO2", FireBulkSpecies::SO2},
        {"OC", FireBulkSpecies::OC},
        {"BC", FireBulkSpecies::BC},
        {"PM2.5", FireBulkSpecies::PM25},
        {"NOx", FireBulkSpecies::NOX},
        {"NH3", FireBulkSpecies::NH3},
    }};
    const std::size_t cells = window.width * window.height;
    data.quality_state.assign(cells, FireQualityState::ValidZero);
    data.coverage_fraction.assign(cells, 1.0);
    data.source_values.assign(species.size() * cells, 0);
    data.species.reserve(species.size());
    std::vector<bool> missing_union(cells, false);
    std::vector<bool> missing_intersection(cells, true);
    bool known_zero_sentinel = true;
    for (std::size_t index = 0; index < species.size(); ++index) {
        const std::string variable(species[index].first);
        const auto values = ReadGbbepxField(file, variable, window);
        const auto variable_id = file.Variable(variable);
        const double fill = file.FillValue(variable_id);
        const auto variable_type = file.VariableType(variable_id);
        known_zero_sentinel = known_zero_sentinel && IsFillValue(0.0, fill, variable_type);
        for (std::size_t cell = 0; cell < cells; ++cell) {
            const double source_value = values[cell];
            const bool missing = IsFillValue(source_value, fill, variable_type);
            missing_union[cell] = missing_union[cell] || missing;
            missing_intersection[cell] = missing_intersection[cell] && missing;
            if (missing) {
                data.source_values[index * cells + cell] = 0;
            } else if (!std::isfinite(source_value) || source_value < 0) {
                throw std::invalid_argument("GBBEPx variable '" + variable + "' contains a negative or nonfinite emission flux");
            } else {
                data.source_values[index * cells + cell] = source_value;
                if (source_value != 0) data.quality_state[cell] = FireQualityState::Observed;
            }
        }
        data.species.push_back(species[index].second);
        data.quantity_semantics.emplace(species[index].second, FireProductQuantitySemantics{FireProductQuantityKind::Flux, "kg m-2 s-1"});
    }
    for (std::size_t cell = 0; cell < cells; ++cell) {
        if (missing_union[cell] != missing_intersection[cell]) {
            throw std::invalid_argument("GBBEPx mass species have inconsistent fill coverage; cannot normalize this interval safely");
        }
        if (missing_intersection[cell] && !(options.fill_policy == FireProductFillPolicy::AssumeZero && known_zero_sentinel)) {
            data.quality_state[cell] = FireQualityState::Unavailable;
            data.coverage_fraction[cell] = 0.0;
        }
    }
    data.optional_diagnostics.frp_mw = ReadGbbepxFrp(file, window);
    SetAvailability(data);
    return FireProductEmissionsInterval(std::move(data));
}

}  // namespace cece
