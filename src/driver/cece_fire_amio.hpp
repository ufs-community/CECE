// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <amio/amio.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <logs/logger.hpp>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cece/cece_amio_utils.hpp"

namespace cece::fire_io {

inline void Check(amio_status_t status, const std::string& context) {
    if (status != AMIO_OK) throw std::runtime_error(context + ": " + amio_strerror(status));
}

inline void LogCleanupFailure(std::string_view operation, std::string_view path, amio_status_t status) noexcept {
    logs::Logger logger;
    try {
        logger.log(logs::Severity_Level::ERROR,
                   "AMIO " + std::string(operation) + " failed for '" + std::string(path) + "': " + amio_strerror(status));
    } catch (const std::exception&) {
        logger.log(logs::Severity_Level::ERROR, "AMIO cleanup failure; unable to format details");
        logger.log(logs::Severity_Level::ERROR, amio_strerror(status));
    }
}

class Input {
   public:
    explicit Input(std::string path) : path_(std::move(path)) {
        std::ostringstream manifest;
        manifest << "backend: netcdf4\n"
                 << "path: \"" << detail::escape_yaml_double_quoted(path_) << "\"\n"
                 << "serial_io: true\n"
                 << "worker_pool:\n  threads: 0\n"
                 << "staging_pool:\n  buffer_count: 1\n  max_buffer_count: 1\n  buffer_capacity_bytes: " << kStagingBytes << '\n';
        const auto text = manifest.str();
        Check(amio_init_from_string(text.c_str(), "yaml", &core_), "initializing AMIO for '" + path_ + "'");
        const auto status = amio_open_dataset_from_string(core_, text.c_str(), "yaml", AMIO_MODE_READ, &dataset_);
        if (status != AMIO_OK) {
            const auto cleanup = amio_finalize(core_);
            core_ = nullptr;
            if (cleanup != AMIO_OK) LogCleanupFailure("finalize", path_, cleanup);
            Check(status, "opening fire input '" + path_ + "'");
        }
    }

    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;
    ~Input() {
        if (dataset_) {
            const auto status = amio_close_dataset(dataset_);
            if (status != AMIO_OK) LogCleanupFailure("close", path_, status);
        }
        if (core_) {
            const auto status = amio_finalize(core_);
            if (status != AMIO_OK) LogCleanupFailure("finalize", path_, status);
        }
    }

    const std::string& Path() const {
        return path_;
    }

    std::string Variable(std::string_view name) const {
        std::string variable(name);
        std::size_t rank = 0;
        const auto status = amio_get_variable_rank(dataset_, variable.c_str(), &rank);
        if (status == AMIO_ERR_BACKEND_FAILURE) {
            throw std::invalid_argument("cannot find variable '" + variable + "' in '" + path_ + "': " + amio_strerror(status));
        }
        Check(status, "finding variable '" + variable + "' in '" + path_ + "'");
        return variable;
    }

    std::size_t Dimension(std::string_view name) const {
        const std::string key(name);
        std::int64_t length = 0;
        Check(amio_get_dimension_length(dataset_, key.c_str(), &length), "reading dimension '" + key + "' in '" + path_ + "'");
        if (length < 0 || static_cast<std::uint64_t>(length) > std::numeric_limits<std::size_t>::max()) {
            throw std::invalid_argument("invalid fire input dimension '" + key + "' in '" + path_ + "'");
        }
        return static_cast<std::size_t>(length);
    }

    std::vector<std::size_t> RequireDimensions(const std::string& variable, const std::vector<std::string>& expected) const {
        std::size_t rank = 0;
        Check(amio_get_variable_rank(dataset_, variable.c_str(), &rank), "reading dimensions of '" + variable + "' in '" + path_ + "'");
        if (rank != expected.size() || rank > AMIO_MAX_RANK) {
            throw std::invalid_argument("invalid dimension rank for '" + variable + "' in '" + path_ + "'");
        }
        std::vector<std::size_t> extents;
        for (std::size_t i = 0; i < rank; ++i) {
            std::size_t length = 0;
            std::int64_t extent = 0;
            Check(amio_get_variable_dimension(dataset_, variable.c_str(), i, nullptr, 0, &length, &extent),
                  "reading dimension name for '" + variable + "'");
            std::vector<char> name(length + 1);
            Check(amio_get_variable_dimension(dataset_, variable.c_str(), i, name.data(), name.size(), &length, &extent),
                  "reading dimension name for '" + variable + "'");
            if (expected[i] != name.data() || extent < 0 || static_cast<std::uint64_t>(extent) > std::numeric_limits<std::size_t>::max()) {
                throw std::invalid_argument("incorrect dimension for '" + variable + "' in '" + path_ + "'");
            }
            extents.push_back(static_cast<std::size_t>(extent));
        }
        return extents;
    }

