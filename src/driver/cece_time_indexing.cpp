#include "cece/cece_time_indexing.hpp"

#include <amio/amio.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tick/tick.hpp>
#include <type_traits>
#include <utility>
#include <vector>

#include "cece/cece_amio_utils.hpp"
#include "cece/cece_calendar.hpp"
#include "cece/cece_local_time.hpp"
#include "cece/cece_logger.hpp"
#include "cece/cece_string_utils.hpp"

namespace cece {
namespace detail {

// These diagnostics sit on the per-timestep path, so they report once per
// distinct subject rather than once per step. @p tag keeps subjects from
// different call sites apart, since an absent units and an absent calendar
// attribute both arrive here as an empty string. A subject must come from a
// bounded domain such as configuration or file metadata; omit it to report a
// condition once per process rather than retaining per-step values.
static bool report_once(const char* tag, const std::string& subject = {}) {
    static std::set<std::string> reported;
    return reported.insert(std::string(tag) + '|' + subject).second;
}

/**
 * @brief Parse an ISO-8601 timestamp ("YYYY-MM-DDThh:mm:ss") into calendar fields.
 *
 * Parsing and calendar arithmetic use the HELM TICK library (tick::parse_iso8601
 * and tick::Gregorian_Calendar). The day-of-week uses ISO 8601 numbering
 * (1=Monday ... 7=Sunday).
 */
SimDateTime parse_sim_datetime(const std::string& iso8601) {
    SimDateTime dt;
    try {
        const tick::Date_Time tdt = tick::parse_iso8601(iso8601);
        dt.year = tdt.year;
        dt.month = tdt.month;
        dt.day = tdt.day;
        dt.hour = tdt.hour;
        dt.minute = tdt.minute;
        dt.second = tdt.second;
        dt.day_of_week = tick::Gregorian_Calendar::day_of_week(tdt);
        dt.day_of_year = tick::Gregorian_Calendar::day_of_year(tdt);
        dt.valid = true;
    } catch (const std::exception& e) {
        // Malformed timestamp: use explicit default values so callers report an
        // invalid bracket rather than silently picking a record. Warn so the
        // bad input is visible instead of degrading quietly. Not keyed on the
        // stamp itself, which arrives from the host on every step.
        if (report_once("sim-time")) {
            CECE_LOG_ERROR("[DRIVER] unable to parse simulation timestamp '" + iso8601 + "' as ISO-8601 (" + e.what() + ").");
        }
        dt = SimDateTime{};
    }
    return dt;
}

/// Position within the calendar day, in [0, 1), at sub-hour resolution.
static double day_fraction(const SimDateTime& dt) {
    return (dt.hour + dt.minute / 60.0 + dt.second / 3600.0) / 24.0;
}

void validate_stream_temporal_config(const std::string& cadence, const std::string& taxmode, const std::string& tintalgo, int yearFirst, int yearLast,
                                     int yearAlign, const std::string& where, const std::string& time_label) {
    const std::string cl = to_lower(cadence);
    const bool is_profile = (cl == "hourly" || cl == "weekly");
    const bool is_stepwise = (cl == "stepwise" || cl == "step");
    const bool is_series = (cl.empty() || cl == "series" || cl == "daily" || cl == "monthly");
    if (!is_profile && !is_stepwise && !is_series) {
        throw std::invalid_argument("Unknown stream cadence '" + cadence + "' (expected series|daily|monthly|hourly|weekly|stepwise)" + where + ".");
    }

    const std::string xl = to_lower(taxmode);
    if (!xl.empty() && xl != "cycle" && xl != "extend" && xl != "limit") {
        throw std::invalid_argument("Unknown stream taxmode '" + taxmode + "' (expected cycle|extend|limit)" + where + ".");
    }

    const std::string tl = to_lower(tintalgo);
    if (!tl.empty() && tl != "linear" && tl != "nearest") {
        throw std::invalid_argument("Unknown stream tintalgo '" + tintalgo + "' (expected linear|nearest)" + where + ".");
    }

    const std::string label = to_lower(time_label);
    if (!label.empty() && label != "auto" && label != "start" && label != "center" && label != "end") {
        throw std::invalid_argument("Unknown stream time_label '" + time_label + "' (expected auto|start|center|end)" + where + ".");
    }

    // An inverted range would make the cycle span zero years.
    if (yearFirst != 0 && yearLast != 0 && yearLast < yearFirst) {
        throw std::invalid_argument("Stream yearLast (" + std::to_string(yearLast) + ") is before yearFirst (" + std::to_string(yearFirst) + ")" +
                                    where + ".");
    }

    if (is_profile && (yearAlign != 0 || yearFirst != 0 || yearLast != 0 || !taxmode.empty())) {
        CECE_LOG_WARNING("[DRIVER] taxmode/yearAlign/yearFirst/yearLast are ignored for profile cadence '" + cl + "'" + where + ".");
    }
    if (is_stepwise && (yearAlign != 0 || !taxmode.empty() || tl == "linear")) {
        CECE_LOG_WARNING("[DRIVER] taxmode/yearAlign/tintalgo are ignored for stepwise cadence" + where + " (the time axis is not consulted).");
    }
    if (is_series && (yearFirst != 0 || yearLast != 0)) {
        CECE_LOG_WARNING("[DRIVER] yearFirst/yearLast are only consulted if the time axis cannot be decoded" + where + ".");
    }
}

void validate_stream_local_time(const std::string& cadence, const std::string& tintalgo, const std::string& where) {
    if (to_lower(cadence) != "weekly") {
        throw std::invalid_argument("use_local_time is only supported with cadence: weekly" + where + ".");
    }
    const std::string tintalgo_lower = to_lower(tintalgo);
    if (!tintalgo_lower.empty() && tintalgo_lower != "nearest") {
        throw std::invalid_argument("use_local_time requires tintalgo: nearest" + where + ".");
    }
}

std::int64_t sim_datetime_epoch_secs(const SimDateTime& dt) {
    return DaysFromCivil(dt.year, dt.month, dt.day) * kSecsPerDay + static_cast<std::int64_t>(dt.hour) * 3600 +
           static_cast<std::int64_t>(dt.minute) * 60 + dt.second;
}

int weekly_record_from_local_secs(std::int64_t local_secs) {
    // LocalDayOfWeekFromSecs is Sunday=0; weekly stream records are Monday=0.
    return (LocalDayOfWeekFromSecs(local_secs) + 6) % 7;
}

std::array<int, 3> weekly_record_window(const SimDateTime& dt) {
    const int today = dt.day_of_week - 1;  // ISO 1=Monday -> record 0
    return {(today + 6) % 7, today, (today + 1) % 7};
}

CadenceKind classify_cadence(const std::string& cadence) {
    const std::string c = to_lower(cadence);
    if (c == "hourly" || c == "weekly") return CadenceKind::Profile;
    if (c == "stepwise" || c == "step") return CadenceKind::Stepwise;
    // "", "series", "daily", "monthly", and unknown -> Series (time-aware default).
    return CadenceKind::Series;
}

// What a mid-point bracket does when a neighbour falls off either end of the
// file. A climatology always wraps; a multi-year file follows taxmode, so that
// the arithmetic fallback agrees with the decoded-axis path.
enum class EdgePolicy { Wrap, Hold, Reject };

// Mid-point cyclic bracket shared by the daily (mid-day) and monthly
// (mid-month) linear paths. `frac` is the fractional position through record
// `idx`'s interval.
static RecordBracket midpoint_bracket(int idx, double frac, int nrec, EdgePolicy edge) {
    RecordBracket br;
    int lo, hi;
    double weight;
    if (frac >= 0.5) {
        lo = idx;
        hi = idx + 1;
        weight = frac - 0.5;
    } else {
        lo = idx - 1;
        hi = idx;
        weight = frac + 0.5;
    }

    if (lo < 0 || hi >= nrec) {
        if (edge == EdgePolicy::Hold) {
            br.i0 = br.i1 = (lo < 0) ? 0 : nrec - 1;
            br.weight = 0.0;
            br.valid = true;
            return br;
        }
        if (edge == EdgePolicy::Reject) {
            br.out_of_range = true;
            return br;
        }
    }

    br.i0 = ((lo % nrec) + nrec) % nrec;
    br.i1 = ((hi % nrec) + nrec) % nrec;
    br.weight = weight;
    br.valid = true;
    return br;
}

// How a simulation year outside [yearFirst, yLast] was resolved.
enum class YearMapping { Resolved, ClampFirst, ClampLast, Reject };

// Map `eff_year` into [yearFirst, yLast] per taxmode. Reject covers an
// out-of-range year under "limit" (which also sets @p out_of_range) and an
// inverted range (which would otherwise make the cycle span zero years).
static YearMapping apply_year_taxmode(int& eff_year, int yearFirst, int yLast, const std::string& tax, bool& out_of_range) {
    if (eff_year >= yearFirst && eff_year <= yLast) return YearMapping::Resolved;

    const int year_span = yLast - yearFirst + 1;
    if (year_span <= 0) return YearMapping::Reject;
    if (tax == "limit") {
        out_of_range = true;
        return YearMapping::Reject;
    }
    if (tax == "extend") {
        // "extend" holds the first/last record, as the decoded-axis path does.
        // Clamping only the year would keep the month and land mid-file: August
        // 2026 against a 2000-2023 file would give August 2023, not December.
        return (eff_year < yearFirst) ? YearMapping::ClampFirst : YearMapping::ClampLast;
    }
    const int min_year = yearFirst;
    const int max_year = yLast;
    if (eff_year < min_year) {
        eff_year = min_year;
    } else if (eff_year > max_year) {
        eff_year = max_year;
    }
    return YearMapping::Resolved;
}

struct AxisLabelInfo {
    bool monthly = false;        // consecutive calendar months, so bounds need month arithmetic
    bool interpretable = false;  // "auto" recognises the axis shape, whatever it concludes
    bool start_labeled = false;
    bool end_labeled = false;
};

// Absolute TICK nanoseconds for a CF axis value. Whole days and the sub-day
// remainder are combined separately, so only the result must fit int64, not
// the value's distance from the reference. Throws std::out_of_range otherwise.
static std::int64_t cf_value_to_nanos(double value, const CFTimeUnits& cf, std::int64_t ref_nanos) {
    constexpr std::int64_t npd = tick::nanos_per_day;
    // Every supported unit (s, min, h, d) divides a day evenly.
    const std::int64_t units_per_day = std::llround(1.0 / cf.unit_days);
    if (units_per_day <= 0 || npd % units_per_day != 0) throw std::out_of_range("CF time unit does not divide a day evenly.");
    const std::int64_t nanos_per_unit = npd / units_per_day;

    // TICK spans about 2 x 106751 days, so nothing farther can land in range; the negated test also rejects NaN.
    if (!(std::abs(value) < 4.0e5 * static_cast<double>(units_per_day))) throw std::out_of_range("CF time value is outside TICK's range.");
    const double whole = std::floor(value);
    const auto whole_units = static_cast<std::int64_t>(whole);
    const std::int64_t frac_nanos = std::llround((value - whole) * static_cast<double>(nanos_per_unit));

    const auto floor_div = [](std::int64_t a, std::int64_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); };
    const std::int64_t value_days = floor_div(whole_units, units_per_day);
    const std::int64_t ref_days = floor_div(ref_nanos, npd);
    // Each term is in [0, npd], so the sum stays under three days.
    const std::int64_t sub_day = (ref_nanos - ref_days * npd) + (whole_units - value_days * units_per_day) * nanos_per_unit + frac_nanos;
    const std::int64_t days = ref_days + value_days;
    constexpr std::int64_t max_days = std::numeric_limits<std::int64_t>::max() / npd - 3;
    constexpr std::int64_t min_days = std::numeric_limits<std::int64_t>::min() / npd + 1;
    if (days > max_days || days < min_days) throw std::out_of_range("CF time value is outside TICK's range.");
    return days * npd + sub_day;
}

// Classify an axis well enough for "auto" to pick an interval label. Monthly
// and daily are the two shapes where the stamps themselves give the convention
// away; anything else is left to the caller's fallback.
static AxisLabelInfo inspect_axis_labels(const std::vector<double>& time_vals, const std::string& units, const std::string& calendar) {
    AxisLabelInfo info;
    if (time_vals.size() < 2) return info;
    try {
        const CFTimeUnits cf = parse_cf_units(units);
        const CalKind cal = parse_calendar(calendar);
        if (!cf.valid || cal == CalKind::Unsupported) return info;
        const std::int64_t ref_nanos =
            cal_to_nanos(cal, cf.reference) - static_cast<std::int64_t>(std::llround(cf.offset_days * static_cast<double>(tick::nanos_per_day)));
        int previous_month_index = 0;
        std::int64_t previous_nanos = 0;
        bool consecutive_months = true;
        bool all_month_starts = true;
        bool all_month_ends = true;
        bool daily_spacing = true;
        bool all_midnight = true;
        bool all_midday = true;
        for (size_t k = 0; k < time_vals.size(); ++k) {
            const std::int64_t nanos = cf_value_to_nanos(time_vals[k], cf, ref_nanos);
            if (k > 0 && nanos < previous_nanos) return info;
            const tick::Date_Time stamp = cal_to_dt(cal, nanos);
            const int month_index = stamp.year * 12 + stamp.month;
            if (k > 0 && month_index != previous_month_index + 1) consecutive_months = false;
            if (k > 0 && nanos - previous_nanos != tick::nanos_per_day) daily_spacing = false;
            if (stamp.day != 1 || stamp.hour != 0 || stamp.minute != 0 || stamp.second != 0) all_month_starts = false;
            if (stamp.day != cal_days_in_month(cal, stamp.year, stamp.month)) all_month_ends = false;
            if (stamp.hour != 0 || stamp.minute != 0 || stamp.second != 0) all_midnight = false;
            if (stamp.hour != 12 || stamp.minute != 0 || stamp.second != 0) all_midday = false;
            previous_month_index = month_index;
            previous_nanos = nanos;
        }
        const bool daily = daily_spacing && !consecutive_months;
        info.monthly = consecutive_months;
        // Midnight is both the start of one day and the end of the previous, so
        // a daily axis cannot distinguish the two the way a monthly axis does
        // (day 1 vs. the month's last day). "start" is assumed because it is by
        // far the more common convention for daily means and scale factors, and
        // the assumption is announced so an "end"-labelled file can override it.
        info.start_labeled = consecutive_months ? all_month_starts : (daily && all_midnight);
        info.end_labeled = consecutive_months && all_month_ends;
        info.interpretable = consecutive_months || (daily && (all_midnight || all_midday));
        return info;
    } catch (const std::exception&) {
        return info;
    }
}

static std::string normalize_time_label(const std::string& time_label) {
    const std::string tl = to_lower(time_label);
    if (tl == "auto" || tl == "start" || tl == "center" || tl == "end") return tl;
    return "auto";
}

// Report once per axis what "auto" made of it: either that nothing could be
// inferred, so a left-labeled sub-daily file is not silently read as centered,
// or that a daily axis was assumed to be start-labeled, which is a guess a
// midnight stamp cannot confirm.
static void warn_auto_label_once(const std::string& subject, const std::vector<double>& time_vals, const std::string& units,
                                 const std::string& calendar) {
    if (!report_once("auto-label", subject)) return;
    const AxisLabelInfo info = inspect_axis_labels(time_vals, units, calendar);
    if (!info.interpretable) {
        CECE_LOG_WARNING("[DRIVER] " + subject +
                         " has no CF bounds and is neither a recognizable monthly nor daily axis, so time_label 'auto' takes each stamp as "
                         "the center of its record's interval. Set time_label explicitly (start|end) if the stamps open or close the "
                         "intervals instead.");
    } else if (info.start_labeled && !info.monthly) {
        CECE_LOG_WARNING("[DRIVER] " + subject +
                         " is day-spaced with midnight stamps and has no CF bounds, so time_label 'auto' assumes each stamp opens the day it "
                         "labels. Set time_label: end if the stamps close their intervals instead, or time_label: center if each stamp is "
                         "the middle of its interval.");
    }
}

// Clamp a record index into the file's record range. Shared by the profile and
// nearest-record cadence paths.
static int clamp_record_idx(int idx, int file_nt) {
    if (file_nt > 0 && idx >= file_nt) idx = file_nt - 1;
    if (idx < 0) idx = 0;
    return idx;
}

// Hour-of-day climatology: record = dt.hour, cycling across the 24 records.
// A "linear" blend interpolates within the profile, so tintalgo is honored but
// the time axis, taxmode, and year alignment are not consulted.
static RecordBracket bracket_hourly_profile(const SimDateTime& dt, int file_nt, bool linear) {
    RecordBracket br;
    const int nrec = (file_nt > 0) ? file_nt : 24;
    if (linear) {
        return midpoint_bracket(dt.hour, (dt.minute * 60.0 + dt.second) / 3600.0, nrec, EdgePolicy::Wrap);
    }
    br.i0 = br.i1 = clamp_record_idx(dt.hour, file_nt);
    br.valid = true;
    return br;
}

// Day-of-week climatology: records 0=Monday .. 6=Sunday (dt.day_of_week is
// ISO 8601, 1=Monday .. 7=Sunday). Same profile semantics as hourly.
static RecordBracket bracket_weekly_profile(const SimDateTime& dt, int file_nt, bool linear) {
    RecordBracket br;
    const int nrec = (file_nt > 0) ? file_nt : 7;
    if (linear) {
        return midpoint_bracket(dt.day_of_week - 1, day_fraction(dt), nrec, EdgePolicy::Wrap);
    }
    br.i0 = br.i1 = clamp_record_idx(dt.day_of_week - 1, file_nt);
    br.valid = true;
    return br;
}

// Map a simulation year into the file's [yearFirst, yLast] range per taxmode.
// Returns true and fills @p out when the year mapping is terminal (reject or
// clamp-to-end); returns false when the year resolved in place and the caller
// should continue with the remapped @p eff_year.
static bool resolve_year_taxmode(int& eff_year, int yearFirst, int yLast, const std::string& tax, int file_nt, RecordBracket& out) {
    const YearMapping mapping = apply_year_taxmode(eff_year, yearFirst, yLast, tax, out.out_of_range);
    if (mapping == YearMapping::Reject) return true;  // out stays invalid
    if (mapping == YearMapping::Resolved) return false;
    out.i0 = out.i1 = (mapping == YearMapping::ClampFirst) ? 0 : std::max(0, file_nt - 1);
    out.valid = true;
    return true;
}

// Monthly cadence. For a multi-year file (file_nt > 12 with yearFirst set), the
// record index is (effective_year - yearFirst) * 12 + (month - 1), with
// yearAlign/taxmode remapping the simulation year onto the file range. Single-
// year/climatology files index month-of-year (0-11). "linear" honors the
// mid-month convention, dividing by the effective year's month length.
static RecordBracket bracket_monthly(const SimDateTime& dt, int file_nt, int yearFirst, int yearLast, int yearAlign, const std::string& tax,
                                     bool linear) {
    RecordBracket br;
    const bool multi_year = (yearFirst > 0 && file_nt > 12);
    int eff_year = dt.year;

    if (multi_year) {
        // yearAlign: simulation year `yearAlign` corresponds to file year
        // `yearFirst`, so eff_year = yearFirst + (sim_year - yearAlign).
        if (yearAlign > 0) {
            eff_year = yearFirst + (dt.year - yearAlign);
        }
        int yLast = yearLast;
        if (yLast <= 0) {
            yLast = yearFirst + (file_nt / 12) - 1;
        }
        if (resolve_year_taxmode(eff_year, yearFirst, yLast, tax, file_nt, br)) return br;
    }

    const int abs_month = multi_year ? (eff_year - yearFirst) * 12 + (dt.month - 1) : dt.month - 1;  // 0-11 for climatology

    if (!linear) {
        br.i0 = br.i1 = clamp_record_idx(abs_month, file_nt);
        br.valid = true;
        return br;
    }

    // Mid-month linear interpolation convention. The month length comes from
    // the effective year: remapping February 2024 onto non-leap 2021 must
    // divide by 28, not 29.
    const int dim = tick::Gregorian_Calendar::days_in_month(eff_year, dt.month);
    const int eff_day = std::min(dt.day, dim);
    const double frac = (static_cast<double>(eff_day - 1) + day_fraction(dt)) / static_cast<double>(dim);
    const int nrec = (file_nt > 0) ? file_nt : 12;

    const EdgePolicy edge = !multi_year         ? EdgePolicy::Wrap
                            : (tax == "extend") ? EdgePolicy::Hold
                            : (tax == "limit")  ? EdgePolicy::Reject
                                                : EdgePolicy::Wrap;
    return midpoint_bracket(abs_month, frac, nrec, edge);
}

// Daily cadence. For a multi-year file (file_nt > 366 with yearFirst set), the
// record index is the cumulative day offset across years plus (day_of_year - 1),
// with yearAlign/taxmode remapping the simulation year. For single-year files
// the day-of-year is normalised against the record count so a record keeps
// meaning the same calendar day in both leap and non-leap simulation years: a
// 365-record file maps Feb 29 onto the Feb 28 record and shifts later dates back
// one; a 366-record file skips its Feb 29 record in non-leap years. "linear"
// honors the mid-day convention.
static RecordBracket bracket_daily(const SimDateTime& dt, int file_nt, int yearFirst, int yearLast, int yearAlign, const std::string& tax,
                                   bool linear) {
    RecordBracket br;
    const bool multi_year = (yearFirst > 0 && file_nt > 366);
    int eff_year = dt.year;

    if (multi_year) {
        if (yearAlign > 0) {
            eff_year = yearFirst + (dt.year - yearAlign);
        }
        int yLast = yearLast;
        if (yLast <= 0) {
            yLast = yearFirst + std::max(1, file_nt / 365) - 1;
        }
        if (resolve_year_taxmode(eff_year, yearFirst, yLast, tax, file_nt, br)) return br;
    }

    int abs_day;
    if (multi_year) {
        int days_offset = 0;
        for (int y = yearFirst; y < eff_year; ++y) {
            days_offset += tick::Gregorian_Calendar::days_in_year(y);
        }
        // Day-of-year must come from the effective year: remapping a leap
        // simulation year onto a non-leap file year (or vice versa) shifts
        // every date after February otherwise. Feb 29 maps onto Feb 28.
        int eff_day = dt.day;
        if (dt.month == 2 && dt.day == 29 && !tick::Gregorian_Calendar::is_leap_year(eff_year)) {
            eff_day = 28;
        }
        const int eff_doy = tick::Gregorian_Calendar::day_of_year(tick::Date_Time{eff_year, dt.month, eff_day, 0, 0, 0, 0});
        abs_day = days_offset + (eff_doy - 1);
    } else {
        abs_day = dt.day_of_year - 1;  // 0-364 or 0-365 for single-year / climatology files
    }

    const int nrec = (file_nt > 0) ? file_nt : 365;

    // Reconcile the simulation calendar with a fixed-length climatology so that
    // a record keeps meaning the same calendar day either side of the leap day.
    // Day-of-year 60 is Feb 29 in a leap year and Mar 1 otherwise.
    //   365-record file, leap sim year  -> Feb 29 reuses the Feb 28 record
    //                                      and later dates shift back one.
    //   366-record file, non-leap year  -> later dates skip the Feb 29 record.
    if (!multi_year && dt.day_of_year >= 60) {
        const bool leap = tick::Gregorian_Calendar::is_leap_year(dt.year);
        if (nrec == 365 && leap) {
            abs_day -= 1;
        } else if (nrec == 366 && !leap) {
            abs_day += 1;
        }
    }

    if (!linear) {
        br.i0 = br.i1 = clamp_record_idx(abs_day, file_nt);
        br.valid = true;
        return br;
    }

    const EdgePolicy edge = !multi_year         ? EdgePolicy::Wrap
                            : (tax == "extend") ? EdgePolicy::Hold
                            : (tax == "limit")  ? EdgePolicy::Reject
                                                : EdgePolicy::Wrap;
    return midpoint_bracket(abs_day, day_fraction(dt), nrec, edge);
}

/**
 * @brief Map a simulation datetime onto a record bracket for a given cadence.
 *
 * Dispatches to the per-cadence implementation (hourly/weekly profile,
 * daily/monthly series-with-arithmetic-fallback). See those helpers for the
 * record-index conventions each cadence uses.
 *
 * @param cadence    One of "hourly", "daily", "weekly", "monthly" (case-insensitive).
 * @param tintalgo   Time-interpolation algorithm. "linear" interpolates between
 *                   the two bracketing records for monthly (mid-month
 *                   convention) and daily (mid-day convention) cadences;
 *                   any other @c tintalgo value selects the nearest record.
 *                   Hourly and weekly cadences also honor @c tintalgo for
 *                   cyclic interpolation within the profile.
 * @param dt         Parsed simulation datetime.
 * @param file_nt    Number of records available in the file (for clamping).
 * @param yearFirst  First year covered by the file (0 = unknown/climatology).
 * @param yearLast   Last year covered by the file (0 = unknown/climatology).
 * @param yearAlign  Year the simulation time aligns to within the file range.
 *                   When yearAlign != 0, the effective sim year is remapped:
 *                   effective_year = yearFirst + (sim_year - yearAlign) mapped
 *                   into [yearFirst, yearLast] per taxmode.
 * @param taxmode    "cycle" (default): clamp sim year to the closest file year.
 *                   "extend": hold the file's first/last record.
 *                   "limit": return invalid bracket if outside range.
 */
RecordBracket bracket_from_cadence(const std::string& cadence, const std::string& tintalgo, const SimDateTime& dt, int file_nt, int yearFirst,
                                   int yearLast, int yearAlign, const std::string& taxmode) {
    if (cadence.empty() || !dt.valid) return RecordBracket{};

    const std::string c = to_lower(cadence);
    const std::string tax = to_lower(taxmode);
    const bool linear = (to_lower(tintalgo) == "linear");

    if (c == "hourly") return bracket_hourly_profile(dt, file_nt, linear);
    if (c == "weekly") return bracket_weekly_profile(dt, file_nt, linear);
    if (c == "daily") return bracket_daily(dt, file_nt, yearFirst, yearLast, yearAlign, tax, linear);
    if (c == "monthly") return bracket_monthly(dt, file_nt, yearFirst, yearLast, yearAlign, tax, linear);
    return RecordBracket{};
}

// (value - origin) mod period, in [0, period). Integers reduce each side first,
// since two valid timestamps can differ by more than an int64 holds.
template <typename T>
static T wrap_offset(T value, T origin, T period) {
    if constexpr (std::is_integral_v<T>) {
        if (origin != T{}) return wrap_offset(wrap_offset(value, T{}, period) - wrap_offset(origin, T{}, period), T{}, period);
        T offset = value % period;
        if (offset < 0) offset += period;
        return offset;
    } else {
        T offset = std::fmod(value - origin, period);
        if (offset < 0.0) offset += period;
        return offset;
    }
}

/**
 * @brief Bracket a target time within a sorted array of record times.
 *
 * Shared generic core: binary-searches @p times for @p target, applies
 * @p taxmode ("cycle"/"extend"/"limit") to out-of-range targets, and returns
 * the nearest record or (when @p linear) the two bracketing records with a
 * blend weight. @p times and @p target must share the same units.
 *
 * Instantiated for @c double (days, the public find_bracket()) and for
 * @c std::int64_t (nanoseconds, the CF-decoded axis), where exact integer
 * arithmetic keeps a tie independent of the floating-point model.
 *
 * "cycle" repeats the file with period @p period. Pass 0 to infer it as
 * span + the final record interval, which is exact for a uniformly sampled
 * axis: a 48-record hourly file then has period 48 h, so hour 53 resolves to
 * record 5. No fixed period is exact for year-aligned data, where a cycle is
 * 365 or 366 days -- bracket_from_coords() handles that by wrapping the
 * simulation year instead, and passes the resulting cycle length here so the
 * seam is right. A target landing in the trailing interval brackets the last
 * record against the first record of the next cycle.
 *
 * Returns an invalid bracket for an out-of-order @p times, which the binary
 * search cannot answer meaningfully.
 *
 * Optional @p lo / @p hi give each record's interval [lo, hi). With them a
 * non-linear bracket takes the record whose interval contains the target, and
 * for "limit"/"extend" the file covers [lo.front(), hi.back()) rather than
 * first to last center. "cycle" keeps the center-based seam. For nearest,
 * a single record with a known interval honors "limit".
 */
template <typename T>
static RecordBracket find_bracket_impl(const std::vector<T>& times, T target, bool linear, const std::string& taxmode, T period,
                                       const std::vector<T>* lower = nullptr, const std::vector<T>* upper = nullptr) {
    RecordBracket br;
    const size_t n = times.size();
    if (n == 0) return br;
    const std::string tax = to_lower(taxmode);
    const bool have_intervals = lower != nullptr && upper != nullptr && lower->size() == n && upper->size() == n;
    if (n == 1) {
        if (!linear && have_intervals && tax == "limit" && (target < (*lower)[0] || target >= (*upper)[0])) {
            br.out_of_range = true;
            return br;
        }
        br.i0 = br.i1 = 0;
        br.weight = 0.0;
        br.valid = true;
        return br;
    }

    // Nothing upstream guarantees the file's records are in ascending order.
    for (size_t k = 1; k < n; ++k) {
        if (times[k] < times[k - 1]) return br;
    }

    const bool by_interval = have_intervals && !linear;
    const auto covered = [&](T t) { return by_interval && t >= (*lower)[0] && t < (*upper)[n - 1]; };
    // Ties go to the later record: for a start/end/bounds-labelled axis the
    // stamps are interval midpoints, so an exact tie is the shared bound
    // between two intervals, and intervals are half-open [start, end) here
    // as they are on the arithmetic cadence path.
    const auto later_is_nearer = [&](size_t a, size_t b) {
        if constexpr (std::is_integral_v<T>) {
            return times[b] - target <= target - times[a];
        } else {
            return std::abs(times[b] - target) <= std::abs(times[a] - target);
        }
    };
    const T file_start = times[0];
    const T file_end = times[n - 1];
    const T file_span = file_end - file_start;
    // Integer time points must also keep the cycle period, and the end of one cycle, representable.
    bool period_fits = true;
    if (period <= T{}) {
        // The last interval stands in for the (unrecorded) step from the final
        // record back to the start of the next cycle.
        const T last_interval = times[n - 1] - times[n - 2];
        if constexpr (std::is_integral_v<T>) {
            period_fits = last_interval <= std::numeric_limits<T>::max() - file_span;
        }
        if (period_fits) period = (last_interval > T{}) ? file_span + last_interval : file_span;
    }
    if constexpr (std::is_integral_v<T>) {
        if (file_start > T{} && period > std::numeric_limits<T>::max() - file_start) period_fits = false;
    }
    bool in_wrap_gap = false;

    // Cycling wraps first, so equivalent phases select the same record; the
    // mirrored end edges would otherwise claim times the seam decides.
    const bool cycling = tax != "limit" && tax != "extend";
    if ((cycling || !covered(target)) && (target < file_start || target > file_end)) {
        if (tax == "limit") {
            br.out_of_range = true;  // decodable axis, deliberate rejection
            return br;
        } else if (tax == "extend") {
            target = std::max(file_start, std::min(target, file_end));
        } else {
            // cycle
            if (!period_fits) return br;
            if (period > T{}) {
                target = file_start + wrap_offset(target, file_start, period);
                in_wrap_gap = (target > file_end);
            }
        }
    }

    if (!in_wrap_gap && covered(target)) {
        // The last interval that starts at or before the target.
        const auto k = static_cast<size_t>(std::upper_bound(lower->begin(), lower->end(), target) - lower->begin()) - 1;
        // Between two intervals (CF bounds with a gap), the nearer center.
        const size_t pick = (target >= (*upper)[k] && k + 1 < n && later_is_nearer(k, k + 1)) ? k + 1 : k;
        br.i0 = br.i1 = static_cast<int>(pick);
        br.weight = 0.0;
        br.valid = true;
        return br;
    }

    if (in_wrap_gap) {
        const T gap = period - file_span;
        double w = (gap > T{}) ? static_cast<double>(target - file_end) / static_cast<double>(gap) : 0.0;
        w = std::max(0.0, std::min(1.0, w));
        if (linear) {
            br.i0 = static_cast<int>(n) - 1;
            br.i1 = 0;
            br.weight = w;
        } else {
            bool next_cycle;
            if constexpr (std::is_integral_v<T>) {
                next_cycle = target - file_end >= gap - (target - file_end);
            } else {
                next_cycle = w >= 0.5;
            }
            br.i0 = br.i1 = next_cycle ? 0 : static_cast<int>(n) - 1;
            br.weight = 0.0;
        }
        br.valid = true;
        return br;
    }

    int lo = 0, hi = static_cast<int>(n) - 1;
    while (lo < hi - 1) {
        const int mid = (lo + hi) / 2;
        if (times[mid] <= target) {
            lo = mid;
        } else {
            hi = mid;
        }
    }

    if (linear && lo != hi) {
        const T span = times[hi] - times[lo];
        double w = (span > T{}) ? static_cast<double>(target - times[lo]) / static_cast<double>(span) : 0.0;
        w = std::max(0.0, std::min(1.0, w));
        br.i0 = lo;
        br.i1 = hi;
        br.weight = w;
    } else {
        // Out-of-range targets were clamped or wrapped above, so times[lo] <= target <= times[hi].
        const int pick = later_is_nearer(static_cast<size_t>(lo), static_cast<size_t>(hi)) ? hi : lo;
        br.i0 = br.i1 = pick;
        br.weight = 0.0;
    }
    br.valid = true;
    return br;
}

RecordBracket find_bracket(const std::vector<double>& times, double target, bool linear, const std::string& taxmode, double period_days) {
    return find_bracket_impl(times, target, linear, taxmode, period_days);
}

static RecordBracket find_bracket_nanos(const std::vector<std::int64_t>& times, std::int64_t target, bool linear, const std::string& taxmode,
                                        std::int64_t period_nanos, const std::vector<std::int64_t>* lower = nullptr,
                                        const std::vector<std::int64_t>* upper = nullptr) {
    return find_bracket_impl(times, target, linear, taxmode, period_nanos, lower, upper);
}

/**
 * @brief Decode a CF time axis and bracket the simulation time against it.
 *
 * Parses @p units ("<fixed-unit> since <ref>") and @p calendar, converts each
 * raw record value to an absolute TICK timestamp, maps the simulation
 * datetime onto the same timeline (with an optional
 * @p yearAlign remap onto the file's first record year), and brackets it with
 * the find_bracket() core. Returns an invalid bracket when the axis is not decodable
 * (non-fixed unit, missing/garbled units, an out-of-range calendar date, a
 * non-finite value, or a multi-record axis that spans less than a second) so
 * the caller falls back to the arithmetic bracket_from_cadence().
 *
 * For taxmode "cycle" on an axis covering a whole number of calendar years,
 * the simulation *year* is clamped to the closest year in the file's
 * coverage. Coverage is inferred from the decoded records rather than from
 * @p bounds, which states each record's interval exactly but is only present
 * when the file declares a CF `bounds` attribute pointing at it.
 */
namespace {
// A CF axis decoded onto TICK's absolute timeline, with each record moved to
// the instant its time_label makes it valid at, and the simulation time mapped
// onto the same timeline.
struct DecodedAxis {
    std::vector<std::int64_t> rec_nanos;
    // Each record's interval [lo, hi), empty when unknown (a single record without bounds).
    std::vector<std::int64_t> rec_lo;
    std::vector<std::int64_t> rec_hi;
    std::int64_t raw_first = 0;  ///< first and last stamps as written
    std::int64_t raw_last = 0;
    std::int64_t sim_nanos = 0;
    std::int64_t cycle_period = 0;       ///< exact annual cycle length, 0 to let find_bracket infer it
    bool first_center_mirrored = false;  ///< end labels: the first record's center assumed the spacing inside the axis
    bool last_center_mirrored = false;   ///< start labels: the last record's center assumed the spacing inside the axis
    bool first_lo_mirrored = false;      ///< the first record's lower edge assumed the spacing inside the axis
    bool last_hi_mirrored = false;       ///< the last record's upper edge assumed the spacing inside the axis
};
}  // namespace

// Returns false when the axis is not decodable. May throw on calendar errors.
static bool decode_axis(const std::vector<double>& time_vals, const std::string& units, const std::string& calendar, const SimDateTime& dt,
                        int yearAlign, const std::string& taxmode, const std::string& time_label, const std::vector<double>& bounds,
                        DecodedAxis& out) {
    if (!dt.valid || time_vals.empty()) return false;
    {
        const CFTimeUnits cf = parse_cf_units(units);
        if (!cf.valid) {
            // "months since"/"years since" are legal CF but calendar-ambiguous,
            // so this is a degrade rather than an error.
            if (report_once("units", units)) {
                CECE_LOG_WARNING("[DRIVER] Stream time units '" + units +
                                 "' are not decodable (a fixed-length '<seconds|minutes|hours|days> since <reference>' is required); the time "
                                 "axis cannot be decoded. Set 'time_units' if the file's attribute is missing or non-standard, or use "
                                 "cadence 'daily'/'monthly' to select records arithmetically.");
            }
            return false;
        }

        const CalKind cal = parse_calendar(calendar);
        if (cal == CalKind::Unsupported) {
            if (report_once("calendar", calendar)) {
                CECE_LOG_WARNING("[DRIVER] Unsupported stream calendar '" + calendar + "'; the time axis cannot be decoded.");
            }
            return false;
        }
        // Normalise the reference to UTC. Shifting in the time-point domain is
        // calendar-agnostic, whereas adding hours to the reference date could
        // land on a date the file's calendar does not have (e.g. Jan 31 under
        // 360_day).
        const std::int64_t ref_nanos =
            cal_to_nanos(cal, cf.reference) - static_cast<std::int64_t>(std::llround(cf.offset_days * static_cast<double>(tick::nanos_per_day)));

        // Record times as days since the file's reference epoch.
        std::vector<double> rec_days(time_vals.size());
        for (size_t k = 0; k < time_vals.size(); ++k) {
            rec_days[k] = time_vals[k] * cf.unit_days;
        }

        // Records must be distinguishable at TICK's nanosecond resolution. An
        // integer time variable read as floating point fails this: the
        // reinterpreted bit patterns stay ordered but collapse to denormals, so
        // the whole axis spans ~1e-29 ns. Anything coarser than a nanosecond is
        // a real axis, including legitimately sub-second ones. The span must
        // also be an int64 duration, since the cycle period is derived from it.
        const double span_days = rec_days.back() - rec_days.front();
        const double span_nanos = span_days * static_cast<double>(tick::nanos_per_day);
        if (rec_days.size() > 1 && !(span_nanos >= 1.0 && span_nanos < 9.2e18)) {
            return false;
        }

        std::vector<std::int64_t> rec_nanos(time_vals.size());
        for (size_t k = 0; k < time_vals.size(); ++k) {
            rec_nanos[k] = cf_value_to_nanos(time_vals[k], cf, ref_nanos);
        }
        // Ordered records keep every neighbour difference within the checked span.
        if (!std::is_sorted(rec_nanos.begin(), rec_nanos.end())) return false;
        const std::int64_t first_nanos = rec_nanos.front();

        const int first_year = cal_to_dt(cal, first_nanos).year;

        // yearAlign is the simulation year that aligns to the file's first
        // record year. yearAlign == 0 keeps the sim year.
        int sim_year = dt.year;
        if (yearAlign > 0) {
            sim_year = dt.year + (first_year - yearAlign);
        }

        // Does the axis cover a whole number of calendar years? If so, cycling
        // repeats calendar years, which no fixed period can express because a
        // year is 365 or 366 days. Count the cycles from the span itself rather
        // than from the first and last year labels, which would call a
        // July-to-June file two years and never detect it. Then check that the
        // leftover between the last record and the same calendar point one
        // cycle on is no larger than the axis's own coarsest record spacing.
        double max_interval = 0.0;
        for (size_t k = 1; k < rec_days.size(); ++k) {
            max_interval = std::max(max_interval, rec_days[k] - rec_days[k - 1]);
        }
        const int span_years = std::max(1, static_cast<int>(std::llround(span_days / 365.25)));
        const std::int64_t annual_nanos = cal_add_months(cal, first_nanos, span_years * 12) - first_nanos;
        const double annual_days = static_cast<double>(annual_nanos) / static_cast<double>(tick::nanos_per_day);
        const bool annual_cycle = (rec_days.size() > 1 && annual_days > span_days && (annual_days - span_days) <= 1.5 * max_interval);

        // Year remapping assumes the coverage starts on a January boundary. A
        // phase-shifted annual file (July-June) is cycled by find_bracket
        // instead, using the exact annual_days period computed above.
        const bool year_aligned = (cal_to_dt(cal, first_nanos).month == 1);

        // Wrap the simulation *year* into the file's coverage rather than
        // wrapping the instant: wrapping the instant by a fixed period drifts
        // a day per leap year and never stops accumulating.
        const std::string tax = to_lower(taxmode);
        if (annual_cycle && year_aligned && (tax.empty() || tax == "cycle")) {
            int clamp_min = first_year;
            int clamp_max = first_year + span_years - 1;
            if (sim_year < clamp_min) sim_year = clamp_min;
            if (sim_year > clamp_max) sim_year = clamp_max;
        }

        // Feb 29 has no counterpart in a non-leap target year.
        const int sim_day = std::min(dt.day, cal_days_in_month(cal, sim_year, dt.month));
        const tick::Date_Time sim_dt{sim_year, dt.month, sim_day, dt.hour, dt.minute, dt.second, 0};
        const std::int64_t sim_nanos = cal_to_nanos(cal, sim_dt);

        std::string label = normalize_time_label(time_label);
        const AxisLabelInfo axis_info = inspect_axis_labels(time_vals, units, calendar);
        const size_t n = rec_nanos.size();
        const std::vector<std::int64_t> raw = rec_nanos;
        constexpr std::int64_t max_nanos = std::numeric_limits<std::int64_t>::max();
        constexpr std::int64_t min_nanos = std::numeric_limits<std::int64_t>::min();
        // A mirrored edge saturates rather than failing, since only coverage uses it.
        const auto plus = [](std::int64_t value, std::int64_t step) { return value > max_nanos - step ? max_nanos : value + step; };
        const auto minus = [](std::int64_t value, std::int64_t step) { return value < min_nanos + step ? min_nanos : value - step; };
        std::vector<std::int64_t> lo, hi;
        if (label == "auto" && bounds.size() == n * 2) {
            // CF bounds state each interval outright, so nothing is inferred.
            // An explicit time_label still wins, as a manual override.
            lo.resize(n);
            hi.resize(n);
            for (size_t k = 0; k < n; ++k) {
                const std::int64_t a = cf_value_to_nanos(bounds[2 * k], cf, ref_nanos);
                const std::int64_t b = cf_value_to_nanos(bounds[2 * k + 1], cf, ref_nanos);
                rec_nanos[k] = std::midpoint(a, b);
                lo[k] = std::min(a, b);
                hi[k] = std::max(a, b);
            }
            label = "bounds";
        } else if (label == "auto") {
            label = axis_info.start_labeled ? "start" : (axis_info.end_labeled ? "end" : "center");
        }

        // Only monthly and daily axes are inferred automatically, but an
        // explicit label applies to any axis: a stamp is a bound of the interval
        // it labels, not the instant the record is valid at.
        if (label == "start" || label == "end") {
            if (axis_info.monthly) {
                lo.resize(n);
                hi.resize(n);
                for (size_t k = 0; k < n; ++k) {
                    const std::int64_t abs = raw[k];
                    const tick::Date_Time stamp = cal_to_dt(cal, abs);
                    const std::int64_t month_start = cal_to_nanos(cal, tick::Date_Time{stamp.year, stamp.month, 1, 0, 0, 0, 0});
                    // An end stamp on 1st 00Z closes the previous month; any
                    // other end stamp (e.g. the month's last day) names its own
                    // month, which runs to the next month's start.
                    const bool first_of_month = stamp.day == 1 && stamp.hour == 0 && stamp.minute == 0 && stamp.second == 0;
                    const std::int64_t bound = (label == "start" || !first_of_month) ? cal_add_months(cal, month_start, 1) : abs;
                    const std::int64_t lower = label == "start" ? abs : (first_of_month ? cal_add_months(cal, month_start, -1) : month_start);
                    rec_nanos[k] = lower + (bound - lower) / 2;
                    lo[k] = lower;
                    hi[k] = bound;
                }
            } else if (n > 1) {
                // The opposite bound is the neighboring stamp, mirrored at the
                // ends where there is no neighbor.
                lo.resize(n);
                hi.resize(n);
                for (size_t k = 0; k < n; ++k) {
                    // A mirrored center can fall past the end of TICK's range.
                    if (label == "start") {
                        const std::int64_t interval = (k + 1 < n) ? raw[k + 1] - raw[k] : raw[k] - raw[k - 1];
                        if (raw[k] > max_nanos - interval / 2) return false;
                        rec_nanos[k] = raw[k] + interval / 2;
                        lo[k] = raw[k];
                        hi[k] = (k + 1 < n) ? raw[k + 1] : plus(raw[k], interval);
                    } else {
                        const std::int64_t interval = (k > 0) ? raw[k] - raw[k - 1] : raw[k + 1] - raw[k];
                        const std::int64_t half = interval - interval / 2;
                        if (raw[k] < min_nanos + half) return false;
                        rec_nanos[k] = raw[k] - half;
                        lo[k] = (k > 0) ? raw[k - 1] : minus(raw[k], interval);
                        hi[k] = raw[k];
                    }
                }
                out.last_center_mirrored = out.last_hi_mirrored = label == "start";
                out.first_center_mirrored = out.first_lo_mirrored = label != "start";
            }
        } else if (label == "center" && n > 1) {
            // Each stamp is the middle of its interval, which reaches halfway to
            // the neighboring stamps (rounded up, so a tie goes to the later
            // record), mirrored at the ends.
            lo.resize(n);
            hi.resize(n);
            for (size_t k = 0; k + 1 < n; ++k) {
                hi[k] = lo[k + 1] = raw[k] + (raw[k + 1] - raw[k] + 1) / 2;
            }
            lo[0] = minus(raw[0], hi[0] - raw[0]);
            hi[n - 1] = plus(raw[n - 1], raw[n - 1] - lo[n - 1]);
            out.first_lo_mirrored = out.last_hi_mirrored = true;
        }

        out.rec_nanos = std::move(rec_nanos);
        out.rec_lo = std::move(lo);
        out.rec_hi = std::move(hi);
        out.raw_first = raw.front();
        out.raw_last = raw.back();
        out.sim_nanos = sim_nanos;
        out.cycle_period = annual_cycle ? annual_nanos : 0;
        return true;
    }
}

RecordBracket bracket_from_coords(const std::vector<double>& time_vals, const std::string& units, const std::string& calendar, const SimDateTime& dt,
                                  const std::string& tintalgo, int yearAlign, const std::string& taxmode, const std::string& time_label,
                                  const std::vector<double>& bounds) {
    RecordBracket br;
    try {
        DecodedAxis axis;
        if (!decode_axis(time_vals, units, calendar, dt, yearAlign, taxmode, time_label, bounds, axis)) return br;
        const bool linear = to_lower(tintalgo) == "linear";
        if (linear && axis.rec_nanos.size() == 1 && to_lower(taxmode) == "limit" && axis.sim_nanos != axis.rec_nanos.front()) {
            br.out_of_range = true;
            return br;
        }
        const bool intervals = !axis.rec_lo.empty();
        return find_bracket_nanos(axis.rec_nanos, axis.sim_nanos, linear, taxmode, axis.cycle_period, intervals ? &axis.rec_lo : nullptr,
                                  intervals ? &axis.rec_hi : nullptr);
    } catch (const std::exception&) {
        return br;  // any calendar/parse error -> degrade
    }
}

std::optional<int> locate_in_axis(const std::vector<double>& time_vals, const std::string& units, const std::string& calendar, const SimDateTime& dt,
                                  const std::string& time_label, const std::vector<double>& bounds, const std::string& tintalgo) {
    try {
        DecodedAxis axis;
        if (!decode_axis(time_vals, units, calendar, dt, 0, "limit", time_label, bounds, axis)) return std::nullopt;
        const auto& rec = axis.rec_nanos;
        const std::int64_t t = axis.sim_nanos;
        if (to_lower(tintalgo) != "linear" && !axis.rec_lo.empty()) {
            // A mirrored end edge is a guess that only the neighboring file's
            // stamp settles; past the stamp the neighbor might claim the time.
            if (axis.first_lo_mirrored ? t < axis.raw_first : t < axis.rec_lo.front()) return -1;
            if (axis.last_hi_mirrored ? t > axis.raw_last : t >= axis.rec_hi.back()) return 1;
            return 0;
        }
        if (t < rec.front()) return -1;
        if (t > rec.back()) return 1;
        // Between the two end records the bracket depends on a mirrored center,
        // which only the neighboring stamp fixes.
        if (axis.last_center_mirrored && t > rec[rec.size() - 2]) return 1;
        if (axis.first_center_mirrored && t < rec[1]) return -1;
        return 0;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

/**
 * @brief Read a file's time coordinate, its CF units/calendar and bounds via AMIO.
 *
 * Tries common alternate names for the time variable. Returns an invalid axis
 * on any read failure or when the view is sliced to fewer than @c file_nt
 * values. Only the first @c file_nt values are kept.
 */
TimeAxis read_time_axis(amio_dataset_handle dataset, const std::string& time_var, int file_nt, const std::string& units_override,
                        const std::string& calendar_override) {
    TimeAxis axis;
    if (!dataset || file_nt < 1) return axis;

    // Read the time coordinate variable. It's typically a 1D array of
    // doubles representing offsets from a reference date.
    std::string tvar = time_var.empty() ? "time" : time_var;

    // Read the whole axis in one call: AMIO describes a variable whose only
    // dimension is the record dimension as that axis's coordinate variable
    // rather than a field sampled along it, so this returns all nt values.
    amio_view_handle view = nullptr;
    amio_status_t rc = amio_read(dataset, tvar.c_str(), 0, nullptr, &view);
    if (rc != AMIO_OK) {
        // Try alternate time variable names.
        const char* alt_names[] = {"Time", "t", "valid_time", nullptr};
        for (int i = 0; alt_names[i] != nullptr; ++i) {
            rc = amio_read(dataset, alt_names[i], 0, nullptr, &view);
            if (rc == AMIO_OK) {
                tvar = alt_names[i];
                break;
            }
        }
        if (rc != AMIO_OK) return axis;
    }

    const void* view_data = nullptr;
    size_t view_size = 0;
    if (amio_view_data(view, &view_data, &view_size) != AMIO_OK) {
        amio_release_view(view);
        return axis;
    }

    amio_shape_t shape{};
    if (amio_view_shape(view, &shape) != AMIO_OK) {
        amio_release_view(view);
        return axis;
    }

    // Determine number of time values returned.
    size_t n_vals = 1;
    for (int d = 0; d < shape.rank; ++d) {
        n_vals *= static_cast<size_t>(shape.extents[d]);
    }

    if (static_cast<int>(n_vals) < file_nt) {
        // The view didn't return all time values — perhaps AMIO sliced it.
        // Fall back to arithmetic approach.
        amio_release_view(view);
        return axis;
    }

    // Convert to double using the view's own element type. CF time coordinates
    // are commonly stored as integers, so the payload size alone cannot say how
    // to read them.
    amio_dtype_t dtype = AMIO_DTYPE_F64;
    if (amio_view_dtype(view, &dtype) != AMIO_OK) {
        amio_release_view(view);
        return axis;
    }
    const std::size_t elem_size = amio_dtype_size(dtype);
    if (elem_size == 0 || view_size < n_vals * elem_size) {
        amio_release_view(view);
        return axis;
    }

    // A packed time axis is unusual but legal.
    double time_scale = 1.0;
    double time_offset = 0.0;
    read_cf_packing(dataset, tvar, time_scale, time_offset);

    // file_nt comes from the data variable, not the time variable. A partially
    // written file can leave the axis longer than the records that exist, and
    // bracketing against the surplus would hand back indices that cannot be
    // read. Only the records the data variable actually has are usable.
    const std::size_t n_axis = std::min(n_vals, static_cast<std::size_t>(file_nt));

    std::vector<double> time_vals;
    const bool widened = widen_amio_elements(view_data, dtype, n_axis, time_scale, time_offset, time_vals);
    amio_release_view(view);
    if (!widened) return axis;

    // Decode the axis using the file's own CF metadata. Missing/undecodable
    // units make bracket_from_coords return an invalid bracket, so
    // the caller degrades to the arithmetic bracket_from_cadence.
    auto read_text_attr = [&](const char* name) -> std::string {
        size_t len = 0;
        if (amio_get_var_attribute_text(dataset, tvar.c_str(), name, nullptr, 0, &len) != AMIO_OK) return std::string();
        std::string buf(len + 1, '\0');
        size_t got = 0;
        if (amio_get_var_attribute_text(dataset, tvar.c_str(), name, buf.data(), buf.size(), &got) != AMIO_OK) return std::string();
        buf.resize(got);
        return buf;
    };
    // Config overrides take precedence over the file's own attributes (for
    // files with missing or non-standard units/calendar).
    const std::string units = units_override.empty() ? read_text_attr("units") : units_override;
    const std::string calendar = calendar_override.empty() ? read_text_attr("calendar") : calendar_override;

    // CF bounds, when the axis advertises them, define each record's interval.
    // A bounds variable inherits its parent's units and packing, so the time
    // variable's scale/offset apply here too.
    std::vector<double> bounds_vals;
    const std::string bounds_var = read_text_attr("bounds");
    if (!bounds_var.empty()) {
        amio_view_handle bview = nullptr;
        if (amio_read(dataset, bounds_var.c_str(), 0, nullptr, &bview) == AMIO_OK) {
            const void* bdata = nullptr;
            size_t bsize = 0;
            amio_shape_t bshape{};
            amio_dtype_t bdtype = AMIO_DTYPE_F64;
            if (amio_view_data(bview, &bdata, &bsize) == AMIO_OK && amio_view_shape(bview, &bshape) == AMIO_OK &&
                amio_view_dtype(bview, &bdtype) == AMIO_OK) {
                size_t n_bounds = 1;
                for (int d = 0; d < bshape.rank; ++d) {
                    n_bounds *= static_cast<size_t>(bshape.extents[d]);
                }
                const std::size_t want = n_axis * 2;
                const std::size_t belem = amio_dtype_size(bdtype);
                if (n_bounds >= want && belem > 0 && bsize >= want * belem) {
                    if (!widen_amio_elements(bdata, bdtype, want, time_scale, time_offset, bounds_vals)) bounds_vals.clear();
                }
            }
            amio_release_view(bview);
        }
    }

    axis.values = std::move(time_vals);
    axis.bounds = std::move(bounds_vals);
    axis.units = units;
    axis.calendar = calendar;
    axis.var = tvar;
    axis.valid = true;
    return axis;
}

void warn_auto_time_label_once(const TimeAxis& axis, const std::string& time_label, const std::string& context) {
    // A single record has no spacing to judge.
    if (normalize_time_label(time_label) == "auto" && axis.bounds.empty() && axis.values.size() > 1) {
        const std::string subject = context.empty() ? ("Time axis '" + axis.var + "' (units '" + axis.units + "')") : ("Time axis for " + context);
        warn_auto_label_once(subject, axis.values, axis.units, axis.calendar);
    }
}

/**
 * @brief Read the file's time axis via AMIO and resolve the record bracket.
 *
 * Thin I/O wrapper around bracket_from_coords(). Returns an invalid bracket
 * (so the caller falls back to bracket_from_cadence) when read_time_axis()
 * cannot read the axis.
 */
RecordBracket bracket_from_dataset(amio_dataset_handle dataset, const std::string& time_var, const SimDateTime& dt, int file_nt,
                                   const std::string& tintalgo, int yearAlign, const std::string& taxmode, const std::string& units_override,
                                   const std::string& calendar_override, const std::string& time_label, const std::string& context) {
    if (!dt.valid) return RecordBracket{};
    const TimeAxis axis = read_time_axis(dataset, time_var, file_nt, units_override, calendar_override);
    if (!axis.valid) return RecordBracket{};
    warn_auto_time_label_once(axis, time_label, context);
    return bracket_from_coords(axis.values, axis.units, axis.calendar, dt, tintalgo, yearAlign, taxmode, time_label, axis.bounds);
}

bool rebase_time_axis(TimeAxis& axis, const std::string& units) {
    if (axis.units == units) return true;
    try {
        const CFTimeUnits from = parse_cf_units(axis.units);
        const CFTimeUnits to = parse_cf_units(units);
        const CalKind cal = parse_calendar(axis.calendar);
        if (!from.valid || !to.valid || cal == CalKind::Unsupported) return false;
        const auto reference = [&](const CFTimeUnits& cf) {
            return cal_to_nanos(cal, cf.reference) -
                   static_cast<std::int64_t>(std::llround(cf.offset_days * static_cast<double>(tick::nanos_per_day)));
        };
        const std::int64_t from_ref = reference(from);
        const std::int64_t to_ref = reference(to);
        constexpr std::int64_t npd = tick::nanos_per_day;
        const std::int64_t units_per_day = std::llround(1.0 / to.unit_days);
        if (units_per_day <= 0 || npd % units_per_day != 0) return false;
        const std::int64_t nanos_per_unit = npd / units_per_day;
        // Supported instants can be further apart than int64 nanoseconds span,
        // so subtract whole days and the sub-day remainders separately.
        const auto floor_div = [](std::int64_t a, std::int64_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); };
        const std::int64_t to_days = floor_div(to_ref, npd);
        const std::int64_t to_rem = to_ref - to_days * npd;
        const auto convert = [&](double value) {
            const std::int64_t nanos = cf_value_to_nanos(value, from, from_ref);
            const std::int64_t days = floor_div(nanos, npd);
            const std::int64_t rem = (nanos - days * npd) - to_rem;  // in (-npd, npd)
            const std::int64_t whole_units = (days - to_days) * units_per_day + floor_div(rem, nanos_per_unit);
            const std::int64_t leftover = rem - floor_div(rem, nanos_per_unit) * nanos_per_unit;
            return static_cast<double>(whole_units) + static_cast<double>(leftover) / static_cast<double>(nanos_per_unit);
        };
        std::vector<double> values(axis.values.size());
        std::vector<double> bounds(axis.bounds.size());
        std::transform(axis.values.begin(), axis.values.end(), values.begin(), convert);
        std::transform(axis.bounds.begin(), axis.bounds.end(), bounds.begin(), convert);
        axis.values = std::move(values);
        axis.bounds = std::move(bounds);
        axis.units = units;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace detail
}  // namespace cece
