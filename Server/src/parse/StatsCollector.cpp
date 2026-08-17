#include "StatsCollector.hpp"

#include <cmath>
#include <cstdio>

#include "../db/Fingerprint.hpp"

namespace byda {

double Welford::stddev() const noexcept { return std::sqrt(variance()); }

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

void StatsCollector::recordAnomaly(std::string_view line, ParseError err,
                                   std::string_view module, std::uint64_t lineNo,
                                   std::uint64_t byteOffset, std::string_view logTs) {
    ++anomalyLines_;
    errorCounts_[static_cast<std::size_t>(err)] += 1;

    std::string fp = fingerprintOf(line);
    auto it = anomalies_.find(fp);
    if (it == anomalies_.end()) {
        if (anomalies_.size() >= kMaxDistinctPatterns) { ++droppedPatterns_; return; }
        AnomalyAccum a;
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
        anomalies_.emplace(std::move(fp), std::move(a));
        return;
    }
    ++it->second.hits;
    it->second.lastLine = lineNo;
}

void StatsCollector::onLine(std::string_view line, std::uint64_t lineNo,
                            std::uint64_t byteOffset) {
    ++totalLines_;

    ParseError err = ParseError::Ok;
    const std::optional<LogRecord> rec = parseLine(line, err);

    if (!rec.has_value()) {
        if (err == ParseError::EmptyLine) { ++emptyLines_; return; }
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
    moduleHourly_[key] += 1;

    // Task 2: average speed from lines containing spd[...].
    double spd = 0.0;
    ParseError numErr = ParseError::Ok;
    if (extractNumeric(line, "spd", spd, numErr)) {
        speedTotal_.add(spd);
        speedHourly_[bucketKey(rec->date, rec->hour)].add(spd);
    } else if (numErr != ParseError::Ok) {
        // Structurally valid line carrying an unusable value: still an anomaly,
        // but the line itself was parsed, so statistics for task 1 remain valid.
        ++speedTotal_.outliers;
        speedHourly_[bucketKey(rec->date, rec->hour)].outliers += 1;
        recordAnomaly(line, numErr, rec->module, lineNo, byteOffset, rec->timestamp);
        ++validLines_;
        return;
    }

    // Semantic check on other numeric fields (catches CorruptPayload: rfLane[X]).
    for (const std::string_view k : {std::string_view("nodeUID"), std::string_view("rfLane")}) {
        double tmp = 0.0;
        ParseError e2 = ParseError::Ok;
        if (!extractNumeric(line, k, tmp, e2) && e2 != ParseError::Ok) {
            recordAnomaly(line, e2, rec->module, lineNo, byteOffset, rec->timestamp);
            ++validLines_;
            return;
        }
    }

    ++validLines_;
}

void StatsCollector::writeCsv(std::string& out) const {
    out += "# section,summary\n";
    out += "metric,value\n";
    out += "total_lines," + std::to_string(totalLines_) + "\n";
    out += "valid_lines," + std::to_string(validLines_) + "\n";
    out += "empty_lines," + std::to_string(emptyLines_) + "\n";
    out += "anomaly_lines," + std::to_string(anomalyLines_) + "\n";
    out += "distinct_anomaly_patterns," + std::to_string(anomalies_.size()) + "\n";
    out += "\n";

    out += "# section,module_hourly\n";
    out += "date,hour,module,count\n";
    for (const auto& kv : moduleHourly_) {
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
    out += "sample_count," + std::to_string(speedTotal_.count) + "\n";
    out += "average_spd," + fmt(speedTotal_.mean) + "\n";
    out += "stddev_spd," + fmt(speedTotal_.stddev()) + "\n";
    out += "min_spd," + fmt(speedTotal_.count ? speedTotal_.minV : 0.0) + "\n";
    out += "max_spd," + fmt(speedTotal_.count ? speedTotal_.maxV : 0.0) + "\n";
    out += "outlier_discarded," + std::to_string(speedTotal_.outliers) + "\n";
    out += "\n";

    out += "# section,speed_hourly\n";
    out += "bucket,sample_count,average_spd,stddev_spd,min_spd,max_spd,outliers\n";
    for (const auto& kv : speedHourly_) {
        const Welford& w = kv.second;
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
    for (std::size_t i = 0; i < kParseErrorCount; ++i) {
        if (errorCounts_[i] == 0) continue;
        out += toString(static_cast<ParseError>(i));
        out += ',' + std::to_string(errorCounts_[i]);
        out += '\n';
    }
    out += "\n";

    out += "# section,anomaly_patterns\n";
    out += "category,error_code,module,hits,first_line,last_line,sample\n";
    // Deterministic order: most frequent first, then by first occurrence.
    std::map<std::string, const AnomalyAccum*> ordered;
    for (const auto& kv : anomalies_) {
        std::array<char, 48> pre{};
        std::snprintf(pre.data(), pre.size(), "%012llu|%012llu",
                      static_cast<unsigned long long>(9999999999ull - kv.second.hits),
                      static_cast<unsigned long long>(kv.second.firstLine));
        ordered.emplace(std::string(pre.data()), &kv.second);
    }
    for (const auto& kv : ordered) {
        const AnomalyAccum& a = *kv.second;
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