    std::string GlobalText(std::string_view name) const {
        return TextAttribute({}, name);
    }

    std::string TextAttribute(const std::string& variable, std::string_view name) const {
        const std::string key(name);
        amio_stored_attribute_type_t type{};
        std::size_t count = 0;
        Check(amio_get_attribute_info(dataset_, variable.c_str(), key.c_str(), &type, &count), "reading attribute '" + key + "' in '" + path_ + "'");
        if (type != AMIO_ATTR_TEXT) throw std::invalid_argument("attribute '" + key + "' must be text in '" + path_ + "'");
        if (count == 0) return {};
        std::size_t length = 0;
        Check(amio_get_var_attribute_text(dataset_, variable.c_str(), key.c_str(), nullptr, 0, &length), "reading attribute length");
        std::vector<char> value(length + 1);
        Check(amio_get_var_attribute_text(dataset_, variable.c_str(), key.c_str(), value.data(), value.size(), &length),
              "reading attribute '" + key + "'");
        std::string result(value.data(), length);
        while (!result.empty() && result.back() == '\0') result.pop_back();
        return result;
    }

    double NumericAttribute(const std::string& variable, std::string_view name) const {
        const std::string key(name);
        amio_stored_attribute_type_t type{};
        std::size_t count = 0;
        Check(amio_get_attribute_info(dataset_, variable.c_str(), key.c_str(), &type, &count), "reading attribute '" + key + "' in '" + path_ + "'");
        if (type == AMIO_ATTR_TEXT || type == AMIO_ATTR_STRING || count != 1) {
            throw std::invalid_argument("attribute '" + key + "' must be a scalar number in '" + path_ + "'");
        }
        double value = 0;
        Check(amio_get_var_attribute_double(dataset_, variable.c_str(), key.c_str(), &value), "reading attribute '" + key + "'");
        return value;
    }

    double FillValue(const std::string& variable) const {
        amio_stored_attribute_type_t type{};
        std::size_t count = 0;
        const auto status = amio_get_attribute_info(dataset_, variable.c_str(), "_FillValue", &type, &count);
        if (status == AMIO_ERR_BACKEND_FAILURE) {
            throw std::invalid_argument("missing _FillValue for '" + variable + "' in '" + path_ + "': " + amio_strerror(status));
        }
        Check(status, "reading _FillValue for '" + variable + "'");
        const auto value = NumericAttribute(variable, "_FillValue");
        if (std::isinf(value)) throw std::invalid_argument("infinite _FillValue in '" + path_ + "'");
        return value;
    }

    std::vector<double> ReadVector(std::string_view name, std::size_t start, std::size_t count, std::string_view dimension) const {
        return Read(std::string(name), {start}, {count}, {std::string(dimension)});
    }

    std::vector<double> ReadGrid(std::string_view name, std::size_t x_start, std::size_t y_start, std::size_t width, std::size_t height,
                                 std::string_view y_dimension, std::string_view x_dimension) const {
        return Read(std::string(name), {y_start, x_start}, {height, width}, {std::string(y_dimension), std::string(x_dimension)});
    }

    std::vector<double> ReadSpecies(std::string_view name, std::size_t y_start, std::size_t x_start, std::size_t width, std::size_t height,
                                    std::string_view time_dimension, std::string_view y_dimension, std::string_view x_dimension) const {
        return Read(std::string(name), {0, y_start, x_start}, {1, height, width},
                    {std::string(time_dimension), std::string(y_dimension), std::string(x_dimension)});
    }

