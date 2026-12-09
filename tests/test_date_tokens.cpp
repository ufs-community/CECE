/**
 * @file test_date_tokens.cpp
 * @brief Date tokens (%y4 %m2 %d2 %h2 %n2) in cece_data stream file names.
 */

#include <gtest/gtest.h>

#include <conf/conf.hpp>
#include <stdexcept>
#include <string>

#include "cece/cece_config_validator.hpp"
#include "cece/cece_date_tokens.hpp"

namespace cece {
namespace {

TEST(DateTokens, ExpandsEveryTokenZeroPadded) {
    const TokenDate date{2019, 3, 7, 6, 5};
    EXPECT_EQ(expand_date_tokens("CEDS/%y4/CEDS.%y4.emis.%y4%m2%d2.nc", date), "CEDS/2019/CEDS.2019.emis.20190307.nc");
    EXPECT_EQ(expand_date_tokens("f_%h2%n2.nc", date), "f_0605.nc");
    EXPECT_EQ(expand_date_tokens("plain.nc", date), "plain.nc");
}

TEST(DateTokens, FinestTokenSetsThePeriod) {
    EXPECT_EQ(date_token_period("plain.nc"), TokenPeriod::None);
    EXPECT_EQ(date_token_period("x_%y4.nc"), TokenPeriod::Year);
    EXPECT_EQ(date_token_period("x_%y4%m2.nc"), TokenPeriod::Month);
    EXPECT_EQ(date_token_period("%d2/x_%y4%m2.nc"), TokenPeriod::Day);
    EXPECT_EQ(date_token_period("x_%y4%m2%d2%h2.nc"), TokenPeriod::Hour);
    EXPECT_EQ(date_token_period("x_%n2.nc"), TokenPeriod::Minute);
    EXPECT_TRUE(has_date_tokens("x_%m2.nc"));
    EXPECT_FALSE(has_date_tokens("x_%%.nc"));
}

TEST(DateTokens, FindsTheFirstUnknownToken) {
    EXPECT_EQ(find_unknown_date_token("x_%y4%m2%d2.nc"), "");
    EXPECT_EQ(find_unknown_date_token("x_%Y%m%d.nc"), "%Y%");
    EXPECT_EQ(find_unknown_date_token("x_%y4%D2.nc"), "%D2");
    EXPECT_EQ(find_unknown_date_token("x_%"), "%");
}

TEST(DateTokens, ShiftsAcrossCalendarBoundaries) {
    auto shifted = [](TokenDate date, TokenPeriod period, int n) { return format_token_date(shift_token_period(date, period, n)); };
    EXPECT_EQ(shifted({2020, 3, 1, 6, 0}, TokenPeriod::Day, -1), "2020-02-29T00:00");
    EXPECT_EQ(shifted({2019, 12, 31, 23, 59}, TokenPeriod::Day, 1), "2020-01-01T00:00");
    EXPECT_EQ(shifted({2019, 1, 31, 0, 0}, TokenPeriod::Month, -1), "2018-12-01T00:00");
    EXPECT_EQ(shifted({2019, 12, 15, 0, 0}, TokenPeriod::Month, 1), "2020-01-01T00:00");
    EXPECT_EQ(shifted({2019, 6, 15, 0, 0}, TokenPeriod::Year, 1), "2020-01-01T00:00");
    EXPECT_EQ(shifted({2019, 3, 22, 0, 30}, TokenPeriod::Hour, -1), "2019-03-21T23:00");
    EXPECT_EQ(shifted({2019, 3, 21, 23, 59}, TokenPeriod::Minute, 1), "2019-03-22T00:00");
    EXPECT_EQ(shifted({2019, 3, 21, 18, 0}, TokenPeriod::Day, 0), "2019-03-21T00:00");
}

TEST(DateTokens, ValidatesTemplatedStreamOptions) {
    EXPECT_NO_THROW(validate_stream_file_pattern("x_%y4%m2%d2.nc", "limit", 0, 0, 0, "stream"));
    EXPECT_NO_THROW(validate_stream_file_pattern("x_%y4%m2%d2.nc", "EXTEND", 0, 0, 0, "stream"));
    // Options are unconstrained without tokens.
    EXPECT_NO_THROW(validate_stream_file_pattern("x.nc", "cycle", 2000, 2010, 2020, "stream"));

    try {
        validate_stream_file_pattern("x_%y4%q2.nc", "limit", 0, 0, 0, "cece_data stream 'SO2'");
        FAIL() << "expected an unknown-token error";
    } catch (const std::invalid_argument& error) {
        EXPECT_NE(std::string(error.what()).find("cece_data stream 'SO2': unknown date token '%q2'"), std::string::npos) << error.what();
    }
    EXPECT_THROW(validate_stream_file_pattern("x_%y4.nc", "cycle", 0, 0, 0, "stream"), std::invalid_argument);
    EXPECT_THROW(validate_stream_file_pattern("x_%y4.nc", "limit", 0, 0, 2019, "stream"), std::invalid_argument);
}

TEST(DateTokens, ConfigValidatorReportsInvalidScalarPatterns) {
    const auto config = conf::Config::from_string(
        "species: [{name: so2}]\n"
        "cece_data:\n"
        "  streams:\n"
        "    - file: daily_%y4%m2%d2.nc\n"
        "    - file: fixed.nc\n"
        "      taxmode: cycle\n"
        "    - file: daily_%q2.nc\n"
        "    - file: daily_%d2.nc\n"
        "      taxmode: cycle\n"
        "    - file: daily_%y4.nc\n"
        "      yearAlign: 2019\n"
        "    - file: [fixed.nc]\n"
        "    - file: [daily_%d2.nc]\n"
        "    - file: [fixed.nc, daily_%y4.nc]\n");
    const auto result = ConfigValidator::ValidateConfig(config.root());
    EXPECT_FALSE(result.IsValid());
    ASSERT_EQ(result.errors.size(), 5u);
    EXPECT_EQ(result.errors[0].field, "cece_data.streams[2].file");
    EXPECT_NE(result.errors[0].message.find("unknown date token '%q2'"), std::string::npos);
    EXPECT_EQ(result.errors[1].field, "cece_data.streams[3].file");
    EXPECT_NE(result.errors[1].message.find("taxmode 'cycle'"), std::string::npos);
    EXPECT_EQ(result.errors[2].field, "cece_data.streams[4].file");
    EXPECT_NE(result.errors[2].message.find("yearFirst/yearLast/yearAlign"), std::string::npos);
    EXPECT_EQ(result.errors[3].field, "cece_data.streams[6].file[0]");
    EXPECT_NE(result.errors[3].message.find("not a file list"), std::string::npos);
    EXPECT_EQ(result.errors[4].field, "cece_data.streams[7].file[1]");
    EXPECT_NE(result.errors[4].message.find("not a file list"), std::string::npos);
}

}  // namespace
}  // namespace cece
