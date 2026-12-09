#ifndef CECE_DATE_TOKENS_HPP
#define CECE_DATE_TOKENS_HPP

/**
 * @file cece_date_tokens.hpp
 * @brief Date tokens in cece_data stream file names.
 *
 * A stream `file` may name a date-split inventory with the CATChem / MAPL
 * ExtData tokens `%y4` (year), `%m2` (month), `%d2` (day), `%h2` (hour) and
 * `%n2` (minute), e.g. `qfed2.emis_so2.006.%y4%m2%d2.nc4`. The finest token in
 * a pattern sets its period: the span of simulation time one expanded file
 * covers.
 */

#include <string>

namespace cece {

/// Calendar fields a pattern is expanded from (Gregorian).
struct TokenDate {
    int year = 0;
    int month = 1;   ///< 1-12
    int day = 1;     ///< 1-31
    int hour = 0;    ///< 0-23
    int minute = 0;  ///< 0-59
};

/// Span covered by one file of a pattern, from its finest token.
enum class TokenPeriod { None, Year, Month, Day, Hour, Minute };

/// The first `%` sequence in @p pattern that is not a supported token, or ""
/// when every `%` starts one.
std::string find_unknown_date_token(const std::string& pattern);

/// True when @p pattern contains at least one supported token.
bool has_date_tokens(const std::string& pattern);

/// The finest token in @p pattern; None when it has no tokens.
TokenPeriod date_token_period(const std::string& pattern);

/// Replace every token in @p pattern with the zero-padded field of @p date.
std::string expand_date_tokens(const std::string& pattern, const TokenDate& date);

/// @p date moved by @p n periods. Fields finer than @p period are reset to
/// their first value, so the result names the start of the shifted period.
TokenDate shift_token_period(const TokenDate& date, TokenPeriod period, int n);

/// ISO 8601 rendering (YYYY-MM-DDTHH:MM) for diagnostics.
std::string format_token_date(const TokenDate& date);

/**
 * @brief Validate a stream's file pattern and the options it constrains.
 *
 * Throws std::invalid_argument naming an unknown token. For a templated
 * pattern the files are chosen by simulation date, so @p taxmode must be
 * "limit" or "extend" and yearFirst/yearLast/yearAlign must be zero: cycling
 * or realigning years needs knowledge of which files exist, which is not
 * supported yet. @p where prefixes every message.
 */
void validate_stream_file_pattern(const std::string& pattern, const std::string& taxmode, int yearFirst, int yearLast, int yearAlign,
                                  const std::string& where, bool in_file_list = false);

/// taxmode a templated stream uses when the configuration does not set one.
inline constexpr const char* kTemplatedDefaultTaxmode = "limit";

}  // namespace cece

#endif  // CECE_DATE_TOKENS_HPP