    std::vector<double> Read(const std::string& variable, const std::vector<std::size_t>& start, const std::vector<std::size_t>& count,
                             const std::vector<std::string>& axes) const {
        const auto dimensions = RequireDimensions(variable, axes);
        if (start.size() != dimensions.size() || count.size() != dimensions.size()) {
            throw std::logic_error("inconsistent fire input selection");
        }
        std::size_t total = 1;
        for (std::size_t i = 0; i < count.size(); ++i) {
            if (count[i] == 0 || start[i] > dimensions[i] || count[i] > dimensions[i] - start[i] ||
                total > std::numeric_limits<std::size_t>::max() / count[i]) {
                throw std::invalid_argument("invalid fire input selection for '" + variable + "' in '" + path_ + "'");
            }
            total *= count[i];
        }
        amio_shape_t shape{};
        std::int64_t timesteps = 0;
        Check(amio_describe(dataset_, variable.c_str(), &shape, &timesteps), "describing '" + variable + "'");
        if (shape.rank < 1 || shape.rank > AMIO_MAX_RANK) {
            throw std::invalid_argument("unsupported fire input rank for '" + variable + "'");
        }
        const bool time_axis = dimensions.size() == static_cast<std::size_t>(shape.rank) + 1;
        if ((!time_axis && dimensions.size() != static_cast<std::size_t>(shape.rank)) ||
            (time_axis && (timesteps <= 0 || count[0] != 1 || start[0] >= static_cast<std::size_t>(timesteps)))) {
            throw std::invalid_argument("unsupported fire input time dimension for '" + variable + "'");
        }
        const std::size_t first = time_axis ? 1 : 0;
        std::vector<double> output(total);
        std::vector<std::size_t> tile(shape.rank), offset(shape.rank, 0), strides(shape.rank, 1);
        std::size_t capacity = kStagingBytes / sizeof(double);
        for (int i = shape.rank - 1; i >= 0; --i) {
            tile[i] = std::min(count[first + i], capacity);
            capacity /= tile[i];
            if (i > 0) strides[i - 1] = strides[i] * count[first + i];
        }
        for (;;) {
            amio_bbox_t box{};
            box.rank = shape.rank;
            std::size_t elements = 1;
            for (int i = 0; i < shape.rank; ++i) {
                box.offsets[i] = static_cast<std::int64_t>(start[first + i] + offset[i]);
                box.extents[i] = static_cast<std::int64_t>(std::min(tile[i], count[first + i] - offset[i]));
                box.strides[i] = 1;
                elements *= static_cast<std::size_t>(box.extents[i]);
            }
            amio_view_handle view = nullptr;
            Check(amio_read(dataset_, variable.c_str(), time_axis ? static_cast<std::int64_t>(start[0]) : 0, &box, &view),
                  "reading '" + variable + "' in '" + path_ + "'");
            const void* data = nullptr;
            std::size_t bytes = 0;
            amio_dtype_t dtype{};
            amio_shape_t actual_shape{};
            const auto data_status = amio_view_data(view, &data, &bytes);
            const auto dtype_status = amio_view_dtype(view, &dtype);
            const auto shape_status = amio_view_shape(view, &actual_shape);
            std::vector<double> values;
            const auto element_size = detail::amio_dtype_size(dtype);
            bool valid = data_status == AMIO_OK && dtype_status == AMIO_OK && shape_status == AMIO_OK && actual_shape.rank == box.rank &&
                         element_size != 0 && bytes == elements * element_size;
            for (int i = 0; valid && i < box.rank; ++i) valid = actual_shape.extents[i] == box.extents[i];
            valid = valid && detail::widen_amio_elements(data, dtype, elements, 1, 0, values);
            const auto release_status = amio_release_view(view);
            Check(release_status, "releasing AMIO view for '" + variable + "'");
            if (!valid) throw std::runtime_error("invalid AMIO view for '" + variable + "' in '" + path_ + "'");
            types_[variable] = dtype;
            for (std::size_t index = 0; index < elements; ++index) {
                std::size_t remainder = index, destination = 0;
                for (int i = shape.rank - 1; i >= 0; --i) {
                    const auto width = static_cast<std::size_t>(box.extents[i]);
                    destination += (offset[i] + remainder % width) * strides[i];
                    remainder /= width;
                }
                output[destination] = values[index];
            }
            int i = shape.rank - 1;
            for (; i >= 0; --i) {
                offset[i] += tile[i];
                if (offset[i] < count[first + i]) break;
                offset[i] = 0;
            }
            if (i < 0) break;
        }
        return output;
    }

    amio_dtype_t VariableType(const std::string& variable) const {
        return types_.at(variable);
    }

   private:
    static constexpr int kStagingBytes = 16 * 1024 * 1024;
    std::string path_;
    amio_core_handle core_ = nullptr;
    amio_dataset_handle dataset_ = nullptr;
    mutable std::map<std::string, amio_dtype_t> types_;
};

}  // namespace cece::fire_io
