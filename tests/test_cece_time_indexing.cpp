/**
 * @file test_cece_time_indexing.cpp
 * @brief Tests for resolving a simulation date-time to file record indices.
 *
 * Covers the cece::detail helpers behind data stream time indexing, one suite
 * per function under test:
 *   - CeceCadenceArithmetic: bracket_from_cadence, the arithmetic fallback
 *   - CeceAxisDecode:        bracket_from_coords, the decoded time-axis path
 *   - CeceFindBracket:       find_bracket, the primitive both paths delegate to
 *   - CeceSimDateTime:       parse_sim_datetime
 *   - CeceCycleYearAlignment and CeceStreamConfigValidation cut across these
 *
 * CF units parsing is covered by test_cece_calendar.cpp and view widening by
 * test_cece_amio_utils.cpp; both are used here to build decode-path fixtures.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <tick/tick.hpp>
#include <vector>

#include "cece/cece_amio_utils.hpp"
#include "cece/cece_calendar.hpp"
#include "cece/cece_time_indexing.hpp"

namespace cece {

namespace {

// 48 hourly records covering 2000-01-01T00 .. 2000-01-02T23.
std::vector<double> two_day_hourly_axis() {
    std::vector<double> raw(48);
    for (int k = 0; k < 48; ++k) raw[k] = static_cast<double>(k);
    return raw;
}

constexpr const char* kTwoDayHourlyUnits = "hours since 2000-01-01 00:00:00";

}  // namespace

TEST(CeceCadenceArithmetic, HourlyCadence) {
    using namespace cece::detail;

    // Hourly cadence selects the hour-of-day profile record (0-23).
    SimDateTime dt_05 = parse_sim_datetime("2026-01-01T05:00:00");
    EXPECT_TRUE(dt_05.valid);
    EXPECT_EQ(dt_05.hour, 5);
    RecordBracket br_05 = bracket_from_cadence("hourly", "nearest", dt_05, 24);
    EXPECT_TRUE(br_05.valid);
    EXPECT_EQ(br_05.i0, 5);
    EXPECT_EQ(br_05.i1, 5);
    EXPECT_DOUBLE_EQ(br_05.weight, 0.0);

    // Last hour of the day -> record 23.
    SimDateTime dt_23 = parse_sim_datetime("2026-01-01T23:00:00");
    RecordBracket br_23 = bracket_from_cadence("hourly", "nearest", dt_23, 24);
    EXPECT_TRUE(br_23.valid);
    EXPECT_EQ(br_23.i0, 23);
    EXPECT_EQ(br_23.i1, 23);

    // Hourly cadence supports cyclic linear interpolation within the day.
    // Records are left-labelled, so 05:00 sits midway between the 04:00 and
    // 05:00 record centres (04:30 and 05:30).
    RecordBracket br_lin = bracket_from_cadence("hourly", "linear", dt_05, 24);
    EXPECT_TRUE(br_lin.valid);
    EXPECT_EQ(br_lin.i0, 4);
    EXPECT_EQ(br_lin.i1, 5);
    EXPECT_DOUBLE_EQ(br_lin.weight, 0.5);

    // Midnight brackets across the seam, pairing the last record with the first.
    RecordBracket br_wrap = bracket_from_cadence("hourly", "linear", parse_sim_datetime("2026-01-01T00:00:00"), 24);
    EXPECT_TRUE(br_wrap.valid);
    EXPECT_EQ(br_wrap.i0, 23);
    EXPECT_EQ(br_wrap.i1, 0);
    EXPECT_DOUBLE_EQ(br_wrap.weight, 0.5);

    // A 24-hour profile stored with fewer records is malformed. Nearest clamps
    // to the last one; note the linear path wraps modulo nrec instead.
    RecordBracket br_clamp = bracket_from_cadence("hourly", "nearest", dt_23, 12);
    EXPECT_TRUE(br_clamp.valid);
    EXPECT_EQ(br_clamp.i0, 11);
    EXPECT_EQ(br_clamp.i1, 11);
}

TEST(CeceCadenceArithmetic, DailyCadenceNearest) {
    using namespace cece::detail;

    // 2026-01-01 -> day_of_year = 1 -> record index 0
    SimDateTime dt_jan1 = parse_sim_datetime("2026-01-01T00:00:00");
    EXPECT_TRUE(dt_jan1.valid);
    EXPECT_EQ(dt_jan1.day_of_year, 1);
    RecordBracket br_jan1 = bracket_from_cadence("daily", "nearest", dt_jan1, 365);
    EXPECT_TRUE(br_jan1.valid);
    EXPECT_EQ(br_jan1.i0, 0);
    EXPECT_EQ(br_jan1.i1, 0);

    // 2026-12-31 -> day_of_year = 365 -> record index 364
    SimDateTime dt_dec31 = parse_sim_datetime("2026-12-31T00:00:00");
    EXPECT_TRUE(dt_dec31.valid);
    EXPECT_EQ(dt_dec31.day_of_year, 365);
    RecordBracket br_dec31 = bracket_from_cadence("daily", "nearest", dt_dec31, 365);
    EXPECT_TRUE(br_dec31.valid);
    EXPECT_EQ(br_dec31.i0, 364);
    EXPECT_EQ(br_dec31.i1, 364);

    // Leap year: 2024-12-31 -> day_of_year = 366 -> record index 365
    SimDateTime dt_leap = parse_sim_datetime("2024-12-31T00:00:00");
    EXPECT_TRUE(dt_leap.valid);
    EXPECT_EQ(dt_leap.day_of_year, 366);
    RecordBracket br_leap = bracket_from_cadence("daily", "nearest", dt_leap, 366);
    EXPECT_TRUE(br_leap.valid);
    EXPECT_EQ(br_leap.i0, 365);
    EXPECT_EQ(br_leap.i1, 365);
}

TEST(CeceCadenceArithmetic, DailyCadenceLinear) {
    using namespace cece::detail;

    // Single-year daily file (365 records). Mid-day convention: hour-of-day
    // weights interpolation between consecutive daily records.
    // 2026-06-15 -> day_of_year = 166 -> abs_day = 165.
    SimDateTime dt_noon = parse_sim_datetime("2026-06-15T12:00:00");
    EXPECT_EQ(dt_noon.day_of_year, 166);
    RecordBracket br_noon = bracket_from_cadence("daily", "linear", dt_noon, 365);
    EXPECT_TRUE(br_noon.valid);
    EXPECT_EQ(br_noon.i0, 165);
    EXPECT_EQ(br_noon.i1, 166);
    EXPECT_NEAR(br_noon.weight, 0.0, 1e-9);

    // Midnight -> frac = 0 -> halfway between the previous day and today.
    SimDateTime dt_mid = parse_sim_datetime("2026-06-15T00:00:00");
    RecordBracket br_mid = bracket_from_cadence("daily", "linear", dt_mid, 365);
    EXPECT_TRUE(br_mid.valid);
    EXPECT_EQ(br_mid.i0, 164);
    EXPECT_EQ(br_mid.i1, 165);
    EXPECT_NEAR(br_mid.weight, 0.5, 1e-9);

    // 18:00 -> frac = 0.75 -> quarter of the way from today to tomorrow.
    SimDateTime dt_eve = parse_sim_datetime("2026-06-15T18:00:00");
    RecordBracket br_eve = bracket_from_cadence("daily", "linear", dt_eve, 365);
    EXPECT_TRUE(br_eve.valid);
    EXPECT_EQ(br_eve.i0, 165);
    EXPECT_EQ(br_eve.i1, 166);
    EXPECT_NEAR(br_eve.weight, 0.25, 1e-9);
}

TEST(CeceCadenceArithmetic, DailyCadenceLeapYearNormalization) {
    using namespace cece::detail;

    // A 365-record daily climatology has no leap-day record, so every date
    // after Feb 28 of a leap simulation year must shift back one to keep
    // pointing at its own calendar day.

    // Feb 28 is unaffected either way (day_of_year 59 -> record 58).
    EXPECT_EQ(bracket_from_cadence("daily", "nearest", parse_sim_datetime("2024-02-28T00:00:00"), 365).i0, 58);
    EXPECT_EQ(bracket_from_cadence("daily", "nearest", parse_sim_datetime("2026-02-28T00:00:00"), 365).i0, 58);

    // Policy: Feb 29 reuses the Feb 28 record rather than consuming Mar 1's.
    EXPECT_EQ(bracket_from_cadence("daily", "nearest", parse_sim_datetime("2024-02-29T00:00:00"), 365).i0, 58);

    // Dates after the leap day line up with the same record as in a non-leap
    // year. Without normalisation the leap year is one record ahead all the way
    // to December.
    for (const char* mmdd : {"03-01", "07-04", "10-15", "12-31"}) {
        const std::string leap = std::string("2024-") + mmdd + "T00:00:00";
        const std::string plain = std::string("2026-") + mmdd + "T00:00:00";
        const RecordBracket br_leap = bracket_from_cadence("daily", "nearest", parse_sim_datetime(leap), 365);
        const RecordBracket br_plain = bracket_from_cadence("daily", "nearest", parse_sim_datetime(plain), 365);
        ASSERT_TRUE(br_leap.valid) << leap;
        ASSERT_TRUE(br_plain.valid) << plain;
        EXPECT_EQ(br_leap.i0, br_plain.i0) << mmdd;
    }

    // Mar 1 is record 59 in both years (Jan 0-30, Feb 31-58, Mar 1 -> 59).
    EXPECT_EQ(bracket_from_cadence("daily", "nearest", parse_sim_datetime("2024-03-01T00:00:00"), 365).i0, 59);

    // The normalisation happens before the nearest/linear split, so the linear
    // path agrees on the record it interpolates from.
    const RecordBracket lin = bracket_from_cadence("daily", "linear", parse_sim_datetime("2024-03-01T12:00:00"), 365);
    ASSERT_TRUE(lin.valid);
    EXPECT_EQ(lin.i0, 59);
    EXPECT_EQ(lin.i1, 60);
    EXPECT_NEAR(lin.weight, 0.0, 1e-9);
}

TEST(CeceCadenceArithmetic, DailyCadenceLeapAwareClimatologyInNonLeapYear) {
    using namespace cece::detail;

    // The mirror case: a 366-record climatology carries a Feb 29 record that a
    // non-leap simulation year has to skip.
    EXPECT_EQ(bracket_from_cadence("daily", "nearest", parse_sim_datetime("2026-02-28T00:00:00"), 366).i0, 58);
    EXPECT_EQ(bracket_from_cadence("daily", "nearest", parse_sim_datetime("2026-03-01T00:00:00"), 366).i0, 60);
    EXPECT_EQ(bracket_from_cadence("daily", "nearest", parse_sim_datetime("2026-12-31T00:00:00"), 366).i0, 365);

    // A leap year uses the same file with no shift at all.
    EXPECT_EQ(bracket_from_cadence("daily", "nearest", parse_sim_datetime("2024-02-29T00:00:00"), 366).i0, 59);
    EXPECT_EQ(bracket_from_cadence("daily", "nearest", parse_sim_datetime("2024-03-01T00:00:00"), 366).i0, 60);
    EXPECT_EQ(bracket_from_cadence("daily", "nearest", parse_sim_datetime("2024-12-31T00:00:00"), 366).i0, 365);
}

TEST(CeceCadenceArithmetic, DailyCadenceLinearLeapYearOverflow) {
    using namespace cece::detail;

    // A 365-record daily climatology used during a leap simulation year.
    // Dec 31 2024 has day_of_year = 366; the leap normalisation brings it back
    // to the final record instead of overflowing past the end of the file.
    SimDateTime dt_noon = parse_sim_datetime("2024-12-31T12:00:00");
    EXPECT_EQ(dt_noon.day_of_year, 366);

    // Nearest resolves to the final record (364) of the 365-record file.
    RecordBracket br_near = bracket_from_cadence("daily", "nearest", dt_noon, 365);
    EXPECT_TRUE(br_near.valid);
    EXPECT_EQ(br_near.i0, 364);
    EXPECT_EQ(br_near.i1, 364);

    // Linear normalises the same way, then applies the mid-day convention. At
    // noon (frac = 0.5) the weight is 0 -> pure record 364, with the cyclic
    // upper bracket wrapping to record 0 (Jan 1).
    RecordBracket br_lin = bracket_from_cadence("daily", "linear", dt_noon, 365);
    EXPECT_TRUE(br_lin.valid);
    EXPECT_EQ(br_lin.i0, 364);
    EXPECT_EQ(br_lin.i1, 0);
    EXPECT_NEAR(br_lin.weight, 0.0, 1e-9);

    // A 366-record (leap-aware) climatology has a record for the leap day, so a
    // leap year needs no shift: abs_day = 365 maps directly to record 365.
    RecordBracket br_366 = bracket_from_cadence("daily", "linear", dt_noon, 366);
    EXPECT_TRUE(br_366.valid);
    EXPECT_EQ(br_366.i0, 365);
    EXPECT_EQ(br_366.i1, 0);  // cyclic wrap to Jan 1
    EXPECT_NEAR(br_366.weight, 0.0, 1e-9);

    // Non-leap years against a 365-record file need no shift either: Dec 31
    // 2026 -> day_of_year 365 -> abs_day 364, cyclic wrap to Jan 1 at noon.
    SimDateTime dt_nonleap = parse_sim_datetime("2026-12-31T12:00:00");
    EXPECT_EQ(dt_nonleap.day_of_year, 365);
    RecordBracket br_nonleap = bracket_from_cadence("daily", "linear", dt_nonleap, 365);
    EXPECT_TRUE(br_nonleap.valid);
    EXPECT_EQ(br_nonleap.i0, 364);
    EXPECT_EQ(br_nonleap.i1, 0);
    EXPECT_NEAR(br_nonleap.weight, 0.0, 1e-9);
}

TEST(CeceCadenceArithmetic, WeeklyCadenceISO8601) {
    using namespace cece::detail;

    // 2026-01-05 is Monday -> ISO 1 -> 0-indexed profile index 0
    SimDateTime dt_mon = parse_sim_datetime("2026-01-05T00:00:00");
    EXPECT_TRUE(dt_mon.valid);
    EXPECT_EQ(dt_mon.day_of_week, 1);
    RecordBracket br_mon = bracket_from_cadence("weekly", "nearest", dt_mon, 7);
    EXPECT_TRUE(br_mon.valid);
    EXPECT_EQ(br_mon.i0, 0);
    EXPECT_EQ(br_mon.i1, 0);

    // 2026-01-04 is Sunday -> ISO 7 -> 0-indexed profile index 6
    SimDateTime dt_sun = parse_sim_datetime("2026-01-04T00:00:00");
    EXPECT_TRUE(dt_sun.valid);
    EXPECT_EQ(dt_sun.day_of_week, 7);
    RecordBracket br_sun = bracket_from_cadence("weekly", "nearest", dt_sun, 7);
    EXPECT_TRUE(br_sun.valid);
    EXPECT_EQ(br_sun.i0, 6);
    EXPECT_EQ(br_sun.i1, 6);

    // 2026-01-01 is Thursday -> ISO 4 -> 0-indexed profile index 3
    SimDateTime dt_thu = parse_sim_datetime("2026-01-01T00:00:00");
    EXPECT_TRUE(dt_thu.valid);
    EXPECT_EQ(dt_thu.day_of_week, 4);
    RecordBracket br_thu = bracket_from_cadence("weekly", "nearest", dt_thu, 7);
    EXPECT_TRUE(br_thu.valid);
    EXPECT_EQ(br_thu.i0, 3);
    EXPECT_EQ(br_thu.i1, 3);

    // Weekly cadence also supports cyclic linear interpolation within the week.
    SimDateTime dt_evening = parse_sim_datetime("2026-01-04T18:00:00");
    RecordBracket br_lin = bracket_from_cadence("weekly", "linear", dt_evening, 7);
    EXPECT_TRUE(br_lin.valid);
    EXPECT_EQ(br_lin.i0, 6);
    EXPECT_EQ(br_lin.i1, 0);
    EXPECT_DOUBLE_EQ(br_lin.weight, 0.25);
}

TEST(CeceCadenceArithmetic, MonthlyCadenceNearestMultiYear) {
    using namespace cece::detail;

    // Simulation date: 2023-07-01 (July 2023)
    SimDateTime dt = parse_sim_datetime("2023-07-01T00:00:00");
    EXPECT_TRUE(dt.valid);
    EXPECT_EQ(dt.year, 2023);
    EXPECT_EQ(dt.month, 7);

    // Multi-year file: CEDS 2000-2023 (288 records, nearest neighbor interpolation)
    // Formula: (effective_year - yearFirst) * 12 + (month - 1)
    // (2023 - 2000) * 12 + (7 - 1) = 23 * 12 + 6 = 282
    RecordBracket br = bracket_from_cadence("monthly", "nearest", dt, 288, 2000, 2023, 2000, "extend");
    EXPECT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 282);
    EXPECT_EQ(br.i1, 282);

    // Out-of-range simulation date: 2026-08-01 with taxmode="extend".
    // "extend" holds the file's last record (Dec 2023, index 287). Clamping
    // only the year would keep August and give 283, which is mid-file and
    // disagrees with the decoded-axis path.
    SimDateTime dt_future = parse_sim_datetime("2026-08-01T00:00:00");
    RecordBracket br_future = bracket_from_cadence("monthly", "nearest", dt_future, 288, 2000, 2023, 2000, "extend");
    EXPECT_TRUE(br_future.valid);
    EXPECT_EQ(br_future.i0, 287);
    EXPECT_EQ(br_future.i1, 287);

    // First month: 2000-01-01 -> record 0
    SimDateTime dt_first = parse_sim_datetime("2000-01-01T00:00:00");
    RecordBracket br_first = bracket_from_cadence("monthly", "nearest", dt_first, 288, 2000, 2023, 2000, "extend");
    EXPECT_TRUE(br_first.valid);
    EXPECT_EQ(br_first.i0, 0);
    EXPECT_EQ(br_first.i1, 0);
}

TEST(CeceCadenceArithmetic, MonthlyCadenceLinearMultiYear) {
    using namespace cece::detail;

    // Multi-year monthly file (288 records, 2000-2023) with linear interpolation.
    // June 2023 -> abs_month = (2023-2000)*12 + 5 = 281. Mid-month (frac=0.5)
    // gives pure record 281.
    SimDateTime dt = parse_sim_datetime("2023-06-16T00:00:00");
    RecordBracket br = bracket_from_cadence("monthly", "linear", dt, 288, 2000, 2023, 2000, "extend");
    EXPECT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 281);
    EXPECT_EQ(br.i1, 282);
    EXPECT_NEAR(br.weight, 0.0, 1e-9);
}

TEST(CeceCadenceArithmetic, MultiYearLinearHonorsTaxmodeAtFileEdges) {
    using namespace cece::detail;

    // Multi-year monthly file (288 records, 2000-2023). At the file edges the
    // mid-month bracket would otherwise wrap, blending December of the last
    // year into January of the first. Only "cycle" should do that.

    // Late December 2023 (last record, 287). December has 31 days; day 20 ->
    // frac = 19/31 ~= 0.613, so the forward neighbour is off the end.
    const SimDateTime dt_end = parse_sim_datetime("2023-12-20T00:00:00");
    // Early January 2000 (record 0). Jan day 5 -> frac = 4/31 ~= 0.129, so the
    // backward neighbour is off the front.
    const SimDateTime dt_start = parse_sim_datetime("2000-01-05T00:00:00");

    // extend: hold the edge record rather than wrapping to the far end.
    const RecordBracket ext_end = bracket_from_cadence("monthly", "linear", dt_end, 288, 2000, 2023, 2000, "extend");
    ASSERT_TRUE(ext_end.valid);
    EXPECT_EQ(ext_end.i0, 287);
    EXPECT_EQ(ext_end.i1, 287);
    EXPECT_NEAR(ext_end.weight, 0.0, 1e-12);

    const RecordBracket ext_start = bracket_from_cadence("monthly", "linear", dt_start, 288, 2000, 2023, 2000, "extend");
    ASSERT_TRUE(ext_start.valid);
    EXPECT_EQ(ext_start.i0, 0);
    EXPECT_EQ(ext_start.i1, 0);

    // limit: the target lies outside the records' coverage, so it is rejected
    // the same way the decoded-axis path rejects it.
    const RecordBracket lim_end = bracket_from_cadence("monthly", "linear", dt_end, 288, 2000, 2023, 2000, "limit");
    EXPECT_FALSE(lim_end.valid);
    EXPECT_TRUE(lim_end.out_of_range);

    // cycle: wrapping is the whole point, so the far end is the neighbour.
    const RecordBracket cyc_end = bracket_from_cadence("monthly", "linear", dt_end, 288, 2000, 2023, 2000, "cycle");
    ASSERT_TRUE(cyc_end.valid);
    EXPECT_EQ(cyc_end.i0, 287);
    EXPECT_EQ(cyc_end.i1, 0);
    EXPECT_NEAR(cyc_end.weight, 19.0 / 31.0 - 0.5, 1e-9);

    const RecordBracket cyc_start = bracket_from_cadence("monthly", "linear", dt_start, 288, 2000, 2023, 2000, "cycle");
    ASSERT_TRUE(cyc_start.valid);
    EXPECT_EQ(cyc_start.i0, 287);
    EXPECT_EQ(cyc_start.i1, 0);
    EXPECT_NEAR(cyc_start.weight, 4.0 / 31.0 + 0.5, 1e-9);

    // A mid-file month is unaffected by taxmode.
    const SimDateTime dt_mid = parse_sim_datetime("2010-06-20T00:00:00");
    for (const char* tax : {"cycle", "extend", "limit"}) {
        const RecordBracket br = bracket_from_cadence("monthly", "linear", dt_mid, 288, 2000, 2023, 2000, tax);
        ASSERT_TRUE(br.valid) << tax;
        EXPECT_EQ(br.i0, 125) << tax;  // (2010-2000)*12 + 5
        EXPECT_EQ(br.i1, 126) << tax;
    }
}

TEST(CeceCadenceArithmetic, ExtendHoldsTheEndRecordNotTheSameMonth) {
    using namespace cece::detail;

    // A simulation year past the end of a 2000-2023 monthly file. "extend"
    // means hold the last record (Dec 2023, index 287) -- clamping only the
    // year would keep August and land on index 283, disagreeing with the
    // decoded-axis path, which clamps the instant to the final record.
    const SimDateTime aug_2026 = parse_sim_datetime("2026-08-15T00:00:00");
    const RecordBracket late = bracket_from_cadence("monthly", "nearest", aug_2026, 288, 2000, 2023, 2000, "extend");
    ASSERT_TRUE(late.valid);
    EXPECT_EQ(late.i0, 287);
    EXPECT_EQ(late.i1, 287);

    // Symmetrically, a year before the file holds the first record.
    const SimDateTime aug_1990 = parse_sim_datetime("1990-08-15T00:00:00");
    const RecordBracket early = bracket_from_cadence("monthly", "nearest", aug_1990, 288, 2000, 2023, 2000, "extend");
    ASSERT_TRUE(early.valid);
    EXPECT_EQ(early.i0, 0);

    // The daily branch follows the same rule: a 1095-record file over 2021-2023.
    const RecordBracket daily_late =
        bracket_from_cadence("daily", "nearest", parse_sim_datetime("2026-08-15T00:00:00"), 1095, 2021, 2023, 2021, "extend");
    ASSERT_TRUE(daily_late.valid);
    EXPECT_EQ(daily_late.i0, 1094);

    const RecordBracket daily_early =
        bracket_from_cadence("daily", "nearest", parse_sim_datetime("1990-08-15T00:00:00"), 1095, 2021, 2023, 2021, "extend");
    ASSERT_TRUE(daily_early.valid);
    EXPECT_EQ(daily_early.i0, 0);
}

TEST(CeceCadenceArithmetic, RemappedFebruaryUsesTheEffectiveYearMonthLength) {
    using namespace cece::detail;

    // A 36-record monthly file covering non-leap 2021-2023. February 2024 has
    // 29 days but cycles onto 2021, which has 28: dividing by the simulation
    // year's month length would give a weight the decoded path never produces.
    const RecordBracket feb29 = bracket_from_cadence("monthly", "linear", parse_sim_datetime("2024-02-29T00:00:00"), 36, 2021, 2023, 2021, "cycle");
    ASSERT_TRUE(feb29.valid);
    EXPECT_EQ(feb29.i0, 25);  // Feb 2023 after closest-year clamping
    EXPECT_EQ(feb29.i1, 26);
    // Day 29 is clamped onto the 28-day February, so frac = 27/28.
    EXPECT_NEAR(feb29.weight, 27.0 / 28.0 - 0.5, 1e-9);

    // A mid-February date divides by 28, not 29.
    const RecordBracket feb10 = bracket_from_cadence("monthly", "linear", parse_sim_datetime("2024-02-10T00:00:00"), 36, 2021, 2023, 2021, "cycle");
    ASSERT_TRUE(feb10.valid);
    EXPECT_NEAR(feb10.weight, 9.0 / 28.0 + 0.5, 1e-9);
}

TEST(CeceCadenceArithmetic, MonthlyCadenceLinearClimatology) {
    using namespace cece::detail;

    // 12-record climatology (yearFirst=0). Mid-month linear convention:
    // record M represents the midpoint of month M; interpolation runs between
    // the midpoints of consecutive records.

    // June has 30 days, so day 16 (day-1=15) at hour 0 -> frac = 15/30 = 0.5,
    // which is exactly mid-month -> pure June (i0=5), weight 0.
    SimDateTime dt_mid = parse_sim_datetime("2020-06-16T00:00:00");
    RecordBracket br_mid = bracket_from_cadence("monthly", "linear", dt_mid, 12);
    EXPECT_TRUE(br_mid.valid);
    EXPECT_EQ(br_mid.i0, 5);
    EXPECT_EQ(br_mid.i1, 6);
    EXPECT_NEAR(br_mid.weight, 0.0, 1e-9);

    // June 1 -> frac = 0 -> halfway between May (i0=4) and June (i1=5).
    SimDateTime dt_start = parse_sim_datetime("2020-06-01T00:00:00");
    RecordBracket br_start = bracket_from_cadence("monthly", "linear", dt_start, 12);
    EXPECT_TRUE(br_start.valid);
    EXPECT_EQ(br_start.i0, 4);
    EXPECT_EQ(br_start.i1, 5);
    EXPECT_NEAR(br_start.weight, 0.5, 1e-9);

    // Hour-of-day contributes to the sub-month fraction: June 16 12:00 ->
    // frac = (15 + 0.5)/30 = 0.51667 -> just past mid-month.
    SimDateTime dt_hour = parse_sim_datetime("2020-06-16T12:00:00");
    RecordBracket br_hour = bracket_from_cadence("monthly", "linear", dt_hour, 12);
    EXPECT_TRUE(br_hour.valid);
    EXPECT_EQ(br_hour.i0, 5);
    EXPECT_EQ(br_hour.i1, 6);
    EXPECT_NEAR(br_hour.weight, 0.5 / 30.0, 1e-9);

    // January 1 wraps the lower bracket to December for a climatology file.
    SimDateTime dt_jan = parse_sim_datetime("2020-01-01T00:00:00");
    RecordBracket br_jan = bracket_from_cadence("monthly", "linear", dt_jan, 12);
    EXPECT_TRUE(br_jan.valid);
    EXPECT_EQ(br_jan.i0, 11);
    EXPECT_EQ(br_jan.i1, 0);
    EXPECT_NEAR(br_jan.weight, 0.5, 1e-9);
}

TEST(CeceCadenceArithmetic, MonthlyTaxmodeCycleAndLimit) {
    using namespace cece::detail;

    // Multi-year monthly file 2000-2023 (288 records). 2024 is one year past
    // the end of the file range.
    SimDateTime dt_oob = parse_sim_datetime("2024-01-01T00:00:00");

    // Default taxmode ("") is cycle, which clamps to the closest available year
    // rather than modulo-wrapping it: 2024-01 reads 2023-01 (record 276), not
    // 2000-01 as a 24-year modulo would give.
    RecordBracket br_cycle = bracket_from_cadence("monthly", "nearest", dt_oob, 288, 2000, 2023, 2000, "");
    EXPECT_TRUE(br_cycle.valid);
    EXPECT_EQ(br_cycle.i0, 276);
    EXPECT_EQ(br_cycle.i1, 276);

    // taxmode "limit": out-of-range year yields an invalid bracket.
    RecordBracket br_limit = bracket_from_cadence("monthly", "nearest", dt_oob, 288, 2000, 2023, 2000, "limit");
    EXPECT_FALSE(br_limit.valid);

    // 2025-07 clamps to 2023-07, i.e. record 282 in the 2000-2023 file.
    SimDateTime dt_2025 = parse_sim_datetime("2025-07-01T00:00:00");
    RecordBracket br_2025 = bracket_from_cadence("monthly", "nearest", dt_2025, 288, 2000, 2023, 2000, "cycle");
    EXPECT_TRUE(br_2025.valid);
    EXPECT_EQ(br_2025.i0, 282);
    EXPECT_EQ(br_2025.i1, 282);
}

TEST(CeceStreamConfigValidation, RejectsUnknownTemporalValues) {
    using namespace cece::detail;

    // A typo must be reported, not silently normalised: "limti" would otherwise
    // become cycling, and an unknown tintalgo would become nearest.
    EXPECT_THROW(validate_stream_temporal_config("series", "limti", "linear", 0, 0, 0, ""), std::invalid_argument);
    EXPECT_THROW(validate_stream_temporal_config("series", "cycle", "cubic", 0, 0, 0, ""), std::invalid_argument);
    EXPECT_THROW(validate_stream_temporal_config("series", "cycle", "linear", 0, 0, 0, "", "middle"), std::invalid_argument);
    EXPECT_THROW(validate_stream_temporal_config("yearly", "cycle", "linear", 0, 0, 0, ""), std::invalid_argument);

    // The values the driver actually implements are accepted, case-insensitively.
    for (const char* tax : {"", "cycle", "extend", "limit", "LIMIT"}) {
        EXPECT_NO_THROW(validate_stream_temporal_config("series", tax, "linear", 0, 0, 0, "")) << tax;
    }
    for (const char* algo : {"linear", "nearest", "NEAREST"}) {
        EXPECT_NO_THROW(validate_stream_temporal_config("monthly", "cycle", algo, 0, 0, 0, "")) << algo;
    }
    for (const char* cad : {"", "series", "daily", "monthly", "hourly", "weekly", "stepwise", "step", "MONTHLY"}) {
        EXPECT_NO_THROW(validate_stream_temporal_config(cad, "", "nearest", 0, 0, 0, "")) << cad;
    }
    for (const char* label : {"", "auto", "start", "center", "end", "END"}) {
        EXPECT_NO_THROW(validate_stream_temporal_config("monthly", "cycle", "nearest", 0, 0, 0, "", label)) << label;
    }
}

TEST(CeceStreamConfigValidation, RejectsInvertedYearRange) {
    using namespace cece::detail;

    EXPECT_THROW(validate_stream_temporal_config("monthly", "cycle", "linear", 2000, 1999, 0, ""), std::invalid_argument);

    // A single-year range and an unset range are both fine.
    EXPECT_NO_THROW(validate_stream_temporal_config("monthly", "cycle", "linear", 2000, 2000, 0, ""));
    EXPECT_NO_THROW(validate_stream_temporal_config("monthly", "cycle", "linear", 2000, 0, 0, ""));
    EXPECT_NO_THROW(validate_stream_temporal_config("monthly", "cycle", "linear", 0, 0, 0, ""));
}

TEST(CeceCadenceArithmetic, InvertedYearRangeIsRejected) {
    using namespace cece::detail;

    // yearLast == yearFirst - 1 makes the cycle span zero years. Before the
    // guard the modulo divided by zero as soon as a date fell out of range.
    SimDateTime dt = parse_sim_datetime("2024-07-01T00:00:00");

    for (const char* tax : {"", "cycle", "extend", "limit"}) {
        EXPECT_FALSE(bracket_from_cadence("monthly", "nearest", dt, 288, 2000, 1999, 0, tax).valid) << tax;
        EXPECT_FALSE(bracket_from_cadence("daily", "nearest", dt, 730, 2000, 1999, 0, tax).valid) << tax;
    }

    // A single-year range (yearLast == yearFirst) spans one year and still works.
    const RecordBracket ok = bracket_from_cadence("monthly", "nearest", dt, 288, 2000, 2000, 0, "cycle");
    EXPECT_TRUE(ok.valid);
}

TEST(CeceAxisDecode, DecodeAppliesUtcOffset) {
    using namespace cece::detail;

    // Records 0..47 of "hours since 2000-01-01 00:00:00 -06:00" are 06Z, 07Z, ...
    const std::vector<double> raw = two_day_hourly_axis();
    const char* units_local = "hours since 2000-01-01 00:00:00 -06:00";

    // 06Z is record 0 on the offset axis, but record 6 if the offset is dropped.
    const SimDateTime at_06z = parse_sim_datetime("2000-01-01T06:00:00");
    EXPECT_EQ(bracket_from_coords(raw, units_local, "gregorian", at_06z, "nearest").i0, 0);
    EXPECT_EQ(bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", at_06z, "nearest").i0, 6);

    const SimDateTime at_11z = parse_sim_datetime("2000-01-01T11:00:00");
    EXPECT_EQ(bracket_from_coords(raw, units_local, "gregorian", at_11z, "nearest").i0, 5);
}

TEST(CeceAxisDecode, LimitRejectionIsDistinguishedFromUnusableAxis) {
    using namespace cece::detail;

    const std::vector<double> raw = two_day_hourly_axis();
    const SimDateTime day3 = parse_sim_datetime("2000-01-03T05:00:00");

    // Decoded fine, but outside coverage under 'limit'. The caller must not
    // degrade to the arithmetic fallback on this.
    const RecordBracket limited = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", day3, "nearest", 0, "limit");
    EXPECT_FALSE(limited.valid);
    EXPECT_TRUE(limited.out_of_range);

    // Undecodable units: there is no axis to be out of range against.
    const RecordBracket undecodable = bracket_from_coords(raw, "months since 2000-01-01", "gregorian", day3, "nearest", 0, "limit");
    EXPECT_FALSE(undecodable.valid);
    EXPECT_FALSE(undecodable.out_of_range);

    // An in-range time is unaffected.
    const RecordBracket ok =
        bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", parse_sim_datetime("2000-01-02T05:00:00"), "nearest", 0, "limit");
    EXPECT_TRUE(ok.valid);
    EXPECT_FALSE(ok.out_of_range);

    // The arithmetic path reports it the same way.
    const RecordBracket arith = bracket_from_cadence("monthly", "nearest", parse_sim_datetime("2024-01-01T00:00:00"), 288, 2000, 2023, 2000, "limit");
    EXPECT_FALSE(arith.valid);
    EXPECT_TRUE(arith.out_of_range);

    // An inverted range is a configuration error, not an out-of-range rejection.
    const RecordBracket inverted = bracket_from_cadence("monthly", "nearest", parse_sim_datetime("2024-01-01T00:00:00"), 288, 2000, 1999, 0, "limit");
    EXPECT_FALSE(inverted.valid);
    EXPECT_FALSE(inverted.out_of_range);
}

TEST(CeceCadenceArithmetic, MultiYearDailyRemapUsesEffectiveYearDayOfYear) {
    using namespace cece::detail;

    // A 1095-record daily file covering 2021-2023 (no leap years). A leap
    // simulation year clamps onto 2023, so the day-of-year has to be recomputed
    // in the effective year -- using the simulation year's puts every date
    // after February one record late.
    const int nt = 1095;
    auto rec = [&](const char* iso) { return bracket_from_cadence("daily", "nearest", parse_sim_datetime(iso), nt, 2021, 2023, 2021, "cycle").i0; };

    // 2024-03-01 clamps to 2023-03-01, which is record 789.
    EXPECT_EQ(rec("2024-03-01T00:00:00"), 789);
    EXPECT_EQ(rec("2021-03-01T00:00:00"), 59);

    // The alignment holds through the rest of the year.
    EXPECT_EQ(rec("2024-07-04T00:00:00"), 914);
    EXPECT_EQ(rec("2021-07-04T00:00:00"), 184);

    // Policy: Feb 29 maps onto Feb 28 of the non-leap effective year.
    EXPECT_EQ(rec("2024-02-29T00:00:00"), 788);
    EXPECT_EQ(rec("2021-02-28T00:00:00"), 58);
}

// ============================================================================
// Cycling year-aligned data. A calendar year is 365 or 366 days, so no fixed
// repeat period exists; wrapping the instant by one drifts a day per leap year
// and accumulates without bound. bracket_from_coords wraps the simulation year
// instead. Sub-annual files keep the (exact) modular behaviour.
// ============================================================================

namespace {

// Mid-month records for the given inclusive year range, as "days since 2000-01-01".
std::vector<double> monthly_axis(int year_first, int year_last) {
    std::vector<double> raw;
    const std::int64_t epoch = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2000, 1, 1, 0, 0, 0, 0}).nanos();
    for (int y = year_first; y <= year_last; ++y) {
        for (int m = 1; m <= 12; ++m) {
            const std::int64_t t = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{y, m, 15, 0, 0, 0, 0}).nanos();
            raw.push_back(static_cast<double>(t - epoch) / static_cast<double>(tick::nanos_per_day));
        }
    }
    return raw;
}

std::vector<double> monthly_start_axis(int year_first, int year_last) {
    std::vector<double> raw;
    const std::int64_t epoch = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2000, 1, 1, 0, 0, 0, 0}).nanos();
    for (int y = year_first; y <= year_last; ++y) {
        for (int m = 1; m <= 12; ++m) {
            const std::int64_t t = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{y, m, 1, 0, 0, 0, 0}).nanos();
            raw.push_back(static_cast<double>(t - epoch) / static_cast<double>(tick::nanos_per_day));
        }
    }
    return raw;
}

std::vector<double> monthly_end_axis(int year_first, int year_last) {
    std::vector<double> raw;
    const std::int64_t epoch = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2000, 1, 1, 0, 0, 0, 0}).nanos();
    for (int y = year_first; y <= year_last; ++y) {
        for (int m = 1; m <= 12; ++m) {
            const int next_year = (m == 12) ? y + 1 : y;
            const int next_month = (m == 12) ? 1 : m + 1;
            const tick::Date_Time next_month_start{next_year, next_month, 1, 0, 0, 0, 0};
            const std::int64_t t = tick::Gregorian_Calendar::to_time_point(next_month_start).nanos() - tick::nanos_per_day;
            raw.push_back(static_cast<double>(t - epoch) / static_cast<double>(tick::nanos_per_day));
        }
    }
    return raw;
}

constexpr const char* kEpochDays = "days since 2000-01-01 00:00:00";

// A real CEDS 2021 monthly file.
// CEDS/v2025-01/BC/BC-em-anthro_input4MIPs_emissions_CMIP_CEDS-CMIP-2024-11-25_gn_202101-202112_processed.nc
// Every stamp is a month start except February,
// which is written a day early (720 h = Jan 31, not 744 h = Feb 1).
std::vector<double> ceds_2021_monthly_hours() {
    return {0.0, 720.0, 1416.0, 2160.0, 2880.0, 3624.0, 4344.0, 5088.0, 5832.0, 6552.0, 7296.0, 8016.0};
}

constexpr const char* kCedsHours = "hours since 2021-01-01 00:00:00";

}  // namespace

TEST(CeceAxisDecode, NearlyMonthlyAxisNeedsAnExplicitStartLabel) {
    using namespace cece::detail;

    const std::vector<double> raw = ceds_2021_monthly_hours();
    const SimDateTime dec20 = parse_sim_datetime("2021-12-20T11:00:00");

    // One off-by-a-day stamp makes the month sequence non-consecutive, so the
    // axis is not recognised as monthly and "auto" leaves it instantaneous.
    // Dec 20 then sits nearer the next cycle's January than the Dec 1 stamp.
    EXPECT_EQ(bracket_from_coords(raw, kCedsHours, "standard", dec20, "nearest", 2021, "cycle", "auto").i0, 0);

    // An explicit "start" brackets against interval centres and picks December.
    EXPECT_EQ(bracket_from_coords(raw, kCedsHours, "standard", dec20, "nearest", 2021, "cycle", "start").i0, 11);

    // The label rehabilitates the whole axis, bad February stamp included:
    // every month resolves to its own record.
    for (int m = 1; m <= 12; ++m) {
        char iso[32];
        std::snprintf(iso, sizeof(iso), "2021-%02d-15T00:00:00", m);
        const RecordBracket br = bracket_from_coords(raw, kCedsHours, "standard", parse_sim_datetime(iso), "nearest", 2021, "cycle", "start");
        EXPECT_TRUE(br.valid) << iso;
        EXPECT_EQ(br.i0, m - 1) << iso;
    }

    // The last day of the year is still December, not the next cycle's January.
    const SimDateTime dec31 = parse_sim_datetime("2021-12-31T00:00:00");
    EXPECT_EQ(bracket_from_coords(raw, kCedsHours, "standard", dec31, "nearest", 2021, "cycle", "start").i0, 11);
}

TEST(CeceAxisDecode, NearlyMonthlyAxisFebruaryStampShiftsTheJanuaryBoundary) {
    using namespace cece::detail;

    // February carries the bad stamp, so it is worth checking on its own.
    const std::vector<double> raw = ceds_2021_monthly_hours();
    auto rec = [&](const char* iso) {
        return bracket_from_coords(raw, kCedsHours, "standard", parse_sim_datetime(iso), "nearest", 2021, "cycle", "start").i0;
    };

    // February's own days are unharmed: its interval still runs from the early
    // stamp to the (correct) March 1 stamp.
    EXPECT_EQ(rec("2021-02-01T00:00:00"), 1);
    EXPECT_EQ(rec("2021-02-14T00:00:00"), 1);
    EXPECT_EQ(rec("2021-02-28T00:00:00"), 1);

    // What the label cannot repair is the boundary. The day-early stamp centres
    // January on Jan 16 00:00 and February on Feb 14 12:00 instead of Jan 16
    // 12:00 and Feb 15 00:00, pulling the switchover back to Jan 30 18:00.
    EXPECT_EQ(rec("2021-01-30T12:00:00"), 0);
    EXPECT_EQ(rec("2021-01-31T00:00:00"), 1);  // a correctly stamped axis would say January

    // March is stamped correctly and resolves either side of its own boundary.
    EXPECT_EQ(rec("2021-03-02T00:00:00"), 2);
    EXPECT_EQ(rec("2021-03-31T00:00:00"), 2);
}

TEST(CeceCycleYearAlignment, MonthlyCyclingDoesNotDriftAcrossLeapYears) {
    using namespace cece::detail;

    // A Jan-Dec 2023 monthly climatology. Mar 15 of *any* later year must land
    // exactly on the March record. Under a fixed period the weight crept from
    // 0.06 in 2024 to 0.77 by 2042.
    const std::vector<double> raw = monthly_axis(2023, 2023);

    for (int yr : {2024, 2025, 2027, 2030, 2036, 2042}) {
        char iso[32];
        std::snprintf(iso, sizeof(iso), "%04d-03-15T00:00:00", yr);
        const RecordBracket br = bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime(iso), "linear", 0, "cycle");
        ASSERT_TRUE(br.valid) << iso;
        EXPECT_EQ(br.i0, 2) << iso;
        EXPECT_NEAR(br.weight, 0.0, 1e-9) << iso;
    }
}

TEST(CeceCycleYearAlignment, MultiYearMonthlyCyclesByCalendarYear) {
    using namespace cece::detail;

    // 2020-2023, 48 records. Out-of-range cycle years clamp to the nearest
    // available year.
    const std::vector<double> raw = monthly_axis(2020, 2023);

    // The 2020-2023 file clamps to the closest year rather than wrapping by
    // an arithmetic modulo. 2025-03 therefore lands on 2023-03 (record 38), and
    // 2028-07 lands on 2023-07 (record 42).
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2025-03-15T00:00:00"), "nearest", 0, "cycle").i0, 38);
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2028-07-15T00:00:00"), "nearest", 0, "cycle").i0, 42);
}

TEST(CeceCycleYearAlignment, SeamBetweenCyclesBracketsLastAgainstFirst) {
    using namespace cece::detail;

    // Jan 5 sits in the 31-day gap between the Dec 15 and Jan 15 records, so a
    // future Jan 5 must blend December into January, 21/31 of the way across.
    const std::vector<double> raw = monthly_axis(2023, 2023);
    const RecordBracket br = bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2025-01-05T00:00:00"), "linear", 0, "cycle");
    ASSERT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 11);
    EXPECT_EQ(br.i1, 0);
    EXPECT_NEAR(br.weight, 21.0 / 31.0, 1e-9);
}

TEST(CeceAxisDecode, MonthlyTimeLabelStartAndAutoUseIntervalCenters) {
    using namespace cece::detail;

    const std::vector<double> raw = monthly_start_axis(2020, 2020);
    const SimDateTime dec20 = parse_sim_datetime("2020-12-20T00:00:00");

    const RecordBracket explicit_start = bracket_from_coords(raw, kEpochDays, "gregorian", dec20, "nearest", 0, "cycle", "start");
    EXPECT_TRUE(explicit_start.valid);
    EXPECT_EQ(explicit_start.i0, 11);

    const RecordBracket auto_start = bracket_from_coords(raw, kEpochDays, "gregorian", dec20, "nearest", 0, "cycle", "auto");
    EXPECT_TRUE(auto_start.valid);
    EXPECT_EQ(auto_start.i0, 11);
}

TEST(CeceAxisDecode, MonthlyTimeLabelAutoDetectsMonthEndStamps) {
    using namespace cece::detail;

    const std::vector<double> raw = monthly_end_axis(2020, 2020);
    const SimDateTime jan20 = parse_sim_datetime("2020-01-20T00:00:00");
    const RecordBracket auto_end = bracket_from_coords(raw, kEpochDays, "gregorian", jan20, "nearest", 0, "limit", "auto");
    EXPECT_TRUE(auto_end.valid);
    EXPECT_EQ(auto_end.i0, 0);

    // A stamp on the month's last day labels the whole month, that day included.
    const auto nearest = [&](const char* when) {
        return bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime(when), "nearest", 0, "limit", "auto");
    };
    EXPECT_EQ(nearest("2020-01-31T12:00:00").i0, 0);
    EXPECT_EQ(nearest("2020-02-01T00:00:00").i0, 1);
    const RecordBracket last_day = nearest("2020-12-31T12:00:00");
    EXPECT_TRUE(last_day.valid);
    EXPECT_EQ(last_day.i0, 11);
    EXPECT_TRUE(nearest("2021-01-01T00:00:00").out_of_range);
    // Its center is the middle of the calendar month: Jan 16 12:00.
    const RecordBracket mid_jan =
        bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2020-01-16T12:00:00"), "linear", 0, "limit", "auto");
    ASSERT_TRUE(mid_jan.valid);
    EXPECT_EQ(mid_jan.i0, 0);
    EXPECT_EQ(mid_jan.weight, 0.0);
}

TEST(CeceAxisDecode, MonthlyTimeLabelCenterPreservesTimestampBehavior) {
    using namespace cece::detail;

    const std::vector<double> raw = monthly_start_axis(2020, 2020);
    const SimDateTime jan20 = parse_sim_datetime("2020-01-20T00:00:00");
    const RecordBracket centered = bracket_from_coords(raw, kEpochDays, "gregorian", jan20, "nearest", 0, "limit", "center");
    EXPECT_TRUE(centered.valid);
    EXPECT_EQ(centered.i0, 1);
}

TEST(CeceAxisDecode, DailyTimeLabelStartShiftsToIntervalCenters) {
    using namespace cece::detail;

    // Ten daily records stamped at midnight. Interval labels apply to any
    // decoded axis, not just monthly ones.
    std::vector<double> raw(10);
    const std::int64_t epoch = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2000, 1, 1, 0, 0, 0, 0}).nanos();
    const std::int64_t jan1 = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2020, 1, 1, 0, 0, 0, 0}).nanos();
    const double base = static_cast<double>(jan1 - epoch) / static_cast<double>(tick::nanos_per_day);
    for (int k = 0; k < 10; ++k) raw[k] = base + k;

    const SimDateTime evening = parse_sim_datetime("2020-01-01T20:00:00");

    // Under "start" record 0 covers Jan 1 00:00 - Jan 2 00:00, centered at noon.
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", evening, "nearest", 0, "limit", "start").i0, 0);
    // The stamps are instants under "center", so 20:00 is nearer the Jan 2 record.
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", evening, "nearest", 0, "limit", "center").i0, 1);
    // A day-spaced axis stamped at midnight is inferred as start-labeled, the
    // same reading "auto" gives a monthly axis stamped on the first.
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", evening, "nearest", 0, "limit", "auto").i0, 0);
}

TEST(CeceAxisDecode, DailyAutoOnlyInfersFromMidnightStamps) {
    using namespace cece::detail;

    const std::int64_t epoch = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2000, 1, 1, 0, 0, 0, 0}).nanos();
    const std::int64_t jan1 = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2020, 1, 1, 0, 0, 0, 0}).nanos();
    const double base = static_cast<double>(jan1 - epoch) / static_cast<double>(tick::nanos_per_day);
    const SimDateTime evening = parse_sim_datetime("2020-01-01T20:00:00");

    // Stamped at noon, the records already sit at their interval centers, so
    // "auto" must leave them alone: 20:00 belongs to Jan 1, not Jan 2.
    std::vector<double> midday(10);
    for (int k = 0; k < 10; ++k) midday[k] = base + k + 0.5;
    EXPECT_EQ(bracket_from_coords(midday, kEpochDays, "gregorian", evening, "nearest", 0, "limit", "auto").i0, 0);

    // An off-convention time of day says nothing about the labeling, so "auto"
    // falls back to reading the stamps as written.
    std::vector<double> odd(10);
    for (int k = 0; k < 10; ++k) odd[k] = base + k + 7.0 / 24.0;
    EXPECT_EQ(bracket_from_coords(odd, kEpochDays, "gregorian", evening, "nearest", 0, "limit", "auto").i0, 1);

    // Six-hourly spacing is not daily, so midnight stamps prove nothing.
    std::vector<double> six_hourly(12);
    for (int k = 0; k < 12; ++k) six_hourly[k] = base + k * 0.25;
    const SimDateTime four_am = parse_sim_datetime("2020-01-01T04:00:00");
    EXPECT_EQ(bracket_from_coords(six_hourly, kEpochDays, "gregorian", four_am, "nearest", 0, "limit", "auto").i0, 1);
}

TEST(CeceAxisDecode, HourlyAxisSteppedHourlyNeedsNoLabelInference) {
    using namespace cece::detail;

    // Why "auto" stops at daily: a run whose timestep matches the record
    // spacing lands on the stamps themselves, where the sim time is either an
    // exact match (center) or exactly between the two half-hour centers
    // (start). Both resolve to the record that opens at that instant.
    const std::vector<double> raw = two_day_hourly_axis();
    for (int hour = 0; hour < 24; ++hour) {
        char iso[32];
        std::snprintf(iso, sizeof(iso), "2000-01-02T%02d:00:00", hour);
        const SimDateTime dt = parse_sim_datetime(iso);
        const int centered = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", dt, "nearest", 0, "limit", "center").i0;
        const int started = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", dt, "nearest", 0, "limit", "start").i0;
        EXPECT_EQ(centered, 24 + hour) << iso;
        EXPECT_EQ(started, centered) << iso;
    }
}

TEST(CeceAxisDecode, StartLabelledCycleSeamOpensTheNextCycle) {
    using namespace cece::detail;

    // Cycling puts midnight of day 3 exactly halfway across the wrap gap between
    // the last half-hour center and the first of the next cycle. Like the
    // in-range ties, it resolves to the record that opens at that instant.
    const std::vector<double> raw = two_day_hourly_axis();
    for (int hour = 0; hour < 24; ++hour) {
        char iso[32];
        std::snprintf(iso, sizeof(iso), "2000-01-03T%02d:00:00", hour);
        const RecordBracket br = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", parse_sim_datetime(iso), "nearest", 0, "cycle", "start");
        ASSERT_TRUE(br.valid) << iso;
        EXPECT_EQ(br.i0, hour) << iso;
    }
}

TEST(CeceAxisDecode, IntervalLabelBoundaryInstantOpensTheNextRecord) {
    using namespace cece::detail;

    // Same midnight-stamped daily axis as above.
    std::vector<double> raw(10);
    const std::int64_t epoch = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2000, 1, 1, 0, 0, 0, 0}).nanos();
    const std::int64_t jan1 = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2020, 1, 1, 0, 0, 0, 0}).nanos();
    const double base = static_cast<double>(jan1 - epoch) / static_cast<double>(tick::nanos_per_day);
    for (int k = 0; k < 10; ++k) raw[k] = base + k;

    // Under "start" the record centres sit at noon, so midnight is exactly
    // equidistant from the two neighbours. Intervals are half-open
    // [start, end), so the boundary instant belongs to the record it opens --
    // an hourly run stepping over midnight must switch days at 00:00, not 01:00.
    const SimDateTime midnight = parse_sim_datetime("2020-01-03T00:00:00");
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", midnight, "nearest", 0, "limit", "start").i0, 2);
    const SimDateTime before = parse_sim_datetime("2020-01-02T23:00:00");
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", before, "nearest", 0, "limit", "start").i0, 1);

    // Landing on a stamp under "center" is an exact match, not a tie, so the
    // change of tie-break leaves instantaneous axes alone.
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", midnight, "nearest", 0, "limit", "center").i0, 2);
}

TEST(CeceAxisDecode, CfBoundsDefineIntervalCentersForAuto) {
    using namespace cece::detail;

    // The same daily axis, but the file states its intervals via CF bounds, so
    // "auto" needs no inference.
    std::vector<double> raw(10);
    std::vector<double> bounds(20);
    const std::int64_t epoch = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2000, 1, 1, 0, 0, 0, 0}).nanos();
    const std::int64_t jan1 = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2020, 1, 1, 0, 0, 0, 0}).nanos();
    const double base = static_cast<double>(jan1 - epoch) / static_cast<double>(tick::nanos_per_day);
    for (int k = 0; k < 10; ++k) {
        raw[k] = base + k;
        bounds[2 * k] = base + k;
        bounds[2 * k + 1] = base + k + 1;
    }

    const SimDateTime evening = parse_sim_datetime("2020-01-01T20:00:00");

    // Bounds centre record 0 on Jan 1 at noon, so 20:00 stays in record 0.
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", evening, "nearest", 0, "limit", "auto", bounds).i0, 0);
    // An explicit label overrides the bounds.
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", evening, "nearest", 0, "limit", "center", bounds).i0, 1);
}

TEST(CeceAxisDecode, MonthlyTimeLabelEndHandlesFollowingMonthStamps) {
    using namespace cece::detail;

    // A timestamp on the first of a month is the exclusive endpoint of the
    // preceding interval when time_label is explicitly "end".
    const std::vector<double> raw = monthly_start_axis(2020, 2020);
    const SimDateTime jan20 = parse_sim_datetime("2020-01-20T00:00:00");
    const RecordBracket ended = bracket_from_coords(raw, kEpochDays, "gregorian", jan20, "nearest", 0, "limit", "end");
    EXPECT_TRUE(ended.valid);
    EXPECT_EQ(ended.i0, 1);
}

TEST(CeceCycleYearAlignment, DailyCyclingSurvivesTheLeapDay) {
    using namespace cece::detail;

    // 365 daily records for 2023. March 1 of leap year 2024 must still be the
    // March 1 record (59), not the March 2 record that a 365-day period gives.
    std::vector<double> raw(365);
    const std::int64_t epoch = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2000, 1, 1, 0, 0, 0, 0}).nanos();
    const std::int64_t jan1 = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2023, 1, 1, 0, 0, 0, 0}).nanos();
    const double base = static_cast<double>(jan1 - epoch) / static_cast<double>(tick::nanos_per_day);
    for (int k = 0; k < 365; ++k) raw[k] = base + k;

    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2024-03-01T00:00:00"), "nearest", 0, "cycle").i0, 59);
    // The same date in a non-leap year is unchanged.
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2025-03-01T00:00:00"), "nearest", 0, "cycle").i0, 59);
}

TEST(CeceCycleYearAlignment, SubAnnualFilesStillCycleModulo) {
    using namespace cece::detail;

    // A 48-hour file is not year-aligned, so it must keep wrapping on the axis:
    // hour 53 -> record 5. Year wrapping would be meaningless here.
    const std::vector<double> raw = two_day_hourly_axis();
    const RecordBracket br =
        bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", parse_sim_datetime("2000-01-03T05:00:00"), "nearest", 0, "cycle");
    ASSERT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 5);
}

TEST(CeceCycleYearAlignment, PartialYearFileIsNotTreatedAsAnnual) {
    using namespace cece::detail;

    // Mar-Aug only: the leftover to the next calendar year dwarfs the record
    // spacing, so this is not an annual cycle and must keep wrapping on the
    // axis. January is outside the covered months, which is where the two
    // regimes diverge -- year-wrapping would put it in the Aug/Mar seam
    // (record 0), modular wrapping lands it on record 4.
    std::vector<double> raw = monthly_axis(2023, 2023);
    raw = std::vector<double>(raw.begin() + 2, raw.begin() + 8);  // Mar..Aug

    const RecordBracket br = bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2025-01-15T00:00:00"), "nearest", 0, "cycle");
    ASSERT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 4);

    // Months the file does cover are unremarkable either way.
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2025-05-15T00:00:00"), "nearest", 0, "cycle").i0, 2);
}

TEST(CeceCycleYearAlignment, PhaseShiftedAnnualFileIsRecognised) {
    using namespace cece::detail;

    // A complete 12-month cycle that does not start in January (July 2023 to
    // June 2024). Counting cycles from the first and last year *labels* called
    // this a two-year partial axis and fell back to a period inferred from the
    // final interval, so month alignment drifted a day per year.
    std::vector<double> raw;
    const std::int64_t epoch = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{2000, 1, 1, 0, 0, 0, 0}).nanos();
    for (int k = 0; k < 12; ++k) {
        const int y = 2023 + (6 + k) / 12;
        const int m = 1 + (6 + k) % 12;
        const std::int64_t t = tick::Gregorian_Calendar::to_time_point(tick::Date_Time{y, m, 15, 0, 0, 0, 0}).nanos();
        raw.push_back(static_cast<double>(t - epoch) / static_cast<double>(tick::nanos_per_day));
    }

    // Record 0 is July, so September is record 2 and January is record 6.
    // Year remapping is not available here (the coverage is not January-
    // aligned), so this leans on the cycle period being one calendar year;
    // an inferred period drifts far enough to pick the wrong month.
    for (int y = 2025; y <= 2035; ++y) {
        const std::string sep = std::to_string(y) + "-09-15T00:00:00";
        EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime(sep), "nearest", 0, "cycle").i0, 2) << sep;

        const std::string jan = std::to_string(y) + "-01-15T00:00:00";
        EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime(jan), "nearest", 0, "cycle").i0, 6) << jan;
    }

    // Dates the file already covers are unaffected.
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2023-07-15T00:00:00"), "nearest", 0, "cycle").i0, 0);
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2024-06-15T00:00:00"), "nearest", 0, "cycle").i0, 11);
}

TEST(CeceCycleYearAlignment, ExtendAndLimitAreUnaffected) {
    using namespace cece::detail;

    const std::vector<double> raw = monthly_axis(2023, 2023);
    const SimDateTime future = parse_sim_datetime("2030-06-15T00:00:00");

    // extend clamps to the last record rather than wrapping the year.
    const RecordBracket ext = bracket_from_coords(raw, kEpochDays, "gregorian", future, "nearest", 0, "extend");
    ASSERT_TRUE(ext.valid);
    EXPECT_EQ(ext.i0, 11);

    // limit still rejects, and reports it as a deliberate rejection.
    const RecordBracket lim = bracket_from_coords(raw, kEpochDays, "gregorian", future, "nearest", 0, "limit");
    EXPECT_FALSE(lim.valid);
    EXPECT_TRUE(lim.out_of_range);
}

TEST(CeceCycleYearAlignment, InRangeDatesAreUnaffected) {
    using namespace cece::detail;

    // Nothing about the year wrap should touch a date the file already covers.
    const std::vector<double> raw = monthly_axis(2023, 2023);
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2023-07-15T00:00:00"), "nearest", 0, "cycle").i0, 6);
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2023-01-15T00:00:00"), "nearest", 0, "cycle").i0, 0);
    EXPECT_EQ(bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2023-12-15T00:00:00"), "nearest", 0, "cycle").i0, 11);
}

TEST(CeceCycleYearAlignment, Feb29ClampsOntoNonLeapFileYear) {
    using namespace cece::detail;

    // Cycling Feb 29 onto non-leap 2023 must clamp to Feb 28 rather than
    // constructing a date the calendar rejects (which would degrade the whole
    // decode).
    const std::vector<double> raw = monthly_axis(2023, 2023);
    const RecordBracket br = bracket_from_coords(raw, kEpochDays, "gregorian", parse_sim_datetime("2024-02-29T00:00:00"), "nearest", 0, "cycle");
    ASSERT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 1);
}

TEST(CeceAxisDecode, TimeAxisFallbackOnNullDataset) {
    using namespace cece::detail;

    SimDateTime dt = parse_sim_datetime("2023-07-01T00:00:00");
    RecordBracket br = bracket_from_dataset(nullptr, "time", dt, 288, "nearest", 2000, "extend");
    EXPECT_FALSE(br.valid);
}

TEST(CeceCadenceArithmetic, InvalidAndCaseInsensitiveInputs) {
    using namespace cece::detail;

    SimDateTime dt = parse_sim_datetime("2023-07-01T00:00:00");
    EXPECT_TRUE(dt.valid);

    // Empty cadence -> invalid (falls back to legacy step-index cycling).
    RecordBracket br_empty = bracket_from_cadence("", "nearest", dt, 12);
    EXPECT_FALSE(br_empty.valid);

    // Unknown cadence -> invalid.
    RecordBracket br_unknown = bracket_from_cadence("yearly", "nearest", dt, 12);
    EXPECT_FALSE(br_unknown.valid);

    // Invalid (unparsed) datetime -> invalid regardless of cadence.
    SimDateTime bad_dt;  // valid == false
    RecordBracket br_bad = bracket_from_cadence("monthly", "nearest", bad_dt, 12);
    EXPECT_FALSE(br_bad.valid);

    // Cadence matching is case-insensitive: "MONTHLY" == "monthly".
    RecordBracket br_upper = bracket_from_cadence("MONTHLY", "NEAREST", dt, 12);
    EXPECT_TRUE(br_upper.valid);
    EXPECT_EQ(br_upper.i0, 6);  // July -> month-1 for a 12-record climatology
    EXPECT_EQ(br_upper.i1, 6);
}

// ============================================================================
// Tests for the decoded axis path, bracket_from_coords. These feed
// synthetic raw axes plus CF units/calendar strings (no AMIO handle) and check
// the decode -> absolute-time -> find_bracket flow. The reference sim date
// 2000-02-10 is exactly 40 days after a 2000-01-01 epoch.
// ============================================================================

TEST(CeceAxisDecode, DecodeDaysGregorian) {
    using namespace cece::detail;

    // "days since 2000-01-01" monthly start labels (2000 is a leap year:
    // Mar 1 = 60). Auto labeling shifts these coordinates to interval centers.
    const std::vector<double> raw = {0.0, 31.0, 60.0};
    SimDateTime dt = parse_sim_datetime("2000-02-10T00:00:00");

    RecordBracket lin = bracket_from_coords(raw, "days since 2000-01-01", "gregorian", dt, "linear");
    EXPECT_TRUE(lin.valid);
    EXPECT_EQ(lin.i0, 0);
    EXPECT_EQ(lin.i1, 1);
    EXPECT_NEAR(lin.weight, 0.8166666666666667, 1e-9);

    RecordBracket nr = bracket_from_coords(raw, "days since 2000-01-01", "gregorian", dt, "nearest");
    EXPECT_TRUE(nr.valid);
    EXPECT_EQ(nr.i0, 1);
    EXPECT_EQ(nr.i1, 1);
}

TEST(CeceAxisDecode, DecodeHoursUnitAndBlankCalendar) {
    using namespace cece::detail;

    // Same axis in hours; a blank calendar defaults to gregorian. The 'T' in
    // the reference and the sub-day scaling must both be handled.
    const std::vector<double> raw = {0.0, 744.0, 1440.0};  // 31 d, then +29 d, in hours
    SimDateTime dt = parse_sim_datetime("2000-02-10T00:00:00");

    RecordBracket lin = bracket_from_coords(raw, "hours since 2000-01-01T00:00:00", "", dt, "linear");
    EXPECT_TRUE(lin.valid);
    EXPECT_EQ(lin.i0, 0);
    EXPECT_EQ(lin.i1, 1);
    EXPECT_NEAR(lin.weight, 0.8166666666666667, 1e-9);
}

TEST(CeceAxisDecode, UnsupportedCalendarsDoNotDecodeAsGregorian) {
    using namespace cece::detail;

    const std::vector<double> raw = {0.0, 31.0, 60.0};
    const SimDateTime dt = parse_sim_datetime("2000-02-10T00:00:00");

    // julian and all_leap are real CF calendars TICK cannot honour. Silently
    // treating them as Gregorian gives a plausible but wrong record (julian is
    // 13 days from Gregorian today), so the axis is reported as undecodable.
    for (const char* cal : {"julian", "all_leap", "366_day", "not_a_calendar"}) {
        EXPECT_FALSE(bracket_from_coords(raw, "days since 2000-01-01", cal, dt, "linear").valid) << cal;
    }

    // The supported spellings still decode, including CF's default for an
    // absent attribute.
    for (const char* cal : {"", "standard", "gregorian", "proleptic_gregorian", "noleap", "360_day"}) {
        EXPECT_TRUE(bracket_from_coords(raw, "days since 2000-01-01", cal, dt, "linear").valid) << cal;
    }
}

TEST(CeceAxisDecode, SubSecondAxesAreUsable) {
    using namespace cece::detail;

    // Ten records 0.05 s apart. The old guard rejected any multi-record axis
    // spanning under a second, which threw away legitimate high-frequency data.
    std::vector<double> raw(10);
    for (int k = 0; k < 10; ++k) raw[k] = 0.05 * k;

    const SimDateTime dt = parse_sim_datetime("2000-01-01T00:00:00");
    const RecordBracket br = bracket_from_coords(raw, "seconds since 2000-01-01 00:00:00", "gregorian", dt, "nearest");
    ASSERT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 0);

    // A span below TICK's nanosecond resolution still cannot be a time axis.
    const std::vector<double> collapsed = {0.0, 1e-20, 2e-20};
    EXPECT_FALSE(bracket_from_coords(collapsed, "seconds since 2000-01-01 00:00:00", "gregorian", dt, "nearest").valid);
}

TEST(CeceAxisDecode, DecodeNoLeapCalendar) {
    using namespace cece::detail;

    // noleap calendar: February always has 28 days, so Mar 1 = day 59;
    // auto labeling treats the month-start coordinates as interval labels.
    const std::vector<double> raw = {0.0, 31.0, 59.0};
    SimDateTime dt = parse_sim_datetime("2000-02-10T00:00:00");

    RecordBracket lin = bracket_from_coords(raw, "days since 2000-01-01", "noleap", dt, "linear");
    EXPECT_TRUE(lin.valid);
    EXPECT_EQ(lin.i0, 0);
    EXPECT_EQ(lin.i1, 1);
    EXPECT_NEAR(lin.weight, 0.8305084745762712, 1e-9);
}

TEST(CeceAxisDecode, DecodeNonDecodableUnitsDegrade) {
    using namespace cece::detail;

    const std::vector<double> raw = {0.0, 1.0, 2.0};
    SimDateTime dt = parse_sim_datetime("2000-02-10T00:00:00");

    // Non-fixed unit (months/years) -> invalid so the caller degrades.
    EXPECT_FALSE(bracket_from_coords(raw, "months since 2000-01-01", "", dt, "linear").valid);
    EXPECT_FALSE(bracket_from_coords(raw, "years since 2000-01-01", "", dt, "linear").valid);
    // Missing / garbled units -> invalid.
    EXPECT_FALSE(bracket_from_coords(raw, "", "", dt, "linear").valid);
    EXPECT_FALSE(bracket_from_coords(raw, "time_counter", "", dt, "linear").valid);
    // Empty axis / invalid datetime -> invalid.
    EXPECT_FALSE(bracket_from_coords({}, "days since 2000-01-01", "", dt, "linear").valid);
    SimDateTime bad_dt;
    EXPECT_FALSE(bracket_from_coords(raw, "days since 2000-01-01", "", bad_dt, "linear").valid);
}

TEST(CeceAxisDecode, DecodeYearAlignRemap) {
    using namespace cece::detail;

    // File covers year 2000 (record 0). yearAlign=2020 means sim year 2020
    // aligns to the file's first year -> 2020-02-10 maps to 2000-02-10 (day 40).
    const std::vector<double> raw = {0.0, 31.0, 60.0};
    SimDateTime dt = parse_sim_datetime("2020-02-10T00:00:00");

    RecordBracket br = bracket_from_coords(raw, "days since 2000-01-01", "gregorian", dt, "linear", 2020);
    EXPECT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 0);
    EXPECT_EQ(br.i1, 1);
    EXPECT_NEAR(br.weight, 0.8166666666666667, 1e-9);
}

TEST(CeceAxisDecode, DecodeTaxmode) {
    using namespace cece::detail;

    // Jan-Mar 2000 file. Sim 2000-06-15 is 166 days in -> beyond day 60.
    const std::vector<double> raw = {0.0, 31.0, 60.0};
    SimDateTime dt = parse_sim_datetime("2000-06-15T00:00:00");

    EXPECT_FALSE(bracket_from_coords(raw, "days since 2000-01-01", "", dt, "nearest", 0, "limit").valid);

    RecordBracket ext = bracket_from_coords(raw, "days since 2000-01-01", "", dt, "nearest", 0, "extend");
    EXPECT_TRUE(ext.valid);
    EXPECT_EQ(ext.i0, 2);
    EXPECT_EQ(ext.i1, 2);

    // cycle: auto recognizes the month-start labels and shifts them to their
    // interval centers before wrapping the partial axis.
    RecordBracket cyc = bracket_from_coords(raw, "days since 2000-01-01", "", dt, "linear", 0, "cycle");
    EXPECT_TRUE(cyc.valid);
    EXPECT_EQ(cyc.i0, 2);
    EXPECT_EQ(cyc.i1, 0);
    EXPECT_NEAR(cyc.weight, 1.0 / 60.0, 1e-9);
}

// Direct tests for the shared generic bracketer that both the arithmetic and
// axis paths now delegate to. Times are already in a common unit (days here).
TEST(CeceFindBracket, BracketTimesDirect) {
    using namespace cece::detail;

    const std::vector<double> times = {0.0, 31.0, 60.0};

    // Linear: 40 falls between rec 1 (31) and rec 2 (60).
    RecordBracket lin = find_bracket(times, 40.0, /*linear=*/true, "extend");
    EXPECT_TRUE(lin.valid);
    EXPECT_EQ(lin.i0, 1);
    EXPECT_EQ(lin.i1, 2);
    EXPECT_NEAR(lin.weight, 9.0 / 29.0, 1e-9);

    // Nearest: 40 is closer to rec 1 (31) than rec 2 (60).
    RecordBracket nr = find_bracket(times, 40.0, /*linear=*/false, "extend");
    EXPECT_TRUE(nr.valid);
    EXPECT_EQ(nr.i0, 1);
    EXPECT_EQ(nr.i1, 1);

    // taxmode limit: out-of-range target -> invalid.
    EXPECT_FALSE(find_bracket(times, 166.0, true, "limit").valid);

    // taxmode cycle: the repeat period is 89 (the 60 span plus the trailing 29
    // interval), so 166 wraps to 77 -- inside that trailing interval, which
    // brackets the last record against the first of the next cycle.
    RecordBracket cyc = find_bracket(times, 166.0, true, "cycle");
    EXPECT_TRUE(cyc.valid);
    EXPECT_EQ(cyc.i0, 2);
    EXPECT_EQ(cyc.i1, 0);
    EXPECT_NEAR(cyc.weight, 17.0 / 29.0, 1e-9);

    // A target inside the recorded range is unaffected by the period.
    RecordBracket in_range = find_bracket(times, 46.0, true, "cycle");
    EXPECT_TRUE(in_range.valid);
    EXPECT_EQ(in_range.i0, 1);
    EXPECT_EQ(in_range.i1, 2);
    EXPECT_NEAR(in_range.weight, 15.0 / 29.0, 1e-9);

    // Single record and empty edge cases.
    RecordBracket single = find_bracket({5.0}, 99.0, true, "extend");
    EXPECT_TRUE(single.valid);
    EXPECT_EQ(single.i0, 0);
    EXPECT_EQ(single.i1, 0);
    EXPECT_FALSE(find_bracket({}, 0.0, true, "extend").valid);
}

