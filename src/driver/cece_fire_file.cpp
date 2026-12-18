// SPDX-License-Identifier: Apache-2.0
#include "cece_fire_file.hpp"

#include <amio/amio.h>
#include <openssl/evp.h>

#include <array>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string_view>

#include "cece/cece_fire_input.hpp"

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
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("Fire SHA256 initialization failed");
    }
    auto update = [&](std::string_view bytes) {
        if (EVP_DigestUpdate(context.get(), bytes.data(), bytes.size()) != 1) throw std::runtime_error("Fire SHA256 update failed");
    };
    StreamFile(path, update);
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &size) != 1 || size != 32) {
        throw std::runtime_error("Fire SHA256 finalization failed");
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (unsigned int i = 0; i < size; ++i) {
        result.push_back(hex[digest[i] >> 4U]);
        result.push_back(hex[digest[i] & 15U]);
    }
    return result;
}

std::string fire_io::ReadTextFile(const std::string& path) {
    std::string result;
    auto append = [&](std::string_view bytes) { result.append(bytes); };
    StreamFile(path, append);
    return result;
}

void FireIntervalProvider::StagePrepared(std::size_t slot, FireBulkInventory inventory, const FireCacheContext& context, const std::string& path) {
    Stage(slot, std::move(inventory), context, FireInputProvider::Prepared, [&] { return FireFileSha256(path); });
}

}  // namespace cece
