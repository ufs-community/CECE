#pragma once
#ifndef CECE_AMIO_UTILS_PRIVATE_HPP
#define CECE_AMIO_UTILS_PRIVATE_HPP

namespace cece::detail {
std::vector<double> read_coordinate_array(amio_dataset_handle dataset, const std::string& name, bool is_radian, bool wrap_lon, int& num_elements);
};  // namespace cece::detail

#endif
