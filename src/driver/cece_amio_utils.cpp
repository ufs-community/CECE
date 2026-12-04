#include "cece/cece_amio_utils.hpp"

#include <amio/amio.h>

#include <cstdint>
#include <stdexcept>

#include "cece/cece_grid_detail.hpp"

namespace cece {
namespace detail {

std::size_t amio_dtype_size(amio_dtype_t dtype) {
    switch (dtype) {
        case AMIO_DTYPE_I8:
        case AMIO_DTYPE_U8:
            return 1;
        case AMIO_DTYPE_I16:
        case AMIO_DTYPE_U16:
            return 2;
        case AMIO_DTYPE_F32:
        case AMIO_DTYPE_I32:
        case AMIO_DTYPE_U32:
            return 4;
        case AMIO_DTYPE_F64:
        case AMIO_DTYPE_I64:
        case AMIO_DTYPE_U64:
            return 8;
        default:
            return 0;
    }
}

bool widen_amio_elements(const void* data, amio_dtype_t dtype, std::size_t n, double scale, double offset, std::vector<double>& out) {
    if (data == nullptr) return false;
    out.resize(n);

    auto convert = [&](auto tag) {
        using T = decltype(tag);
        const T* p = static_cast<const T*>(data);
        for (std::size_t k = 0; k < n; ++k) {
            out[k] = static_cast<double>(p[k]) * scale + offset;
        }
    };

    switch (dtype) {
        case AMIO_DTYPE_F32:
            convert(float{});
            return true;
        case AMIO_DTYPE_F64:
            convert(double{});
            return true;
        case AMIO_DTYPE_I8:
            convert(std::int8_t{});
            return true;
        case AMIO_DTYPE_I16:
            convert(std::int16_t{});
            return true;
        case AMIO_DTYPE_I32:
            convert(std::int32_t{});
            return true;
        case AMIO_DTYPE_I64:
            convert(std::int64_t{});
            return true;
        case AMIO_DTYPE_U8:
            convert(std::uint8_t{});
            return true;
        case AMIO_DTYPE_U16:
            convert(std::uint16_t{});
            return true;
        case AMIO_DTYPE_U32:
            convert(std::uint32_t{});
            return true;
        case AMIO_DTYPE_U64:
            convert(std::uint64_t{});
            return true;
        default:
            out.clear();
            return false;
    }
}

void read_cf_packing(amio_dataset_handle dataset, const std::string& var, double& scale, double& offset) {
    scale = 1.0;
    offset = 0.0;
    double value = 0.0;
    if (amio_get_var_attribute_double(dataset, var.c_str(), "scale_factor", &value) == AMIO_OK) scale = value;
    if (amio_get_var_attribute_double(dataset, var.c_str(), "add_offset", &value) == AMIO_OK) offset = value;
}

std::vector<double> read_coordinate_array(amio_dataset_handle dataset, const std::string& name, bool is_radian, bool wrap_lon, int& num_elements) {
    amio_view_handle view = nullptr;
    if (amio_read(dataset, name.c_str(), 0, nullptr, &view) != AMIO_OK) {
        throw std::runtime_error("Failed to read coordinate variable: " + name);
    }

    const void* data = nullptr;
    size_t size = 0;
    if (amio_view_data(view, &data, &size) != AMIO_OK) {
        amio_release_view(view);
        throw std::runtime_error("Failed to retrieve data pointer for coordinate variable: " + name);
    }

    amio_shape_t shape{};
    if (amio_view_shape(view, &shape) != AMIO_OK) {
        amio_release_view(view);
        throw std::runtime_error("Failed to retrieve shape for coordinate variable: " + name);
    }

    int total_pts = 1;
    for (int r = 0; r < shape.rank; ++r) {
        total_pts *= static_cast<int>(shape.extents[r]);
    }
    num_elements = total_pts;

    // Read through the view's declared element type: the payload size alone
    // cannot tell an integer coordinate from a float one.
    amio_dtype_t dtype = AMIO_DTYPE_F64;
    if (amio_view_dtype(view, &dtype) != AMIO_OK) {
        amio_release_view(view);
        throw std::runtime_error("Failed to retrieve element type for coordinate variable: " + name);
    }
    const std::size_t elem_size = cece::detail::amio_dtype_size(dtype);
    if (elem_size == 0 || size < static_cast<std::size_t>(total_pts) * elem_size) {
        amio_release_view(view);
        throw std::runtime_error("Unsupported or truncated payload for coordinate variable: " + name);
    }

    double scale = 1.0;
    double offset = 0.0;
    cece::detail::read_cf_packing(dataset, name, scale, offset);

    std::vector<double> values;
    if (!cece::detail::widen_amio_elements(data, dtype, static_cast<std::size_t>(total_pts), scale, offset, values)) {
        amio_release_view(view);
        throw std::runtime_error("Could not widen element type of coordinate variable: " + name);
    }

    for (int i = 0; i < total_pts; ++i) {
        double val = values[i];
        if (is_radian) {
            val = cece::detail::radians_to_degrees(val);
        }
        if (wrap_lon) {
            val = cece::detail::wrap_longitude(val);
        }
        values[i] = val;
    }

    amio_release_view(view);
    return values;
}

}  // namespace detail
}  // namespace cece