TEST(CeceFindBracket, ExtendPastTheEndLandsFullyOnTheLastRecord) {
    using namespace cece::detail;

    // "extend" clamps the target onto the final record time, so the binary
    // search cannot advance past n-2 and the weight comes out at exactly 1.0.
    // The driver collapses that to a single read of the upper record; without
    // it every step past the end reads and blends two slabs to reproduce one.
    const std::vector<double> times = {0.0, 31.0, 60.0};
    const RecordBracket ext = find_bracket(times, 166.0, /*linear=*/true, "extend");
    ASSERT_TRUE(ext.valid);
    EXPECT_EQ(ext.i0, 1);
    EXPECT_EQ(ext.i1, 2);
    EXPECT_NEAR(ext.weight, 1.0, 1e-12);

    // Landing exactly on the final record does the same.
    const RecordBracket on_end = find_bracket(times, 60.0, /*linear=*/true, "extend");
    ASSERT_TRUE(on_end.valid);
    EXPECT_NEAR(on_end.weight, 1.0, 1e-12);

    // An interior record still resolves to weight 0 on its own index.
    const RecordBracket interior = find_bracket(times, 31.0, /*linear=*/true, "extend");
    ASSERT_TRUE(interior.valid);
    EXPECT_EQ(interior.i0, 1);
    EXPECT_NEAR(interior.weight, 0.0, 1e-12);
}

