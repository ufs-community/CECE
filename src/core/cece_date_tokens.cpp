/**
 * @file cece_date_tokens.cpp
 * @brief Expansion of %y4/%m2/%d2/%h2/%n2 date tokens in stream file names.
 */

#include "cece/cece_date_tokens.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string_view>

#include "cece/cece_string_utils.hpp"

namespace cece {

namespace {

struct TokenSpec {
    std::string_view text;
    TokenPeriod period;
};

constexpr std::array<TokenSpec, 5> kTokens{{
    {"%y4", TokenPeriod::Year},
    {"%m2", TokenPeriod::Month},
    {"%d2", TokenPeriod::Day},
    {"%h2", TokenPeriod::Hour},
    {"%n2", TokenPeriod::Minute},
}};

const TokenSpec* token_at(const std::string& pattern, std::size_t pos) {
    for (const auto& spec : kTokens) {
        if (pattern.compare(pos, spec.text.size(), spec.text) == 0) return &spec;
    }
    return nullptr;
}

// Days since 1970-01-01 in the proleptic Gregorian calendar (H. Hinnant's algorithm).
std::int64_t days_from_civil(std::int64_t y, int m, int d) {
    y -= m <= 2 ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void civil_from_days(std::int64_t z, int& y, int& m, int& d) {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    y = static_cast<int>(yoe + era * 400 + (m <= 2 ? 1 : 0));
}

std::int64_t floor_div(std::int64_t a, std::int64_t b) {
    std::int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}

}  // namespace

std::string find_unknown_date_token(const std::string& pattern) {
    for (std::size_t pos = pattern.find('%'); pos != std::string::npos; pos = pattern.find('%', pos + 1)) {
        const TokenSpec* spec = token_at(pattern, pos);
        if (spec == nullptr) return pattern.substr(pos, 3);
        pos += spec->text.size() - 1;
    }
    return {};
}

bool has_date_tokens(const std::string& pattern) {
    return date_token_period(pattern) != TokenPeriod::None;
}

TokenPeriod date_token_period(const std::string& pattern) {
    TokenPeriod finest = TokenPeriod::None;
    for (std::size_t pos = pattern.find('%'); pos != std::string::npos; pos = pattern.find('%', pos + 1)) {
        if (const TokenSpec* spec = token_at(pattern, pos)) {
            if (static_cast<int>(spec->period) > static_cast<int>(finest)) finest = spec->period;
        }
    }
    return finest;
}

std::string expand_date_tokens(const std::string& pattern, const TokenDate& date) {
    std::string out;
    out.reserve(pattern.size());
    char buffer[16];
    for (std::size_t pos = 0; pos < pattern.size();) {
        const TokenSpec* spec = pattern[pos] == '%' ? token_at(pattern, pos) : nullptr;
        if (spec == nullptr) {
            out += pattern[pos++];
            continue;
        }
        switch (spec->period) {
            case TokenPeriod::Year:
                std::snprintf(buffer, sizeof(buffer), "%04d", date.year);
                break;
            case TokenPeriod::Month:
                std::snprintf(buffer, sizeof(buffer), "%02d", date.month);
                break;
            case TokenPeriod::Day:
                std::snprintf(buffer, sizeof(buffer), "%02d", date.day);
                break;
            case TokenPeriod::Hour:
                std::snprintf(buffer, sizeof(buffer), "%02d", date.hour);
                break;
            default:
                std::snprintf(buffer, sizeof(buffer), "%02d", date.minute);
                break;
        }
        out += buffer;
        pos += spec->text.size();
    }
    return out;
}

TokenDate shift_token_period(const TokenDate& date, TokenPeriod period, int n) {
    TokenDate out = date;
    switch (period) {
        case TokenPeriod::None:
            return out;
        case TokenPeriod::Year:
            return TokenDate{date.year + n, 1, 1, 0, 0};
        case TokenPeriod::Month: {
            const std::int64_t months = static_cast<std::int64_t>(date.year) * 12 + (date.month - 1) + n;
            out = TokenDate{static_cast<int>(floor_div(months, 12)), static_cast<int>(months - floor_div(months, 12) * 12) + 1, 1, 0, 0};
            return out;
        }
        default:
            break;
    }
    const std::int64_t step_minutes = period == TokenPeriod::Day ? 1440 : (period == TokenPeriod::Hour ? 60 : 1);
    std::int64_t minutes = days_from_civil(date.year, date.month, date.day) * 1440 + date.hour * 60 + date.minute;
    minutes = floor_div(minutes, step_minutes) * step_minutes + static_cast<std::int64_t>(n) * step_minutes;
    const std::int64_t days = floor_div(minutes, 1440);
    const std::int64_t minute_of_day = minutes - days * 1440;
    civil_from_days(days, out.year, out.month, out.day);
    out.hour = static_cast<int>(minute_of_day / 60);
    out.minute = static_cast<int>(minute_of_day % 60);
    return out;
}

std::string format_token_date(const TokenDate& date) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d", date.year, date.month, date.day, date.hour, date.minute);
    return buffer;
}

void validate_stream_file_pattern(const std::string& pattern, const std::string& taxmode, int yearFirst, int yearLast, int yearAlign,
                                  const std::string& where, bool in_file_list) {
    const std::string unknown = find_unknown_date_token(pattern);
    if (!unknown.empty()) {
        throw std::invalid_argument(where + ": unknown date token '" + unknown + "' in file '" + pattern +
                                    "' (supported tokens: %y4 %m2 %d2 %h2 %n2)");
    }
    if (!has_date_tokens(pattern)) return;
    if (in_file_list) throw std::invalid_argument(where + ": date tokens require a single file string, not a file list");
    const std::string tax = to_lower(taxmode);
    if (tax != "limit" && tax != "extend") {
        throw std::invalid_argument(where + ": taxmode '" + taxmode + "' is not supported with date tokens in file '" + pattern +
                                    "'; use 'limit' (default) or 'extend'");
    }
    if (yearFirst != 0 || yearLast != 0 || yearAlign != 0) {
        throw std::invalid_argument(where + ": yearFirst/yearLast/yearAlign are not supported with date tokens in file '" + pattern +
                                    "'; the file is chosen by the simulation date");
    }
}

}  // namespace cece
