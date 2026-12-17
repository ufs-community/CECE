/**
 * @file test_stream_date_tokens.cpp
 * @brief End-to-end: a cece_data stream whose file name carries date tokens.
 *
 * Writes three daily files of hourly records (daily_%y4%m2%d2.nc, each with
 * its own "hours since <day>" reference) and the same records concatenated
 * into one file, then runs the real cece_standalone_driver on both. A run
 * crossing midnight brackets records from two files; its output must match
 * the concatenated file's bit for bit, with at most two daily files open at
 * once. Missing files are checked under taxmode limit and extend.
 */

#include <gtest/gtest.h>
#include <netcdf.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int kNx = 8;
constexpr int kNy = 4;
constexpr int kRecordsPerDay = 24;
const char* const kDays[] = {"20190321", "20190322", "20190323"};

double FieldValue(int day, int hour, int j, int i) {
    return 100.0 * day + hour + 0.25 * i + 0.125 * j;
}

// A record stamped `hour` hours after the midnight of day `day` (an index into kDays).
struct Stamp {
    int day;
    int hour;
};

// One file holding @p stamps, with time referenced to the midnight of day @p ref_day.
bool WriteStamps(const fs::path& path, int ref_day, const std::vector<Stamp>& stamps) {
    int ncid = -1;
    if (nc_create(path.c_str(), NC_NETCDF4 | NC_CLOBBER, &ncid) != NC_NOERR) return false;
    const int nt = static_cast<int>(stamps.size());
    int t_dim = -1, y_dim = -1, x_dim = -1;
    nc_def_dim(ncid, "time", NC_UNLIMITED, &t_dim);
    nc_def_dim(ncid, "lat", kNy, &y_dim);
    nc_def_dim(ncid, "lon", kNx, &x_dim);
    int t_var = -1, y_var = -1, x_var = -1, f_var = -1;
    nc_def_var(ncid, "time", NC_DOUBLE, 1, &t_dim, &t_var);
    nc_def_var(ncid, "lat", NC_DOUBLE, 1, &y_dim, &y_var);
    nc_def_var(ncid, "lon", NC_DOUBLE, 1, &x_dim, &x_var);
    const int dims[] = {t_dim, y_dim, x_dim};
    nc_def_var(ncid, "FLUX", NC_DOUBLE, 3, dims, &f_var);
    const std::string day = kDays[ref_day];
    const std::string units = "hours since " + day.substr(0, 4) + "-" + day.substr(4, 2) + "-" + day.substr(6, 2) + " 00:00:00";
    nc_put_att_text(ncid, t_var, "units", units.size(), units.c_str());
    nc_put_att_text(ncid, t_var, "calendar", 9, "gregorian");
    nc_put_att_text(ncid, y_var, "units", 13, "degrees_north");
    nc_put_att_text(ncid, x_var, "units", 12, "degrees_east");
    nc_enddef(ncid);

    std::vector<double> lat(kNy), lon(kNx), time(nt), flux(static_cast<size_t>(nt) * kNy * kNx);
    for (int j = 0; j < kNy; ++j) lat[j] = -90.0 + (j + 0.5) * 180.0 / kNy;
    for (int i = 0; i < kNx; ++i) lon[i] = -180.0 + (i + 0.5) * 360.0 / kNx;
    for (int t = 0; t < nt; ++t) {
        time[t] = (stamps[t].day - ref_day) * kRecordsPerDay + stamps[t].hour;
        for (int j = 0; j < kNy; ++j) {
            for (int i = 0; i < kNx; ++i) {
                flux[(static_cast<size_t>(t) * kNy + j) * kNx + i] = FieldValue(stamps[t].day, stamps[t].hour, j, i);
            }
        }
    }
    const size_t start[] = {0, 0, 0};
    const size_t count[] = {static_cast<size_t>(nt), kNy, kNx};
    bool ok = nc_put_var_double(ncid, y_var, lat.data()) == NC_NOERR && nc_put_var_double(ncid, x_var, lon.data()) == NC_NOERR &&
              nc_put_vara_double(ncid, t_var, start, count, time.data()) == NC_NOERR &&
              nc_put_vara_double(ncid, f_var, start, count, flux.data()) == NC_NOERR;
    return nc_close(ncid) == NC_NOERR && ok;
}