TEST(CeceFindBracket, RejectsUnorderedAxis) {
    using namespace cece::detail;

    // find_bracket binary-searches, so an out-of-order axis has no meaningful
    // answer; returning invalid lets the caller degrade instead of silently
    // resolving to the wrong record.
    const std::vector<double> unsorted = {0.0, 60.0, 31.0};
    EXPECT_FALSE(find_bracket(unsorted, 40.0, true, "extend").valid);
    EXPECT_FALSE(find_bracket(unsorted, 40.0, false, "cycle").valid);

    const SimDateTime dt = parse_sim_datetime("2000-02-10T00:00:00");
    EXPECT_FALSE(bracket_from_coords(unsorted, "days since 2000-01-01", "gregorian", dt, "linear").valid);

    // Repeated stamps are still ordered, so they stay usable.
    const std::vector<double> repeated = {0.0, 31.0, 31.0, 60.0};
    const RecordBracket br = find_bracket(repeated, 40.0, true, "extend");
    EXPECT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 2);
    EXPECT_EQ(br.i1, 3);
    EXPECT_NEAR(br.weight, 9.0 / 29.0, 1e-9);
}

TEST(CeceAxisDecode, DecodeRejectsDegenerateAxisSpan) {
    using namespace cece::detail;

    const SimDateTime dt = parse_sim_datetime("2000-02-10T00:00:00");

    // Several records at the same instant carry no time information.
    EXPECT_FALSE(bracket_from_coords({5.0, 5.0, 5.0}, "days since 2000-01-01", "gregorian", dt, "nearest").valid);

    // A single-record file is still fine -- there is nothing to bracket.
    EXPECT_TRUE(bracket_from_coords({5.0}, "days since 2000-01-01", "gregorian", dt, "nearest").valid);
}

