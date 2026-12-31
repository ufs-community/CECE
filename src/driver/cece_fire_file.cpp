// SPDX-License-Identifier: Apache-2.0
#include "cece_fire_file.hpp"

#include <amio/amio.h>

#include <exception>
#include <stdexcept>
#include <string_view>

#include "cece/cece_fire_input.hpp"
#include "cece/cece_sha256.hpp"

namespace cece {
namespace {

template <typename Callback>
void StreamFile(const std::string& path, Callback& callback) {
    struct Context {
        Callback& callback;
        std::exception_ptr error;
    } context{callback, nullptr};
    const auto receive = [](const void* bytes, std::size_t size, void* opaque) -> amio_status_t {
        auto& state = *static_cast<Context*>(opaque);
        try {
            state.callback(std::string_view(static_cast<const char*>(bytes), size));
            return AMIO_OK;
        } catch (...) {
            state.error = std::current_exception();
            return AMIO_ERR_BACKEND_FAILURE;
        }
    };
    const auto status = amio_stream_file(path.c_str(), receive, &context);
    if (context.error) std::rethrow_exception(context.error);
    if (status != AMIO_OK) throw std::runtime_error("Cannot read fire file '" + path + "': " + amio_strerror(status));
}

}  // namespace

std::string FireFileSha256(const std::string& path) {
    FireSha256 digest;
    auto update = [&](std::string_view bytes) { digest.Update(bytes); };
    StreamFile(path, update);
    return digest.Finish();
}

std::string fire_io::ReadTextFile(const std::string& path) {
    std::string result;
    auto append = [&](std::string_view bytes) { result.append(bytes); };
    StreamFile(path, append);
    return result;
}

}  // namespace cece