// Stamps on day @p day at hours [first_hour, last_hour].
std::vector<Stamp> Hours(int day, int first_hour, int last_hour) {
    std::vector<Stamp> stamps;
    for (int hour = first_hour; hour <= last_hour; ++hour) stamps.push_back({day, hour});
    return stamps;
}

// One file of hourly records for days [first_day, first_day + n_days), with
// time referenced to the first day's midnight.
bool WriteRecords(const fs::path& path, int first_day, int n_days, int records_per_day = kRecordsPerDay) {
    std::vector<Stamp> stamps;
    for (int t = 0; t < n_days * records_per_day; ++t) {
        stamps.push_back({first_day + t / records_per_day, (t % records_per_day) * kRecordsPerDay / records_per_day});
    }
    return WriteStamps(path, first_day, stamps);
}

std::vector<double> ReadValues(const fs::path& path, const std::string& variable) {
    std::vector<double> values;
    int ncid = -1;
    if (nc_open(path.c_str(), NC_NOWRITE, &ncid) != NC_NOERR) return values;
    int var_id = -1;
    if (nc_inq_varid(ncid, variable.c_str(), &var_id) == NC_NOERR) {
        int ndims = 0;
        nc_inq_varndims(ncid, var_id, &ndims);
        std::vector<int> dims(ndims);
        nc_inq_vardimid(ncid, var_id, dims.data());
        size_t n = 1;
        for (int dim : dims) {
            size_t len = 0;
            nc_inq_dimlen(ncid, dim, &len);
            n *= len;
        }
        values.resize(n);
        nc_get_var_double(ncid, var_id, values.data());
    }
    nc_close(ncid);
    return values;
}