TEST(CeceAxisDecode, DecodeRejectsNonFiniteOrOverflowingAxis) {
    using namespace cece::detail;

    // Values with no nanosecond representation degrade to the arithmetic path
    // rather than being rounded into an arbitrary record index.
    const SimDateTime dt = parse_sim_datetime("2000-01-02T05:00:00");
    const double nan = std::numeric_limits<double>::quiet_NaN();

    std::vector<double> interior_nan = two_day_hourly_axis();
    interior_nan[10] = nan;
    const RecordBracket a = bracket_from_coords(interior_nan, kTwoDayHourlyUnits, "gregorian", dt, "nearest");
    EXPECT_FALSE(a.valid);
    EXPECT_FALSE(a.out_of_range);

    // netCDF's default double fill, as an unwritten trailing record reads back.
    std::vector<double> filled = two_day_hourly_axis();
    filled.back() = 9.969209968386869e36;
    const RecordBracket b = bracket_from_coords(filled, kTwoDayHourlyUnits, "gregorian", dt, "nearest");
    EXPECT_FALSE(b.valid);
    EXPECT_FALSE(b.out_of_range);

    // CF bounds go through the same conversion.
    std::vector<double> bounds;
    for (int k = 0; k < 48; ++k) {
        bounds.push_back(k);
        bounds.push_back(k + 1);
    }
    bounds[20] = nan;
    EXPECT_FALSE(bracket_from_coords(two_day_hourly_axis(), kTwoDayHourlyUnits, "gregorian", dt, "nearest", 0, "", "auto", bounds).valid);
}

