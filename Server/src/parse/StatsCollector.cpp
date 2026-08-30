#include "StatsCollector.hpp"

#include <cmath>
#include <cstdio>

#include "../db/Fingerprint.hpp"

namespace byda {

double welford::stddev() const noexcept { return std::sqrt(variance()); }

namespace {

std::string bucketKey(std::string_view date, int hour) {
    std::string k(date);
    k += ' ';
    k += static_cast<char>('0' + (hour / 10));
    k += static_cast<char>('0' + (hour % 10));
    k += ":00:00";
    return k;
}

std::string fmt(double v) {
    std::array<char, 64> buf{};
    const int n = std::snprintf(buf.data(), buf.size(), "%.6f", v);
    return (n > 0) ? std::string(buf.data(), static_cast<std::size_t>(n)) : std::string("0.000000");
}

// Sort key base: subtracting the hit count from a constant turns 'most hits
// first' into a plain ascending string sort. It only has to exceed any possible
// hit count for a single run.
constexpr unsigned long long HIT_SORT_BASE = 9999999999ull;

// RFC4180-ish quoting so corrupt samples never break the CSV.
std::string csvEscape(std::string_view s) {
    bool need = false;
    for (const char c : s) {
        if (c == ',' || c == '"' || c == '\n' || c == '\r') { need = true; break; }
    }
    if (!need) return std::string(s);
    std::string out;
    out.reserve(s.size() + 8);
    out += '"';
    for (const char c : s) { out += c; if (c == '"') out += '"'; }
    out += '"';
    return out;
}

} // namespace

// Bucket maps are the only unbounded aggregation state in the parser, so both
// insertions go through these helpers: an existing key is always updated, a new
// key is only created while the map is below its cap (adversarial input just
// increments _droppedBuckets instead of growing memory).
void StatsCollector::bumpModuleBucket(const std::string& key) {
    auto it = _moduleHourly.find(key);
    if (it != _moduleHourly.end()) { it->second += 1; return; }
    if (_moduleHourly.size() >= MAX_MODULE_BUCKETS) { ++_droppedBuckets; return; }
    _moduleHourly.emplace(key, 1);
}

welford* StatsCollector::speedBucket(const std::string& key) {
    auto it = _speedHourly.find(key);
    if (it != _speedHourly.end()) return &it->second;
    if (_speedHourly.size() >= MAX_SPEED_BUCKETS) { ++_droppedBuckets; return nullptr; }
    return &_speedHourly[key];
}

void StatsCollector::recordAnomaly(std::string_view line, parse_error err,
                                   std::string_view module, std::uint64_t lineNo,
                                   std::uint64_t byteOffset, std::string_view logTs) {
    ++_anomalyLines;
    _errorCounts[static_cast<std::size_t>(err)] += 1;

    std::string fp = fingerprintOf(line);
    auto it = _anomalies.find(fp);
    if (it == _anomalies.end()) {
        if (_anomalies.size() >= MAX_DISTINCT_PATTERNS) { ++_droppedPatterns; return; }
        anomaly_accum a;
        a.fingerprint = fp;
        a.sample      = makeSample(line, a.truncated);
        a.category    = categorize(err);
        a.error       = err;
        a.module.assign(module.begin(), module.end());
        a.hits        = 1;
        a.firstLine   = lineNo;
        a.lastLine    = lineNo;
        a.firstOffset = byteOffset;
        a.logTs.assign(logTs.begin(), logTs.end());
        _anomalies.emplace(std::move(fp), std::move(a));
        return;
    }
    ++it->second.hits;
    it->second.lastLine = lineNo;
}

void StatsCollector::onLine(std::string_view line, std::uint64_t lineNo,
                            std::uint64_t byteOffset, bool truncated) {
    ++_totalLines;

    // An over-long line reached us as a bounded prefix. Parsing it would produce a
    // misleading verdict, so it is reported for what it is: an OVERSIZE anomaly.
    if (truncated) {
        ++_truncatedLines;
        recordAnomaly(line, parse_error::line_too_long, std::string_view{}, lineNo, byteOffset,
                      std::string_view{});
        return;
    }

    parse_error err = parse_error::ok;
    const std::optional<log_record> rec = parseLine(line, err);

    if (!rec.has_value()) {
        if (err == parse_error::empty_line) { ++_emptyLines; return; }
        recordAnomaly(line, err, std::string_view{}, lineNo, byteOffset, std::string_view{});
        return;
    }

    // Task 1: module occurrences grouped by hour bucket.
    std::string key(rec->date);
    key += '|';
    key += static_cast<char>('0' + (rec->hour / 10));
    key += static_cast<char>('0' + (rec->hour % 10));
    key += '|';
    key.append(rec->module.begin(), rec->module.end());
    bumpModuleBucket(key);

    // Task 2: average speed from lines containing spd[...].
    double spd = 0.0;
    parse_error numErr = parse_error::ok;
    if (extractNumeric(line, "spd", spd, numErr)) {
        _speedTotal.add(spd);
        if (welford* w = speedBucket(bucketKey(rec->date, rec->hour))) w->add(spd);
    } else if (numErr != parse_error::ok) {
        // Structurally valid line carrying an unusable value: still an anomaly,
        // but the line itself was parsed, so statistics for task 1 remain valid.
        ++_speedTotal.outliers;
        if (welford* w = speedBucket(bucketKey(rec->date, rec->hour))) w->outliers += 1;
        recordAnomaly(line, numErr, rec->module, lineNo, byteOffset, rec->timestamp);
        ++_validLines;
        return;
    }

    // Semantic check on other numeric fields (catches CorruptPayload: rfLane[X]).
    for (const std::string_view k : {std::string_view("nodeUID"), std::string_view("rfLane")}) {
        double tmp = 0.0;
        parse_error e2 = parse_error::ok;
        if (!extractNumeric(line, k, tmp, e2) && e2 != parse_error::ok) {
            recordAnomaly(line, e2, rec->module, lineNo, byteOffset, rec->timestamp);
            ++_validLines;
            return;
        }
    }

    ++_validLines;
}

void StatsCollector::writeCsv(std::string& out) const {
    out += "# section,summary\n";
    out += "metric,value\n";
    out += "total_lines," + std::to_string(_totalLines) + "\n";
    out += "valid_lines," + std::to_string(_validLines) + "\n";
    out += "empty_lines," + std::to_string(_emptyLines) + "\n";
    out += "anomaly_lines," + std::to_string(_anomalyLines) + "\n";
    out += "distinct_anomaly_patterns," + std::to_string(_anomalies.size()) + "\n";
    out += "truncated_lines," + std::to_string(_truncatedLines) + "\n";
    out += "dropped_patterns," + std::to_string(_droppedPatterns) + "\n";
    out += "dropped_buckets," + std::to_string(_droppedBuckets) + "\n";
    out += "\n";

    out += "# section,module_hourly\n";
    out += "date,hour,module,count\n";
    for (const auto& kv : _moduleHourly) {
        const std::string& k = kv.first;
        const std::size_t p1 = k.find('|');
        const std::size_t p2 = k.find('|', p1 + 1);
        out += k.substr(0, p1);
        out += ',';
        out += k.substr(p1 + 1, p2 - p1 - 1);
        out += ',';
        out += csvEscape(k.substr(p2 + 1));
        out += ',';
        out += std::to_string(kv.second);
        out += '\n';
    }
    out += "\n";

    out += "# section,speed_total\n";
    out += "metric,value\n";
    out += "sample_count," + std::to_string(_speedTotal.count) + "\n";
    out += "average_spd," + fmt(_speedTotal.mean) + "\n";
    out += "stddev_spd," + fmt(_speedTotal.stddev()) + "\n";
    out += "min_spd," + fmt(_speedTotal.count ? _speedTotal.minV : 0.0) + "\n";
    out += "max_spd," + fmt(_speedTotal.count ? _speedTotal.maxV : 0.0) + "\n";
    out += "outlier_discarded," + std::to_string(_speedTotal.outliers) + "\n";
    out += "\n";

    out += "# section,speed_hourly\n";
    out += "bucket,sample_count,average_spd,stddev_spd,min_spd,max_spd,outliers\n";
    for (const auto& kv : _speedHourly) {
        const welford& w = kv.second;
        out += csvEscape(kv.first);
        out += ',' + std::to_string(w.count);
        out += ',' + fmt(w.mean);
        out += ',' + fmt(w.stddev());
        out += ',' + fmt(w.count ? w.minV : 0.0);
        out += ',' + fmt(w.count ? w.maxV : 0.0);
        out += ',' + std::to_string(w.outliers);
        out += '\n';
    }
    out += "\n";

    out += "# section,errors\n";
    out += "error_type,count\n";
    for (std::size_t i = 0; i < PARSE_ERROR_COUNT; ++i) {
        if (_errorCounts[i] == 0) continue;
        out += toString(static_cast<parse_error>(i));
        out += ',' + std::to_string(_errorCounts[i]);
        out += '\n';
    }
    out += "\n";

    out += "# section,anomaly_patterns\n";
    out += "category,error_code,module,hits,first_line,last_line,sample\n";
    // Deterministic order: most frequent first, then by first occurrence.
    std::map<std::string, const anomaly_accum*> ordered;
    for (const auto& kv : _anomalies) {
        std::array<char, 48> pre{};
        std::snprintf(pre.data(), pre.size(), "%012llu|%012llu",
                      static_cast<unsigned long long>(HIT_SORT_BASE - kv.second.hits),
                      static_cast<unsigned long long>(kv.second.firstLine));
        ordered.emplace(std::string(pre.data()), &kv.second);
    }
    for (const auto& kv : ordered) {
        const anomaly_accum& a = *kv.second;
        out += toString(a.category);
        out += ',';
        out += toString(a.error);
        out += ',';
        out += csvEscape(a.module);
        out += ',' + std::to_string(a.hits);
        out += ',' + std::to_string(a.firstLine);
        out += ',' + std::to_string(a.lastLine);
        out += ',';
        out += csvEscape(a.sample);
        out += '\n';
    }
}

} // namespace byda