std::vector<fs::path> OutputFiles(const fs::path& dir) {
    std::vector<fs::path> files;
    if (!fs::is_directory(dir)) return files;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.path().extension() == ".nc") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::string ReadText(const fs::path& path) {
    std::ifstream in(path);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// Each of the @p steps outputs in @p actual matches @p expected bit for bit.
void ExpectSameOutputs(const fs::path& actual, const fs::path& expected, size_t steps) {
    const auto actual_files = OutputFiles(actual);
    const auto expected_files = OutputFiles(expected);
    ASSERT_EQ(actual_files.size(), steps);
    ASSERT_EQ(expected_files.size(), steps);
    for (size_t k = 0; k < steps; ++k) {
        const auto values = ReadValues(actual_files[k], "flux");
        ASSERT_FALSE(values.empty()) << actual_files[k];
        EXPECT_EQ(values, ReadValues(expected_files[k], "flux")) << actual_files[k].filename();
    }
}

class StreamDateTokens : public ::testing::Test {
   protected:
    void SetUp() override {
        driver_ = std::getenv("CECE_DRIVER") ? std::getenv("CECE_DRIVER") : CECE_DATE_TOKENS_DRIVER;
        if (!fs::is_regular_file(driver_)) GTEST_SKIP() << "cece_standalone_driver not found: " << driver_;
        scratch_ = fs::temp_directory_path() / ("cece_date_tokens_" + std::to_string(::getpid()));
        fs::remove_all(scratch_);
        fs::create_directories(scratch_);
        for (int d = 0; d < 3; ++d) ASSERT_TRUE(WriteRecords(scratch_ / ("daily_" + std::string(kDays[d]) + ".nc"), d, 1));
        ASSERT_TRUE(WriteRecords(scratch_ / "all_days.nc", 0, 3));
    }

    void TearDown() override {
        std::error_code ec;
        if (!scratch_.empty()) fs::remove_all(scratch_, ec);
    }

    // Run the driver; returns the output directory. The driver log is <tag>.log.
    fs::path Run(const std::string& tag, const std::string& file, const std::string& start, const std::string& end,
                 const std::string& extra_stream_keys = "", const std::string& time_label = "center") {
        const fs::path out_dir = scratch_ / ("out_" + tag);
        fs::remove_all(out_dir);
        fs::create_directories(out_dir);
        const fs::path config = scratch_ / (tag + ".yaml");
        std::ofstream yaml(config);
        const bool weekly = extra_stream_keys.find("use_local_time: true") != std::string::npos;
        if (weekly) {
            yaml << "local_time:\n  enabled: true\n  grid_file: \"" << (fs::path(CECE_SOURCE_DIR) / "data" / "utc_grid_720r.rle").string() << "\"\n";
        }
        yaml << "driver:\n"
             << "  start_time: \"" << start << "\"\n"
             << "  end_time: \"" << end << "\"\n"
             << "  timestep_seconds: 1800\n"
             << "  geometry_reconstruction: \"rectilinear_midpoint\"\n"
             << "  grid:\n    nx: " << kNx << "\n    ny: " << kNy << "\n"
             << grid_extents_ << "species:\n  flux:\n    - field: \"FLUX\"\n      operation: \"add\"\n"
             << "cece_data:\n  streams:\n"
             << "    - name: \"DAILY\"\n"
             << "      file: \"" << (scratch_ / file).string() << "\"\n"
             << "      tintalgo: "
             << (!tintalgo_.empty() ? tintalgo_
                 : weekly           ? "nearest"
                                    : "linear")
             << "\n"
             << "      time_label: \"" << time_label << "\"\n"
             << "      mapalgo: \"consd\"\n"
             << "      geometry_reconstruction: \"rectilinear_midpoint\"\n"
             << extra_stream_keys << "      variables:\n        - file: \"FLUX\"\n          model: \"FLUX\"\n"
             << "output:\n  enabled: true\n  directory: \"" << out_dir.string() << "\"\n"
             << "  filename_pattern: \"out_{YYYY}{MM}{DD}_{HH}{mm}{ss}.nc\"\n  frequency_steps: 1\n"
             << "  fields:\n    - name: flux\n";
        yaml.close();
        const fs::path log = scratch_ / (tag + ".log");
        const std::string command = driver_.string() + " " + config.string() + " > \"" + log.string() + "\" 2>&1";
        // NOLINTNEXTLINE(concurrency-mt-unsafe) - single-threaded test
        exit_status_ = std::system(command.c_str());
        return out_dir;
    }

    std::string Log(const std::string& tag) const {
        return ReadText(scratch_ / (tag + ".log"));
    }

    fs::path driver_;
    fs::path scratch_;
    std::string grid_extents_ = "    lon_min: -180.0\n    lon_max: 180.0\n    lat_min: -90.0\n    lat_max: 90.0\n";
    std::string tintalgo_;  ///< overrides the default (linear; nearest for weekly runs)
    int exit_status_ = 0;
};

TEST_F(StreamDateTokens, CrossingMidnightMatchesTheConcatenatedFile) {
    const fs::path templated = Run("templated", "daily_%y4%m2%d2.nc", "2019-03-21T18:00:00", "2019-03-23T06:00:00");
    ASSERT_EQ(exit_status_, 0) << Log("templated");
    const fs::path single = Run("single", "all_days.nc", "2019-03-21T18:00:00", "2019-03-23T06:00:00");
    ASSERT_EQ(exit_status_, 0) << Log("single");

    const auto templated_files = OutputFiles(templated);
    const auto single_files = OutputFiles(single);
    ASSERT_EQ(templated_files.size(), 72u) << Log("templated");
    ASSERT_EQ(single_files.size(), templated_files.size()) << Log("single");
    for (size_t k = 0; k < templated_files.size(); ++k) {
        EXPECT_EQ(templated_files[k].filename(), single_files[k].filename());
        const auto a = ReadValues(templated_files[k], "flux");
        const auto b = ReadValues(single_files[k], "flux");
        ASSERT_FALSE(a.empty()) << templated_files[k];
        EXPECT_EQ(a, b) << "output differs at " << templated_files[k].filename();
    }

    // At most two daily files are open at any step.
    std::istringstream log(Log("templated"));
    std::set<std::string> open;
    size_t max_open = 0;
    int opens = 0;
    for (std::string line; std::getline(log, line);) {
        const auto quoted = [&](const std::string& marker) -> std::string {
            const auto pos = line.find(marker);
            if (pos == std::string::npos) return {};
            const auto begin = pos + marker.size();
            return line.substr(begin, line.find('\'', begin) - begin);
        };
        if (const std::string path = quoted("AMIO: open '"); path.find("daily_") != std::string::npos) {
            open.insert(path);
            ++opens;
        }
        if (const std::string path = quoted("AMIO: close '"); !path.empty()) open.erase(path);
        max_open = std::max(max_open, open.size());
    }
    EXPECT_EQ(opens, 3) << "the run should open each day's file once";
    EXPECT_LE(max_open, 2u);
}

TEST_F(StreamDateTokens, GridIsInferredFromTheStartDateFile) {
    // Extents that disagree with the files show whether the grid was read from
    // the expanded file or generated from these fallbacks.
    grid_extents_ = "    lon_min: 0.0\n    lon_max: 90.0\n    lat_min: 0.0\n    lat_max: 45.0\n";
    const auto out = Run("grid_from_file", "daily_%y4%m2%d2.nc", "2019-03-22T06:00:00", "2019-03-22T06:30:00");
    ASSERT_EQ(exit_status_, 0) << Log("grid_from_file");
    const auto files = OutputFiles(out);
    ASSERT_EQ(files.size(), 1u);
    EXPECT_EQ(ReadValues(files.front(), "lon"), ReadValues(scratch_ / "daily_20190322.nc", "lon")) << Log("grid_from_file");
    EXPECT_EQ(ReadValues(files.front(), "lat"), ReadValues(scratch_ / "daily_20190322.nc", "lat")) << Log("grid_from_file");
}

TEST_F(StreamDateTokens, StartLabelUsesThePreviousFileAtMidnight) {
    const auto templated = Run("templated_start", "daily_%y4%m2%d2.nc", "2019-03-22T00:00:00", "2019-03-22T00:30:00", "", "start");
    ASSERT_EQ(exit_status_, 0) << Log("templated_start");
    const auto single = Run("single_start", "all_days.nc", "2019-03-22T00:00:00", "2019-03-22T00:30:00", "", "start");
    ASSERT_EQ(exit_status_, 0) << Log("single_start");
    const auto templated_files = OutputFiles(templated);
    const auto single_files = OutputFiles(single);
    ASSERT_EQ(templated_files.size(), 1u);
    ASSERT_EQ(single_files.size(), 1u);
    EXPECT_NE(Log("templated_start").find("AMIO: open '" + (scratch_ / "daily_20190321.nc").string()), std::string::npos);
    const auto values = ReadValues(templated_files.front(), "flux");
    ASSERT_FALSE(values.empty());
    EXPECT_EQ(values, ReadValues(single_files.front(), "flux"));
}

// A file's last start-labeled record is centered halfway to the next file's
// first stamp, which here is further away than the spacing inside the file.
TEST_F(StreamDateTokens, StartLabelCentersTheLastRecordOnTheNextFile) {
    ASSERT_TRUE(WriteStamps(scratch_ / "daily_20190322.nc", 1, Hours(1, 3, 23)));
    auto concatenated = Hours(0, 0, 23);
    const auto day2 = Hours(1, 3, 23);
    concatenated.insert(concatenated.end(), day2.begin(), day2.end());
    ASSERT_TRUE(WriteStamps(scratch_ / "all_days.nc", 0, concatenated));
    // At 23:00 linear weights record 23 by 0.2, not 0.5; at 23:30 nearest picks record 22, not 23.
    for (const std::string tintalgo : {"linear", "nearest"}) {
        SCOPED_TRACE(tintalgo);
        tintalgo_ = tintalgo;
        const auto templated = Run("start_gap", "daily_%y4%m2%d2.nc", "2019-03-21T22:00:00", "2019-03-22T00:00:00", "", "start");
        ASSERT_EQ(exit_status_, 0) << Log("start_gap");
        const auto single = Run("start_gap_single", "all_days.nc", "2019-03-21T22:00:00", "2019-03-22T00:00:00", "", "start");
        ASSERT_EQ(exit_status_, 0) << Log("start_gap_single");
        ExpectSameOutputs(templated, single, 4);
    }
}

// Likewise a file's first end-labeled record is centered halfway back to the
// previous file's last stamp.
TEST_F(StreamDateTokens, EndLabelCentersTheFirstRecordOnThePreviousFile) {
    ASSERT_TRUE(WriteStamps(scratch_ / "daily_20190321.nc", 0, Hours(0, 0, 20)));
    auto concatenated = Hours(0, 0, 20);
    const auto day2 = Hours(1, 0, 23);
    concatenated.insert(concatenated.end(), day2.begin(), day2.end());
    ASSERT_TRUE(WriteStamps(scratch_ / "all_days.nc", 0, concatenated));
    // At 00:00 on the second day the weight is 0.8, not 0.5.
    const auto templated = Run("end_gap", "daily_%y4%m2%d2.nc", "2019-03-21T23:00:00", "2019-03-22T01:00:00", "", "end");
    ASSERT_EQ(exit_status_, 0) << Log("end_gap");
    const auto single = Run("end_gap_single", "all_days.nc", "2019-03-21T23:00:00", "2019-03-22T01:00:00", "", "end");
    ASSERT_EQ(exit_status_, 0) << Log("end_gap_single");
    ExpectSameOutputs(templated, single, 4);
}

TEST_F(StreamDateTokens, SingleRecordDailyFilesMatchConcatenatedAutoLabels) {
    for (int d = 0; d < 3; ++d) ASSERT_TRUE(WriteRecords(scratch_ / ("daily_" + std::string(kDays[d]) + ".nc"), d, 1, 1));
    ASSERT_TRUE(WriteRecords(scratch_ / "all_days.nc", 0, 3, 1));
    const auto templated = Run("templated_auto", "daily_%y4%m2%d2.nc", "2019-03-22T00:00:00", "2019-03-23T06:00:00", "", "auto");
    ASSERT_EQ(exit_status_, 0) << Log("templated_auto");
    const auto single = Run("single_auto", "all_days.nc", "2019-03-22T00:00:00", "2019-03-23T06:00:00", "", "auto");
    ASSERT_EQ(exit_status_, 0) << Log("single_auto");
    const auto expected = OutputFiles(single);
    const auto actual = OutputFiles(templated);
    ASSERT_EQ(actual.size(), 60u);
    ASSERT_EQ(actual.size(), expected.size());
    for (size_t i = 0; i < actual.size(); ++i) {
        const auto values = ReadValues(actual[i], "flux");
        ASSERT_FALSE(values.empty());
        EXPECT_EQ(values, ReadValues(expected[i], "flux")) << actual[i].filename();
    }
    Run("auto_alone", "daily_%y4%m2%d2.nc", "2019-03-23T13:00:00", "2019-03-23T13:30:00", "", "auto");
    ASSERT_EQ(exit_status_, 0) << Log("auto_alone");
    EXPECT_NE(Log("auto_alone").find("no file for 2019-03-24T00:00"), std::string::npos) << Log("auto_alone");
    // The joined files show the daily spacing, so the lone file is not reported as instantaneous.
    EXPECT_EQ(Log("auto_alone").find("reads its records as instantaneous"), std::string::npos) << Log("auto_alone");
    const auto fixed = Run("fixed_auto", "daily_20190323.nc", "2019-03-23T13:00:00", "2019-03-23T13:30:00", "", "auto");
    ASSERT_EQ(exit_status_, 0) << Log("fixed_auto");
    EXPECT_EQ(ReadValues(OutputFiles(scratch_ / "out_auto_alone").front(), "flux"), ReadValues(OutputFiles(fixed).front(), "flux"));
}

// With only the simulation date's file present, a templated stream behaves
// exactly like that file named directly, under the same default taxmode.
TEST_F(StreamDateTokens, LoneFileMatchesTheFixedFileName) {
    for (const int records : {kRecordsPerDay, 1}) {
        for (const std::string tintalgo : {"linear", "nearest"}) {
            SCOPED_TRACE(std::to_string(records) + " records, " + tintalgo);
            fs::create_directories(scratch_ / "alone");
            ASSERT_TRUE(WriteRecords(scratch_ / "alone" / "daily_20190322.nc", 1, 1, records));
            tintalgo_ = tintalgo;
            const auto templated = Run("lone_templated", "alone/daily_%y4%m2%d2.nc", "2019-03-22T00:00:00", "2019-03-23T00:00:00");
            ASSERT_EQ(exit_status_, 0) << Log("lone_templated");
            const auto fixed = Run("lone_fixed", "alone/daily_20190322.nc", "2019-03-22T00:00:00", "2019-03-23T00:00:00");
            ASSERT_EQ(exit_status_, 0) << Log("lone_fixed");
            const auto actual = OutputFiles(templated);
            const auto expected = OutputFiles(fixed);
            ASSERT_EQ(actual.size(), 48u);
            ASSERT_EQ(expected.size(), actual.size());
            for (size_t i = 0; i < actual.size(); ++i) {
                const auto values = ReadValues(actual[i], "flux");
                ASSERT_FALSE(values.empty());
                EXPECT_EQ(values, ReadValues(expected[i], "flux")) << actual[i].filename();
            }
        }
    }
}

TEST_F(StreamDateTokens, LocalWeeklyCacheReloadsRecordsOnFileChange) {
    for (int d = 0; d < 2; ++d) ASSERT_TRUE(WriteRecords(scratch_ / ("daily_" + std::string(kDays[d]) + ".nc"), d, 1, 7));
    const std::string weekly_keys = "      cadence: weekly\n      use_local_time: true\n";
    const auto actual = Run("weekly", "daily_%y4%m2%d2.nc", "2019-03-21T23:30:00", "2019-03-22T00:30:00", weekly_keys);
    ASSERT_EQ(exit_status_, 0) << Log("weekly");
    const auto expected = Run("fixed_weekly", "daily_20190322.nc", "2019-03-22T00:00:00", "2019-03-22T00:30:00", weekly_keys);
    ASSERT_EQ(exit_status_, 0) << Log("fixed_weekly");
    const auto actual_files = OutputFiles(actual);
    const auto expected_files = OutputFiles(expected);
    ASSERT_EQ(actual_files.size(), 2u);
    ASSERT_EQ(expected_files.size(), 1u);
    const auto values = ReadValues(actual_files.back(), "flux");
    ASSERT_FALSE(values.empty());
    EXPECT_EQ(values, ReadValues(expected_files.front(), "flux"));
}

TEST_F(StreamDateTokens, MissingNeighborFailsByNameUnderLimit) {
    fs::remove(scratch_ / "daily_20190322.nc");
    Run("limit", "daily_%y4%m2%d2.nc", "2019-03-21T22:00:00", "2019-03-22T00:00:00", "      taxmode: \"limit\"\n");
    EXPECT_NE(exit_status_, 0);
    EXPECT_NE(Log("limit").find("stream 'DAILY': no file for 2019-03-22T00:00 after expanding"), std::string::npos) << Log("limit");
}

TEST_F(StreamDateTokens, MissingNeighborHoldsTheLastRecordUnderExtend) {
    fs::remove(scratch_ / "daily_20190322.nc");
    const fs::path out = Run("extend", "daily_%y4%m2%d2.nc", "2019-03-21T22:00:00", "2019-03-22T00:00:00", "      taxmode: \"extend\"\n");
    const auto files = OutputFiles(out);
    ASSERT_EQ(exit_status_, 0) << Log("extend");
    ASSERT_GE(files.size(), 2u) << Log("extend");
    EXPECT_NE(Log("extend").find("alone with taxmode 'extend'"), std::string::npos) << Log("extend");
    // The last two steps, 23:00 (record 23 exactly) and 23:30, both read record 23.
    EXPECT_EQ(ReadValues(files[files.size() - 2], "flux"), ReadValues(files.back(), "flux"));
}

// A lone single record has no interval to cover the simulation time, so an
// explicit limit fails when the neighboring file it needs is missing.
TEST_F(StreamDateTokens, SingleRecordFailsUnderLimitWithoutTheNeededNeighbor) {
    for (int d = 0; d < 3; ++d) ASSERT_TRUE(WriteRecords(scratch_ / ("daily_" + std::string(kDays[d]) + ".nc"), d, 1, 1));
    const std::string limit = "      taxmode: \"limit\"\n";
    Run("single_limit_joined", "daily_%y4%m2%d2.nc", "2019-03-22T06:00:00", "2019-03-22T06:30:00", limit);
    EXPECT_EQ(exit_status_, 0) << Log("single_limit_joined");
    Run("single_limit", "daily_%y4%m2%d2.nc", "2019-03-23T06:00:00", "2019-03-23T06:30:00", limit);
    EXPECT_NE(exit_status_, 0);
    EXPECT_NE(Log("single_limit").find("stream 'DAILY': no file for 2019-03-24T00:00 after expanding"), std::string::npos) << Log("single_limit");
    // The default taxmode holds the record, like a fixed single-record file.
    Run("single_cycle", "daily_%y4%m2%d2.nc", "2019-03-23T06:00:00", "2019-03-23T06:30:00");
    EXPECT_EQ(exit_status_, 0) << Log("single_cycle");
}

TEST_F(StreamDateTokens, MissingCurrentFileAlwaysFails) {
    Run("current", "daily_%y4%m2%d2.nc", "2019-03-24T00:00:00", "2019-03-24T01:00:00", "      taxmode: \"extend\"\n");
    EXPECT_NE(exit_status_, 0);
    EXPECT_NE(Log("current").find("stream 'DAILY': no file for 2019-03-24T00:00 after expanding"), std::string::npos) << Log("current");
}

}  // namespace