TEST(CeceAxisDecode, DecodeRejectsAReferenceTickCannotRepresent) {
    using namespace cece::detail;

    // The records are 1750-01-01..03, but TICK cannot place a 1700 reference.
    // Degrading beats decoding every record from a silently wrapped epoch.
    const std::vector<double> raw = {18262.0, 18263.0, 18264.0};
    const SimDateTime dt = parse_sim_datetime("1750-01-02T00:00:00");
    const RecordBracket br = bracket_from_coords(raw, "days since 1700-01-01", "gregorian", dt, "nearest");
    EXPECT_FALSE(br.valid);
    EXPECT_FALSE(br.out_of_range);
}

TEST(CeceAxisDecode, DecodeAcceptsFirstRecordBeyondTheDurationRange) {
    using namespace cece::detail;

    // 1750 and 2043 are both TICK dates, but 293 years apart is more than an
    // int64 nanosecond duration holds. Only the absolute timestamps must fit.
    const auto day_number = [](int y, int m, int d) {
        return tick::Gregorian_Calendar::to_time_point(tick::Date_Time{y, m, d, 0, 0, 0, 0}).nanos() / tick::nanos_per_day;
    };
    const double first = static_cast<double>(day_number(2043, 1, 1) - day_number(1750, 1, 1));
    std::vector<double> raw(365);
    for (int k = 0; k < 365; ++k) raw[k] = first + k;

    const char* units = "days since 1750-01-01 00:00:00";
    const SimDateTime march = parse_sim_datetime("2043-03-01T00:00:00");
    const RecordBracket centered = bracket_from_coords(raw, units, "gregorian", march, "nearest", 0, "limit", "center");
    ASSERT_TRUE(centered.valid);
    EXPECT_EQ(centered.i0, 59);

    // "auto" must still read the midnight stamps as interval starts, centring
    // each record at noon: 18:00 is 6 h past Mar 1's centre and 18 h short of
    // Mar 2's, where an instantaneous reading would pick Mar 2.
    const SimDateTime evening = parse_sim_datetime("2043-03-01T18:00:00");
    const RecordBracket inferred = bracket_from_coords(raw, units, "gregorian", evening, "nearest", 0, "limit", "auto");
    ASSERT_TRUE(inferred.valid);
    EXPECT_EQ(inferred.i0, 59);
}

TEST(CeceAxisDecode, DecodeSimTimeFartherFromTheFileThanAnInt64Duration) {
    using namespace cece::detail;

    // A 1750 file driving a 2043 run: both are TICK dates, but they are further
    // apart than an int64 nanosecond duration holds.
    const std::vector<double> raw = two_day_hourly_axis();
    const char* units = "hours since 1750-01-01 00:00:00";
    const SimDateTime later = parse_sim_datetime("2043-01-02T05:00:00");

    const RecordBracket ext = bracket_from_coords(raw, units, "gregorian", later, "nearest", 0, "extend", "center");
    ASSERT_TRUE(ext.valid);
    EXPECT_EQ(ext.i0, 47);

    const RecordBracket lim = bracket_from_coords(raw, units, "gregorian", later, "nearest", 0, "limit", "center");
    EXPECT_FALSE(lim.valid);
    EXPECT_TRUE(lim.out_of_range);

    // 107017 days separate the two midnights, an odd count, so the 48-hour cycle is on its second day.
    const RecordBracket cyc = bracket_from_coords(raw, units, "gregorian", later, "nearest", 0, "cycle", "center");
    ASSERT_TRUE(cyc.valid);
    EXPECT_EQ(cyc.i0, 29);

    // The mirror case: a file near the top of TICK's range and a run near the bottom.
    const SimDateTime earlier = parse_sim_datetime("1750-06-01T00:00:00");
    const RecordBracket held = bracket_from_coords(raw, "hours since 2300-01-01 00:00:00", "gregorian", earlier, "nearest", 0, "extend", "center");
    ASSERT_TRUE(held.valid);
    EXPECT_EQ(held.i0, 0);
}

TEST(CeceAxisDecode, CycleRejectsAPeriodBeyondAnInt64Duration) {
    using namespace cece::detail;

    // Two records 200 years apart infer a 400-year cycle, which no int64
    // duration holds. Only "cycle" needs the period. The last record covers
    // up to 2100-04-10 (half the spacing past its stamp), so 2150 is outside.
    const char* units = "days since 1800-01-01 00:00:00";
    const std::vector<double> raw = {0.0, 73148.0};  // 1800-01-01 and 2000-04-10
    const SimDateTime dt = parse_sim_datetime("2150-01-01T00:00:00");

    const RecordBracket cyc = bracket_from_coords(raw, units, "gregorian", dt, "nearest", 0, "cycle", "center");
    EXPECT_FALSE(cyc.valid);
    EXPECT_FALSE(cyc.out_of_range);

    const RecordBracket ext = bracket_from_coords(raw, units, "gregorian", dt, "nearest", 0, "extend", "center");
    ASSERT_TRUE(ext.valid);
    EXPECT_EQ(ext.i0, 1);
}

TEST(CeceAxisDecode, IntervalLabelRejectsACentreBeyondTickRange) {
    using namespace cece::detail;

    // TICK's range ends in April 2318. A start label mirrors the final 7.5-year
    // spacing half past the last stamp, to 2321; the records themselves, and
    // the annual-cycle probe one span on from 2310, stay inside it.
    const auto day_number = [](int y, int m, int d) {
        return tick::Gregorian_Calendar::to_time_point(tick::Date_Time{y, m, d, 0, 0, 0, 0}).nanos() / tick::nanos_per_day;
    };
    const char* units = "days since 2026-01-01 00:00:00";
    const std::vector<double> raw = {static_cast<double>(day_number(2310, 1, 1)), static_cast<double>(day_number(2317, 7, 1))};
    const SimDateTime dt = parse_sim_datetime("2300-01-01T00:00:00");

    const RecordBracket started = bracket_from_coords(raw, units, "gregorian", dt, "nearest", 0, "extend", "start");
    EXPECT_FALSE(started.valid);
    EXPECT_FALSE(started.out_of_range);

    const RecordBracket centered = bracket_from_coords(raw, units, "gregorian", dt, "nearest", 0, "extend", "center");
    ASSERT_TRUE(centered.valid);
    EXPECT_EQ(centered.i0, 0);
}

// ============================================================================
// Dated hourly meteorology: a file holding 48 hourly records (two full days)
// driving a two-day run must resolve each simulation hour to the record for
// that absolute date-hour, so day 2 reads records 24-47 rather than replaying
// day 1. This is the "series" cadence, not "hourly" which is for a single profile.
//
// Sim times are whole hours and the records are hourly, so every target lands
// exactly on a record and nearest-neighbour is the meaningful assertion.
// ============================================================================

TEST(CeceAxisDecode, SeriesHourlyTwoDayFileWalksAllRecords) {
    using namespace cece::detail;

    const std::vector<double> raw = two_day_hourly_axis();

    for (int k = 0; k < 48; ++k) {
        char iso[32];
        std::snprintf(iso, sizeof(iso), "2000-01-%02dT%02d:00:00", 1 + k / 24, k % 24);

        const SimDateTime dt = parse_sim_datetime(iso);
        ASSERT_TRUE(dt.valid) << iso;

        const RecordBracket br = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", dt, "nearest");
        ASSERT_TRUE(br.valid) << iso;
        EXPECT_EQ(br.i0, k) << iso;
        EXPECT_EQ(br.i1, k) << iso;
    }
}

TEST(CeceAxisDecode, SeriesHourlyDiffersFromHourlyProfile) {
    using namespace cece::detail;

    const std::vector<double> raw = two_day_hourly_axis();
    const SimDateTime day1 = parse_sim_datetime("2000-01-01T05:00:00");
    const SimDateTime day2 = parse_sim_datetime("2000-01-02T05:00:00");

    // series: 05Z on the second day advances to that day's own record.
    EXPECT_EQ(bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", day1, "nearest").i0, 5);
    EXPECT_EQ(bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", day2, "nearest").i0, 29);

    // hourly profile: preserved repeating hour-of-day, so both days give record 5.
    EXPECT_EQ(bracket_from_cadence("hourly", "nearest", day1, 48).i0, 5);
    EXPECT_EQ(bracket_from_cadence("hourly", "nearest", day2, 48).i0, 5);
}

TEST(CeceAxisDecode, SeriesHourlyRunOutlastsFile) {
    using namespace cece::detail;

    const std::vector<double> raw = two_day_hourly_axis();
    // A third day is past the final record (53 h > 47 h).
    const SimDateTime day3 = parse_sim_datetime("2000-01-03T05:00:00");

    // limit: a run that outlasts the file is reported as unresolvable.
    EXPECT_FALSE(bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", day3, "nearest", 0, "limit").valid);

    // extend: hold the last record.
    const RecordBracket ext = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", day3, "nearest", 0, "extend");
    ASSERT_TRUE(ext.valid);
    EXPECT_EQ(ext.i0, 47);

    // cycle (default): a 48-record hourly file repeats with a 48-hour period,
    // so hour 53 of the run resolves to record 53 % 48 == 5.
    const RecordBracket cyc = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", day3, "nearest", 0, "cycle");
    ASSERT_TRUE(cyc.valid);
    EXPECT_EQ(cyc.i0, 5);

    // The whole third day replays the first day record-for-record, with no
    // drift at the seam that a period of 47 h would introduce.
    for (int h = 0; h < 24; ++h) {
        char iso[32];
        std::snprintf(iso, sizeof(iso), "2000-01-03T%02d:00:00", h);
        const SimDateTime dt = parse_sim_datetime(iso);
        ASSERT_TRUE(dt.valid) << iso;
        const RecordBracket br = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", dt, "nearest", 0, "cycle");
        ASSERT_TRUE(br.valid) << iso;
        EXPECT_EQ(br.i0, h) << iso;
    }
}

// ============================================================================
// Sub-hourly simulation times. SimDateTime must carry minutes and seconds all
// the way through to the record lookup; truncating to the hour silently reads
// the wrong record (or the wrong interpolation weight) on sub-hourly axes.
// ============================================================================

TEST(CeceSimDateTime, ParseKeepsMinutesAndSeconds) {
    using namespace cece::detail;

    const SimDateTime dt = parse_sim_datetime("2000-01-01T00:40:30");
    ASSERT_TRUE(dt.valid);
    EXPECT_EQ(dt.hour, 0);
    EXPECT_EQ(dt.minute, 40);
    EXPECT_EQ(dt.second, 30);
}

TEST(CeceAxisDecode, DecodeSubHourlySimTimeOnHourlyAxis) {
    using namespace cece::detail;

    const std::vector<double> raw = two_day_hourly_axis();

    // nearest: 00:40 is closer to the 01Z record than to 00Z. Truncating to the
    // hour would keep record 0.
    const SimDateTime late = parse_sim_datetime("2000-01-01T00:40:00");
    const RecordBracket nr = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", late, "nearest");
    ASSERT_TRUE(nr.valid);
    EXPECT_EQ(nr.i0, 1);

    // linear: half past the hour blends the bracketing records evenly. Under
    // hour truncation the weight would collapse to 0.
    const SimDateTime half = parse_sim_datetime("2000-01-01T00:30:00");
    const RecordBracket lin = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", half, "linear");
    ASSERT_TRUE(lin.valid);
    EXPECT_EQ(lin.i0, 0);
    EXPECT_EQ(lin.i1, 1);
    EXPECT_NEAR(lin.weight, 0.5, 1e-9);
}

TEST(CeceAxisDecode, DecodeQuarterHourlyAxis) {
    using namespace cece::detail;

    // Six 15-minute records covering 00:00 .. 01:15.
    std::vector<double> raw(6);
    for (int k = 0; k < 6; ++k) raw[k] = 15.0 * k;
    const char* units = "minutes since 2000-01-01 00:00:00";

    // Every quarter-hour stamp lands exactly on its own record; hour truncation
    // would collapse the first four onto record 0.
    const char* stamps[] = {"2000-01-01T00:00:00", "2000-01-01T00:15:00", "2000-01-01T00:30:00",
                            "2000-01-01T00:45:00", "2000-01-01T01:00:00", "2000-01-01T01:15:00"};
    for (int k = 0; k < 6; ++k) {
        const SimDateTime dt = parse_sim_datetime(stamps[k]);
        ASSERT_TRUE(dt.valid) << stamps[k];
        const RecordBracket br = bracket_from_coords(raw, units, "gregorian", dt, "nearest");
        ASSERT_TRUE(br.valid) << stamps[k];
        EXPECT_EQ(br.i0, k) << stamps[k];
    }

    // Seconds count as well: 00:37:30 sits midway between records 2 and 3.
    const SimDateTime dt = parse_sim_datetime("2000-01-01T00:37:30");
    const RecordBracket lin = bracket_from_coords(raw, units, "gregorian", dt, "linear");
    ASSERT_TRUE(lin.valid);
    EXPECT_EQ(lin.i0, 2);
    EXPECT_EQ(lin.i1, 3);
    EXPECT_NEAR(lin.weight, 0.5, 1e-9);
}

TEST(CeceCadenceArithmetic, SubHourlyRefinesArithmeticFraction) {
    using namespace cece::detail;

    // Daily mid-day convention: 06:00 and 06:30 must not produce the same weight.
    const RecordBracket at_0600 = bracket_from_cadence("daily", "linear", parse_sim_datetime("2026-06-15T06:00:00"), 365);
    const RecordBracket at_0630 = bracket_from_cadence("daily", "linear", parse_sim_datetime("2026-06-15T06:30:00"), 365);
    ASSERT_TRUE(at_0600.valid);
    ASSERT_TRUE(at_0630.valid);
    EXPECT_EQ(at_0600.i0, 164);
    EXPECT_EQ(at_0600.i1, 165);
    EXPECT_NEAR(at_0600.weight, 6.0 / 24.0 + 0.5, 1e-9);
    EXPECT_NEAR(at_0630.weight, 6.5 / 24.0 + 0.5, 1e-9);

    // Monthly mid-month convention: June 16 00:36 is just past the mid-month
    // midpoint, which hour truncation would report as exactly on it.
    const RecordBracket mon = bracket_from_cadence("monthly", "linear", parse_sim_datetime("2020-06-16T00:36:00"), 12);
    ASSERT_TRUE(mon.valid);
    EXPECT_EQ(mon.i0, 5);
    EXPECT_EQ(mon.i1, 6);
    EXPECT_NEAR(mon.weight, (0.6 / 24.0) / 30.0, 1e-12);
}

TEST(CeceAxisDecode, DecodeRejectsIntegerAxisMisreadAsFloat) {
    using namespace cece::detail;

    // CF time coordinates are commonly stored as integers. Reading an int32
    // "hours since ..." axis as float32 is the failure this guards: the bit
    // patterns of ascending non-negative integers are themselves ascending
    // floats, so the axis still looks ordered, but every value collapses to a
    // denormal and the whole file decodes to a single instant.
    std::vector<double> misread(48);
    for (int k = 0; k < 48; ++k) {
        const std::int32_t stored = k;
        float reinterpreted = 0.0f;
        std::memcpy(&reinterpreted, &stored, sizeof(reinterpreted));
        misread[k] = static_cast<double>(reinterpreted);
    }
    // Ordering alone does not reveal the misread -- the span guard is what does.
    ASSERT_TRUE(std::is_sorted(misread.begin(), misread.end()));

    const SimDateTime dt = parse_sim_datetime("2000-01-02T05:00:00");
    EXPECT_FALSE(bracket_from_coords(misread, kTwoDayHourlyUnits, "gregorian", dt, "nearest").valid);

    // The same axis with the correct numeric type resolves normally.
    const RecordBracket ok = bracket_from_coords(two_day_hourly_axis(), kTwoDayHourlyUnits, "gregorian", dt, "nearest");
    ASSERT_TRUE(ok.valid);
    EXPECT_EQ(ok.i0, 29);
}

TEST(CeceAxisDecode, DecodeIntegerTimeAxis) {
    using namespace cece::detail;

    // int32 "hours since ..." is a common CF encoding. Widening through the
    // view's dtype gives the same answer a float64 axis would.
    std::vector<std::int32_t> stored(48);
    for (int k = 0; k < 48; ++k) stored[k] = k;

    std::vector<double> decoded;
    ASSERT_TRUE(widen_amio_elements(stored.data(), AMIO_DTYPE_I32, stored.size(), 1.0, 0.0, decoded));
    EXPECT_EQ(decoded, two_day_hourly_axis());

    const SimDateTime dt = parse_sim_datetime("2000-01-02T05:00:00");
    const RecordBracket br = bracket_from_coords(decoded, kTwoDayHourlyUnits, "gregorian", dt, "nearest");
    ASSERT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 29);
}

TEST(CeceAxisDecode, DecodePackedTimeAxis) {
    using namespace cece::detail;

    // Stored as int16 half-hour counts with scale_factor 0.5, so record k is
    // hour k on a "hours since" axis.
    std::vector<std::int16_t> stored(48);
    for (int k = 0; k < 48; ++k) stored[k] = static_cast<std::int16_t>(2 * k);

    std::vector<double> decoded;
    ASSERT_TRUE(widen_amio_elements(stored.data(), AMIO_DTYPE_I16, stored.size(), 0.5, 0.0, decoded));
    EXPECT_NEAR(decoded[29], 29.0, 1e-12);

    // 04:00 rather than an odd hour so that neither axis leaves the stamp
    // equidistant between two records, where the answer is a tie-break.
    const SimDateTime dt = parse_sim_datetime("2000-01-02T04:00:00");
    const RecordBracket br = bracket_from_coords(decoded, kTwoDayHourlyUnits, "gregorian", dt, "nearest");
    ASSERT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 28);

    // Ignoring the packing would put every record at twice its true hour, so
    // the same stamp would land on record 14 instead.
    std::vector<double> unscaled;
    ASSERT_TRUE(widen_amio_elements(stored.data(), AMIO_DTYPE_I16, stored.size(), 1.0, 0.0, unscaled));
    const RecordBracket wrong = bracket_from_coords(unscaled, kTwoDayHourlyUnits, "gregorian", dt, "nearest");
    ASSERT_TRUE(wrong.valid);
    EXPECT_EQ(wrong.i0, 14);
}

TEST(CeceLocalWeekly, EpochSecondsMatchKnownInstant) {
    using namespace cece::detail;
    EXPECT_EQ(sim_datetime_epoch_secs(parse_sim_datetime("2026-01-15T06:00:00")), 1768456800);
    EXPECT_EQ(sim_datetime_epoch_secs(parse_sim_datetime("1970-01-01T00:00:01")), 1);
}

TEST(CeceLocalWeekly, RecordIsMondayZeroAndFollowsLocalDate) {
    using namespace cece::detail;
    constexpr std::int64_t kHour = 3600;
    const std::int64_t monday_0200 = sim_datetime_epoch_secs(parse_sim_datetime("2026-01-12T02:00:00"));
    EXPECT_EQ(weekly_record_from_local_secs(monday_0200), 0);
    // UTC-8 is still Sunday evening when it is Monday 02:00Z.
    EXPECT_EQ(weekly_record_from_local_secs(monday_0200 - 8 * kHour), 6);
    // UTC+12 is already Monday 14:00; UTC+22h would be Tuesday.
    EXPECT_EQ(weekly_record_from_local_secs(monday_0200 + 12 * kHour), 0);
    EXPECT_EQ(weekly_record_from_local_secs(monday_0200 + 22 * kHour), 1);
    // Sunday UTC is the last record.
    EXPECT_EQ(weekly_record_from_local_secs(sim_datetime_epoch_secs(parse_sim_datetime("2026-01-18T12:00:00"))), 6);
}

TEST(CeceLocalWeekly, WindowIsUtcDayAndNeighbours) {
    using namespace cece::detail;
    // 2026-01-15 is a Thursday (record 3).
    EXPECT_EQ(weekly_record_window(parse_sim_datetime("2026-01-15T06:00:00")), (std::array<int, 3>{2, 3, 4}));
    // Monday wraps back to Sunday, Sunday wraps forward to Monday.
    EXPECT_EQ(weekly_record_window(parse_sim_datetime("2026-01-12T00:00:00")), (std::array<int, 3>{6, 0, 1}));
    EXPECT_EQ(weekly_record_window(parse_sim_datetime("2026-01-18T00:00:00")), (std::array<int, 3>{5, 6, 0}));
}

TEST(CeceLocalWeekly, WindowCoversEveryOffsetAtEveryInstant) {
    using namespace cece::detail;
    // Every quarter-hour of a week against every quarter-hour offset in [-12h, +14h].
    const std::int64_t week_start = sim_datetime_epoch_secs(parse_sim_datetime("2026-01-12T00:00:00"));
    constexpr std::int64_t kQuarter = 900;
    for (std::int64_t utc = week_start; utc < week_start + 7 * 86400; utc += kQuarter) {
        const int day_index = static_cast<int>((utc - week_start) / 86400);
        SimDateTime dt;
        dt.day_of_week = day_index % 7 + 1;  // week_start is a Monday
        const std::array<int, 3> window = weekly_record_window(dt);
        for (std::int64_t offset = -12 * 3600; offset <= 14 * 3600; offset += kQuarter) {
            const int record = weekly_record_from_local_secs(utc + offset);
            EXPECT_NE(std::find(window.begin(), window.end(), record), window.end()) << "utc=" << utc << " offset=" << offset << " record=" << record;
        }
    }
}

TEST(CeceLocalWeekly, ComposePicksEachCellsLocalWeekdayRecord) {
    using namespace cece::detail;
    constexpr int kNx = 4;
    constexpr int kNy = 2;
    constexpr int kLevels = 2;
    constexpr std::int64_t kHour = 3600;
    // Record r holds r + 1 at level 0 and 100 * (r + 1) at level 1, everywhere.
    const std::size_t band_spatial = kNx * kNy;
    std::vector<std::vector<double>> bands(7, std::vector<double>(kLevels * band_spatial));
    std::array<const double*, 7> records{};
    for (int r = 0; r < 7; ++r) {
        std::fill_n(bands[r].begin(), band_spatial, r + 1.0);
        std::fill_n(bands[r].begin() + band_spatial, band_spatial, 100.0 * (r + 1));
        records[r] = bands[r].data();
    }
    // Columns: UTC-8, UTC, UTC+5:45, UTC+14; both rows identical.
    const std::array<std::int64_t, kNx> offsets = {-8 * kHour, 0, 5 * kHour + 2700, 14 * kHour};
    const auto offset_at = [&](int i, int) { return offsets[static_cast<std::size_t>(i)]; };

    // Monday 2026-01-12 20:00Z: only UTC+5:45 and UTC+14 are past midnight (Tuesday).
    std::vector<double> out;
    std::string error;
    ASSERT_TRUE(compose_local_weekly_band(records, offset_at, sim_datetime_epoch_secs(parse_sim_datetime("2026-01-12T20:00:00")), kNx, kNy, kLevels,
                                          out, error))
        << error;
    ASSERT_EQ(out.size(), kLevels * band_spatial);
    const std::array<double, kNx> expected_level0 = {1.0, 1.0, 2.0, 2.0};
    for (int j = 0; j < kNy; ++j) {
        for (int i = 0; i < kNx; ++i) {
            EXPECT_DOUBLE_EQ(out[j * kNx + i], expected_level0[i]) << "i=" << i << " j=" << j;
            EXPECT_DOUBLE_EQ(out[band_spatial + j * kNx + i], 100.0 * expected_level0[i]) << "i=" << i << " j=" << j;
        }
    }

    // Monday 2026-01-12 02:00Z: UTC-8 is still Sunday (record 6), the rest are Monday.
    ASSERT_TRUE(compose_local_weekly_band(records, offset_at, sim_datetime_epoch_secs(parse_sim_datetime("2026-01-12T02:00:00")), kNx, kNy, kLevels,
                                          out, error))
        << error;
    const std::array<double, kNx> expected_early = {7.0, 1.0, 1.0, 1.0};
    for (int i = 0; i < kNx; ++i) EXPECT_DOUBLE_EQ(out[i], expected_early[i]) << "i=" << i;
}

TEST(CeceLocalWeekly, ComposeWithZeroOffsetsMatchesUtcRecord) {
    using namespace cece::detail;
    const SimDateTime dt = parse_sim_datetime("2026-01-15T06:00:00");  // Thursday -> record 3
    std::vector<double> record(6, 0.0);
    for (std::size_t k = 0; k < record.size(); ++k) record[k] = 0.25 * static_cast<double>(k) + 1.0;
    std::array<const double*, 7> records{};
    records[static_cast<std::size_t>(dt.day_of_week - 1)] = record.data();

    std::vector<double> out;
    std::string error;
    ASSERT_TRUE(compose_local_weekly_band(
        records, [](int, int) { return std::int64_t{0}; }, sim_datetime_epoch_secs(dt), 3, 2, 1, out, error))
        << error;
    EXPECT_EQ(out, record);
}

TEST(CeceLocalWeekly, ComposeFailsWhenRecordOutsideWindowIsNeeded) {
    using namespace cece::detail;
    const SimDateTime dt = parse_sim_datetime("2026-01-15T06:00:00");
    std::vector<double> record(1, 1.0);
    std::array<const double*, 7> records{};
    for (const int r : weekly_record_window(dt)) records[static_cast<std::size_t>(r)] = record.data();

    // A corrupt 3-day offset lands two local days ahead, beyond the loaded window.
    std::vector<double> out;
    std::string error;
    EXPECT_FALSE(
        compose_local_weekly_band(records, [](int, int) { return std::int64_t{3 * 86400}; }, sim_datetime_epoch_secs(dt), 1, 1, 1, out, error));
    EXPECT_NE(error.find("259200"), std::string::npos) << error;
}

TEST(CeceStreamConfigValidation, LocalTimeRequiresWeeklyNearest) {
    using namespace cece::detail;
    EXPECT_NO_THROW(validate_stream_local_time("weekly", "nearest", ""));
    EXPECT_NO_THROW(validate_stream_local_time("Weekly", "", ""));
    EXPECT_THROW(validate_stream_local_time("hourly", "nearest", ""), std::invalid_argument);
    EXPECT_THROW(validate_stream_local_time("", "nearest", ""), std::invalid_argument);
    EXPECT_THROW(validate_stream_local_time("weekly", "linear", ""), std::invalid_argument);
}

TEST(CeceMergedAxis, RebaseExpressesAnotherFilesAxisInCommonUnits) {
    using namespace cece::detail;
    TimeAxis day2;
    day2.values = {0.0, 1.0, 23.0};
    day2.bounds = {0.0, 1.0, 1.0, 2.0, 23.0, 24.0};
    day2.units = "hours since 2019-03-22 00:00:00";
    day2.valid = true;
    ASSERT_TRUE(rebase_time_axis(day2, "hours since 2019-03-21 00:00:00"));
    EXPECT_EQ(day2.values, (std::vector<double>{24.0, 25.0, 47.0}));
    EXPECT_EQ(day2.bounds, (std::vector<double>{24.0, 25.0, 25.0, 26.0, 47.0, 48.0}));

    TimeAxis in_days;
    in_days.values = {1.5};
    in_days.units = "days since 2019-03-21";
    ASSERT_TRUE(rebase_time_axis(in_days, "hours since 2019-03-21 00:00:00"));
    EXPECT_EQ(in_days.values, (std::vector<double>{36.0}));

    TimeAxis undecodable;
    undecodable.values = {0.0};
    undecodable.units = "months since 2019-01-01";
    EXPECT_FALSE(rebase_time_axis(undecodable, "hours since 2019-03-21 00:00:00"));

    // A value out of range fails the whole rebase and leaves the axis as it was.
    TimeAxis out_of_range;
    out_of_range.values = {0.0, 1.0e12};
    out_of_range.bounds = {0.0, 1.0, 1.0e12, 1.0e12 + 1.0};
    out_of_range.units = "hours since 2019-03-22 00:00:00";
    const TimeAxis original = out_of_range;
    EXPECT_FALSE(rebase_time_axis(out_of_range, "hours since 2019-03-21 00:00:00"));
    EXPECT_EQ(out_of_range.values, original.values);
    EXPECT_EQ(out_of_range.bounds, original.bounds);
    EXPECT_EQ(out_of_range.units, original.units);
}

TEST(CeceMergedAxis, RebaseHandlesReferencesMoreThan292YearsApart) {
    using namespace cece::detail;
    // Both dates are representable, but they are further apart than int64
    // nanoseconds can span.
    TimeAxis day2;
    day2.values = {0.0, 12.0};
    day2.units = "hours since 2043-01-02 00:00:00";
    day2.calendar = "gregorian";
    ASSERT_TRUE(rebase_time_axis(day2, "days since 1750-01-01"));
    EXPECT_EQ(day2.values, (std::vector<double>{107017.0, 107017.5}));

    const std::vector<double> merged = {107016.0, 107016.5, 107017.0, 107017.5};
    const RecordBracket bracket =
        bracket_from_coords(merged, "days since 1750-01-01", "gregorian", parse_sim_datetime("2043-01-02T03:00:00"), "linear", 0, "limit");
    ASSERT_TRUE(bracket.valid);
    EXPECT_EQ(bracket.i0, 2);
    EXPECT_EQ(bracket.i1, 3);
    EXPECT_DOUBLE_EQ(bracket.weight, 0.25);
}

TEST(CeceMergedAxis, LocateReportsTheSideOutsideTheRecords) {
    using namespace cece::detail;
    const std::string units = "hours since 2019-03-21 00:00:00";
    std::vector<double> hourly(24);
    for (int k = 0; k < 24; ++k) hourly[k] = k;
    EXPECT_EQ(locate_in_axis(hourly, units, "", parse_sim_datetime("2019-03-21T05:30:00")), 0);
    EXPECT_EQ(locate_in_axis(hourly, units, "", parse_sim_datetime("2019-03-21T23:30:00")), 1);
    EXPECT_EQ(locate_in_axis(hourly, units, "", parse_sim_datetime("2019-03-20T23:30:00")), -1);
    EXPECT_FALSE(locate_in_axis(hourly, "months since 2019-01-01", "", parse_sim_datetime("2019-03-21T05:00:00")).has_value());

    // A single record covers only its own instant, so a day-centered daily
    // record at 06Z needs the previous day's file.
    EXPECT_EQ(locate_in_axis({12.0}, units, "", parse_sim_datetime("2019-03-21T06:00:00")), -1);
    // Start-labeled daily records are centered at midday.
    EXPECT_EQ(locate_in_axis({0.0, 24.0, 48.0}, units, "", parse_sim_datetime("2019-03-22T06:00:00"), "start"), 0);
    EXPECT_EQ(locate_in_axis({0.0, 24.0}, units, "", parse_sim_datetime("2019-03-21T06:00:00"), "start"), -1);
    // The last start-labeled record's center depends on the next file's first
    // stamp, so a time past the second-last center needs that file; likewise
    // the first end-labeled record and the previous file.
    EXPECT_EQ(locate_in_axis({0.0, 24.0}, units, "", parse_sim_datetime("2019-03-22T06:00:00"), "start"), 1);
    EXPECT_EQ(locate_in_axis({0.0, 1.0, 2.0}, units, "", parse_sim_datetime("2019-03-21T00:45:00"), "start"), 0);
    EXPECT_EQ(locate_in_axis({0.0, 1.0, 2.0}, units, "", parse_sim_datetime("2019-03-21T01:45:00"), "start"), 1);
    EXPECT_EQ(locate_in_axis({0.0, 1.0, 2.0}, units, "", parse_sim_datetime("2019-03-21T00:15:00"), "end"), -1);
    EXPECT_EQ(locate_in_axis({0.0, 1.0, 2.0}, units, "", parse_sim_datetime("2019-03-21T01:15:00"), "end"), 0);
}

TEST(CeceMergedAxis, MergedDailyFilesBracketLikeOneConcatenatedFile) {
    using namespace cece::detail;
    // Two daily files of hourly records, each referenced to its own midnight.
    TimeAxis day1, day2;
    for (int k = 0; k < 24; ++k) {
        day1.values.push_back(k);
        day2.values.push_back(k);
    }
    day1.units = "hours since 2019-03-21 00:00:00";
    day2.units = "hours since 2019-03-22 00:00:00";
    ASSERT_TRUE(rebase_time_axis(day2, day1.units));
    std::vector<double> merged = day1.values;
    merged.insert(merged.end(), day2.values.begin(), day2.values.end());

    std::vector<double> concatenated(48);
    for (int k = 0; k < 48; ++k) concatenated[k] = k;
    for (const char* when : {"2019-03-21T18:00:00", "2019-03-21T23:30:00", "2019-03-22T00:00:00", "2019-03-22T06:15:00"}) {
        const SimDateTime dt = parse_sim_datetime(when);
        const RecordBracket a = bracket_from_coords(merged, day1.units, "", dt, "linear", 0, "limit");
        const RecordBracket b = bracket_from_coords(concatenated, day1.units, "", dt, "linear", 0, "limit");
        ASSERT_TRUE(a.valid) << when;
        EXPECT_EQ(a.i0, b.i0) << when;
        EXPECT_EQ(a.i1, b.i1) << when;
        EXPECT_EQ(a.weight, b.weight) << when;
    }
}

TEST(CeceIntervalCoverage, LimitNearestReachesTheEndRecordsIntervals) {
    using namespace cece::detail;
    const auto nearest = [](const std::vector<double>& raw, const char* units, const char* when, const std::string& label,
                            const std::vector<double>& bounds = {}) {
        return bracket_from_coords(raw, units, "gregorian", parse_sim_datetime(when), "nearest", 0, "limit", label, bounds);
    };
    const auto expect_record = [](const RecordBracket& br, int record, const char* what) {
        EXPECT_TRUE(br.valid) << what;
        EXPECT_FALSE(br.out_of_range) << what;
        EXPECT_EQ(br.i0, record) << what;
    };

    // Daily midnight stamps read as start: the records cover Jan 1-3.
    const std::vector<double> midnights = {0.0, 1.0, 2.0};
    expect_record(nearest(midnights, kEpochDays, "2000-01-01T06:00:00", "auto"), 0, "start: first morning");
    expect_record(nearest(midnights, kEpochDays, "2000-01-03T18:00:00", "auto"), 2, "start: last evening");
    EXPECT_TRUE(nearest(midnights, kEpochDays, "2000-01-04T00:00:00", "auto").out_of_range);
    EXPECT_TRUE(nearest(midnights, kEpochDays, "1999-12-31T23:00:00", "auto").out_of_range);
    // Linear has no record before the first center to interpolate with.
    EXPECT_TRUE(bracket_from_coords(midnights, kEpochDays, "gregorian", parse_sim_datetime("2000-01-01T06:00:00"), "linear", 0, "limit", "auto")
                    .out_of_range);

    // The same days stamped at their ends.
    const std::vector<double> ends = {1.0, 2.0, 3.0};
    expect_record(nearest(ends, kEpochDays, "2000-01-01T06:00:00", "end"), 0, "end: first morning");
    EXPECT_TRUE(nearest(ends, kEpochDays, "1999-12-31T23:00:00", "end").out_of_range);
    EXPECT_TRUE(nearest(ends, kEpochDays, "2000-01-04T00:00:00", "end").out_of_range);

    // Noon stamps are day centers.
    const std::vector<double> noons = {0.5, 1.5, 2.5};
    expect_record(nearest(noons, kEpochDays, "2000-01-01T06:00:00", "auto"), 0, "noon: first morning");
    expect_record(nearest(noons, kEpochDays, "2000-01-03T23:00:00", "auto"), 2, "noon: last night");
    EXPECT_TRUE(nearest(noons, kEpochDays, "2000-01-04T00:00:00", "auto").out_of_range);

    // An explicit center reaches half the spacing past each end stamp.
    const std::vector<double> hourly = two_day_hourly_axis();
    expect_record(nearest(hourly, kTwoDayHourlyUnits, "2000-01-02T23:20:00", "center"), 47, "center: last half hour");
    EXPECT_TRUE(nearest(hourly, kTwoDayHourlyUnits, "2000-01-02T23:30:00", "center").out_of_range);

    // Monthly start stamps cover whole calendar months.
    const std::vector<double> months = monthly_start_axis(2020, 2020);
    expect_record(nearest(months, kEpochDays, "2020-01-01T06:00:00", "auto"), 0, "monthly: first day");
    expect_record(nearest(months, kEpochDays, "2020-12-31T12:00:00", "auto"), 11, "monthly: last day");
    EXPECT_TRUE(nearest(months, kEpochDays, "2021-01-01T00:00:00", "auto").out_of_range);

    // CF bounds state the intervals.
    const std::vector<double> centers = {0.5, 1.5};
    const std::vector<double> bounds = {0.0, 1.0, 1.0, 2.0};
    expect_record(nearest(centers, kEpochDays, "2000-01-01T03:00:00", "auto", bounds), 0, "bounds: first morning");
    EXPECT_TRUE(nearest(centers, kEpochDays, "2000-01-03T00:00:00", "auto", bounds).out_of_range);
}

TEST(CeceIntervalCoverage, NearestTakesTheContainingInterval) {
    using namespace cece::detail;
    const auto nearest = [](const std::vector<double>& raw, const char* when, const std::string& tax, const std::string& label,
                            const std::vector<double>& bounds = {}) {
        return bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", parse_sim_datetime(when), "nearest", 0, tax, label, bounds);
    };

    // Uneven start stamps: 01:06 lies in the interval opened at 01:00, although
    // the first record's center (00:30) is nearer than the second's (02:00).
    const RecordBracket uneven = nearest({0.0, 1.0, 3.0}, "2000-01-01T01:06:00", "extend", "start");
    ASSERT_TRUE(uneven.valid);
    EXPECT_EQ(uneven.i0, 1);

    // CF bounds with a gap between the records: the nearer center wins there,
    // and limit still covers the outer edges.
    const std::vector<double> centers = {0.5, 3.5};
    const std::vector<double> bounds = {0.0, 1.0, 3.0, 4.0};
    EXPECT_EQ(nearest(centers, "2000-01-01T01:30:00", "limit", "auto", bounds).i0, 0);
    EXPECT_EQ(nearest(centers, "2000-01-01T02:45:00", "limit", "auto", bounds).i0, 1);
    EXPECT_TRUE(nearest(centers, "2000-01-01T02:00:00", "limit", "auto", bounds).valid);
    EXPECT_TRUE(nearest(centers, "2000-01-01T04:00:00", "limit", "auto", bounds).out_of_range);
}

TEST(CeceIntervalCoverage, CycleSelectsTheSameRecordAtEquivalentPhases) {
    using namespace cece::detail;
    // Uneven centers at 0h, 4h and 5h cycle every 6h; the mirrored first edge
    // (-2h) must not claim times the seam after the last record decides.
    const std::vector<double> raw = {0.0, 4.0, 5.0};
    const auto record = [&](const char* when) {
        const RecordBracket br = bracket_from_coords(raw, kTwoDayHourlyUnits, "gregorian", parse_sim_datetime(when), "nearest", 0, "cycle", "center");
        EXPECT_TRUE(br.valid) << when;
        return br.i0;
    };
    EXPECT_EQ(record("1999-12-31T22:30:00"), record("2000-01-01T04:30:00"));
    EXPECT_EQ(record("2000-01-01T04:30:00"), 2);
    EXPECT_EQ(record("1999-12-31T23:30:00"), record("2000-01-01T05:30:00"));
    EXPECT_EQ(record("2000-01-01T05:30:00"), 0);
}

TEST(CeceIntervalCoverage, CycleSeamUsesCentersEvenInsideBounds) {
    using namespace cece::detail;
    // Centers at 01Z and 07Z cycle every 12h. At 11Z the next 01Z center
    // is nearer, even though the last record's bounds reach to 12Z.
    const RecordBracket br = bracket_from_coords({1.0, 7.0}, kTwoDayHourlyUnits, "gregorian", parse_sim_datetime("2000-01-01T11:00:00"), "nearest", 0,
                                                 "cycle", "auto", {0.0, 2.0, 2.0, 12.0});
    ASSERT_TRUE(br.valid);
    EXPECT_EQ(br.i0, 0);
}

TEST(CeceIntervalCoverage, SingleRecordUnderLimit) {
    using namespace cece::detail;
    const std::vector<double> noon = {12.0};
    const std::vector<double> day = {0.0, 24.0};
    const auto at = [&](const char* tintalgo, const char* when, const std::vector<double>& bounds) {
        return bracket_from_coords(noon, kTwoDayHourlyUnits, "gregorian", parse_sim_datetime(when), tintalgo, 0, "limit", "auto", bounds);
    };
    // Nearest holds the record over its bounds, half-open at the end.
    EXPECT_TRUE(at("nearest", "2000-01-01T06:00:00", day).valid);
    EXPECT_TRUE(at("nearest", "2000-01-02T00:00:00", day).out_of_range);
    // Without bounds the record's interval is unknown, so nearest always resolves.
    const RecordBracket unknown = at("nearest", "2000-01-05T00:00:00", {});
    EXPECT_TRUE(unknown.valid);
    EXPECT_EQ(unknown.i0, 0);
    // Linear cannot extrapolate from one record, bounds or not: only its center resolves.
    for (const auto& bounds : {day, std::vector<double>{}}) {
        EXPECT_TRUE(at("linear", "2000-01-01T06:00:00", bounds).out_of_range) << bounds.size();
        EXPECT_TRUE(at("linear", "2000-01-01T12:00:00", bounds).valid) << bounds.size();
    }
    // Other taxmodes still hold the record.
    EXPECT_TRUE(
        bracket_from_coords(noon, kTwoDayHourlyUnits, "gregorian", parse_sim_datetime("2000-01-01T06:00:00"), "linear", 0, "extend", "auto", day)
            .valid);
}

TEST(CeceMergedAxis, LocateForNearestUsesIntervals) {
    using namespace cece::detail;
    const std::string units = "hours since 2019-03-21 00:00:00";
    const auto locate = [&](const std::vector<double>& raw, const char* when, const std::vector<double>& bounds = {}) {
        return locate_in_axis(raw, units, "", parse_sim_datetime(when), "auto", bounds, "nearest");
    };
    // Start-labeled days: the first morning is in the first record, which linear would place before the first center.
    EXPECT_EQ(locate({0.0, 24.0}, "2019-03-21T06:00:00"), 0);
    EXPECT_EQ(locate_in_axis({0.0, 24.0}, units, "", parse_sim_datetime("2019-03-21T06:00:00"), "auto", {}, "linear"), -1);
    // The last record's end is mirrored, so past its stamp the next file decides.
    EXPECT_EQ(locate({0.0, 24.0}, "2019-03-22T00:00:00"), 0);
    EXPECT_EQ(locate({0.0, 24.0}, "2019-03-22T06:00:00"), 1);
    // Noon centers mirror both ends.
    EXPECT_EQ(locate({12.0, 36.0}, "2019-03-21T06:00:00"), -1);
    EXPECT_EQ(locate({12.0, 36.0}, "2019-03-21T12:00:00"), 0);
    EXPECT_EQ(locate({12.0, 36.0}, "2019-03-22T13:00:00"), 1);
    // Bounds are exact.
    EXPECT_EQ(locate({12.0}, "2019-03-21T06:00:00", {0.0, 24.0}), 0);
    EXPECT_EQ(locate({12.0}, "2019-03-22T00:00:00", {0.0, 24.0}), 1);
    // A lone record without bounds covers only its stamp.
    EXPECT_EQ(locate({0.0}, "2019-03-21T06:00:00"), 1);
}

}  // namespace cece
