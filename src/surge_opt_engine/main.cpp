#include "../common/common.hpp"
#include "../common/shared_json.hpp"
#include "demand_model.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace {
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }

struct Observation {
    long long epoch = 0;
    int bikes = 0;
    int docks = 0;
    bool renting = true;
    bool returning = true;
    std::string quality;
};
struct NetworkObservation {
    long long epoch = 0;
    int bikes = 0;
    int docks = 0;
    int stations = 0;
    bool synthetic = false;
};
struct VelocityResult {
    double bikes_per_min = 0.0;
    double docks_per_min = 0.0;
    double coverage_minutes = 0.0;
    std::string confidence = "insufficient";
    bool valid = false;
};
struct DeadZoneResult {
    double empty_bikes_minutes_24h = 0.0;
    double full_docks_minutes_24h = 0.0;
    double currently_empty_minutes = 0.0;
    double currently_full_minutes = 0.0;
};
struct StationCalc {
    std::string id, name, risk = "normal", risk_type = "none", reason, region;
    std::string data_quality = "unknown", confidence = "insufficient";
    double lat = 0, lon = 0;
    double bike_velocity = 0, dock_velocity = 0;
    double bike_velocity_15m = 0, dock_velocity_15m = 0;
    double bike_velocity_30m = 0, dock_velocity_30m = 0;
    double minutes_to_empty = -1, minutes_to_full = -1;
    double empty_bikes_minutes_24h = 0, full_docks_minutes_24h = 0;
    double currently_empty_minutes = 0, currently_full_minutes = 0;
    double history_coverage_minutes = 0;
    int history_observations = 0;
    int bikes = 0, docks = 0, capacity = 0, effective_bikes = 0, effective_docks = 0;
    int disabled_bikes = 0, disabled_docks = 0;
    int mechanical_bikes = 0, ebikes = 0, unclassified_bikes = 0;
    int risk_score = 0;
    bool synthetic = false;
    bool scenario_adjusted = false;
    bool installed = true, renting = true, returning = true;
    double observed_bike_velocity = 0.0, observed_dock_velocity = 0.0;
    bool forecast_available = false;
    bool forecast_risk_eligible = false;
    double forecast_departures_60m = 0.0, forecast_arrivals_60m = 0.0;
    double forecast_net_change_60m = 0.0;
    double forecast_bikes_60m = 0.0, forecast_docks_60m = 0.0;
    double forecast_empty_probability = 0.0, forecast_full_probability = 0.0;
    double forecast_sigma = 0.0;
    std::string forecast_confidence = "unavailable";
};

double haversine_km(double lat1, double lon1, double lat2, double lon2) {
    constexpr double pi = 3.14159265358979323846;
    const double r = 6371.0;
    const double dlat = (lat2 - lat1) * pi / 180.0;
    const double dlon = (lon2 - lon1) * pi / 180.0;
    const double a = std::sin(dlat/2)*std::sin(dlat/2) + std::cos(lat1*pi/180.0)*std::cos(lat2*pi/180.0)*std::sin(dlon/2)*std::sin(dlon/2);
    return 2.0 * r * std::atan2(std::sqrt(a), std::sqrt(std::max(0.0, 1.0-a)));
}

long long now_epoch() { return static_cast<long long>(std::time(nullptr)); }

void ensure_parent_directory(const std::string& path) {
    const auto last = path.find_last_of('/');
    if (last == std::string::npos) return;
    const std::string parent = path.substr(0, last);
    if (parent.empty()) return;
    std::string current;
    for (std::size_t i = 0; i < parent.size(); ++i) {
        current.push_back(parent[i]);
        if (parent[i] == '/' && current.size() > 1) ::mkdir(current.c_str(), 0755);
    }
    ::mkdir(parent.c_str(), 0755);
}

void append_if_new(std::map<std::string, std::deque<Observation>>& history,
                   std::vector<NetworkObservation>& network_history,
                   json_object* root, long long retention_seconds) {
    const long long epoch = bs::json_integer(root, "snapshot_epoch", now_epoch());
    const std::string source = bs::json_string(root, "source", "unknown");
    const bool synthetic = source != "gbfs_live";
    auto* stations = bs::json_get(root, "stations");
    if (!stations || !json_object_is_type(stations, json_type_array)) return;
    NetworkObservation net;
    net.epoch = epoch;
    net.synthetic = synthetic;
    for (std::size_t i = 0; i < json_object_array_length(stations); ++i) {
        auto* raw = json_object_array_get_idx(stations, i);
        const std::string id = bs::json_string(raw, "station_id");
        if (id.empty()) continue;
        const int bikes = static_cast<int>(bs::json_integer(raw, "available_bikes"));
        const int docks = static_cast<int>(bs::json_integer(raw, "available_docks"));
        const std::string quality = bs::json_string(raw, "data_quality", synthetic ? "synthetic" : "unknown");
        const bool usable = synthetic || quality == "fresh" || quality == "aging";
        if (!usable || bikes < 0 || docks < 0) continue;
        const bool renting = bs::json_boolean(raw, "is_renting", true);
        const bool returning = bs::json_boolean(raw, "is_returning", true);
        auto& samples = history[id];
        if (samples.empty() || samples.back().epoch < epoch) samples.push_back({epoch, bikes, docks, renting, returning, quality});
        while (!samples.empty() && samples.front().epoch < epoch - retention_seconds) samples.pop_front();
        net.bikes += bikes;
        net.docks += docks;
        if (bs::json_boolean(raw, "is_installed", true)) ++net.stations;
    }
    if (network_history.empty() || network_history.back().epoch < epoch) network_history.push_back(net);
    while (!network_history.empty() && network_history.front().epoch < epoch - retention_seconds) network_history.erase(network_history.begin());
}

json_object* compact_snapshot(json_object* root) {
    auto* out = json_object_new_object();
    json_object_object_add(out, "snapshot_epoch", json_object_new_int64(bs::json_integer(root, "snapshot_epoch", now_epoch())));
    json_object_object_add(out, "source", json_object_new_string(bs::json_string(root, "source", "unknown").c_str()));
    auto* result = json_object_new_array();
    auto* stations = bs::json_get(root, "stations");
    if (stations && json_object_is_type(stations, json_type_array)) {
        for (std::size_t i = 0; i < json_object_array_length(stations); ++i) {
            auto* raw = json_object_array_get_idx(stations, i);
            auto* item = json_object_new_object();
            json_object_object_add(item, "station_id", json_object_new_string(bs::json_string(raw, "station_id").c_str()));
            json_object_object_add(item, "available_bikes", json_object_new_int(static_cast<int>(bs::json_integer(raw, "available_bikes"))));
            json_object_object_add(item, "available_docks", json_object_new_int(static_cast<int>(bs::json_integer(raw, "available_docks"))));
            json_object_object_add(item, "is_installed", json_object_new_boolean(bs::json_boolean(raw, "is_installed", true)));
            json_object_object_add(item, "is_renting", json_object_new_boolean(bs::json_boolean(raw, "is_renting", true)));
            json_object_object_add(item, "is_returning", json_object_new_boolean(bs::json_boolean(raw, "is_returning", true)));
            json_object_object_add(item, "data_quality", json_object_new_string(bs::json_string(raw, "data_quality", "unknown").c_str()));
            json_object_array_add(result, item);
        }
    }
    json_object_object_add(out, "stations", result);
    return out;
}

bool archive_snapshot(const std::string& path, json_object* root, long long max_bytes) {
    if (path.empty()) return false;
    ensure_parent_directory(path);
    struct stat st{};
    if (::stat(path.c_str(), &st) == 0 && st.st_size > max_bytes) {
        const std::string previous = path + ".1";
        std::remove(previous.c_str());
        if (std::rename(path.c_str(), previous.c_str()) != 0) return false;
    }
    auto* compact = compact_snapshot(root);
    std::ofstream output(path, std::ios::out | std::ios::app);
    if (!output) { json_object_put(compact); return false; }
    output << bs::json_to_string(compact) << '\n';
    const bool ok = static_cast<bool>(output);
    output.close();
    json_object_put(compact);
    return ok;
}

void load_archive_file(const std::string& path,
                       std::map<std::string, std::deque<Observation>>& history,
                       std::vector<NetworkObservation>& network_history,
                       long long cutoff_epoch) {
    std::ifstream input(path);
    if (!input) return;
    std::string line;
    while (std::getline(input, line)) {
        auto* root = bs::parse_json(line);
        if (!root) continue;
        const long long epoch = bs::json_integer(root, "snapshot_epoch", 0);
        if (epoch > 0 && epoch >= cutoff_epoch) append_if_new(history, network_history, root, now_epoch() - cutoff_epoch + 1);
        if (root) json_object_put(root);
    }
}

VelocityResult calculate_velocity(const std::deque<Observation>& samples, int window_minutes) {
    VelocityResult result;
    if (samples.size() < 2) return result;
    const auto& latest = samples.back();
    const long long target_epoch = latest.epoch - static_cast<long long>(window_minutes) * 60;
    auto baseline = samples.begin();
    bool found_before_target = false;
    for (auto it = samples.begin(); it != samples.end(); ++it) {
        if (it->epoch <= target_epoch) { baseline = it; found_before_target = true; }
        else break;
    }
    if (!found_before_target) baseline = samples.begin();
    const long long elapsed_seconds = latest.epoch - baseline->epoch;
    result.coverage_minutes = elapsed_seconds / 60.0;
    const double required_seconds = static_cast<double>(window_minutes) * 60.0 * 0.75;
    if (elapsed_seconds < required_seconds || elapsed_seconds <= 0) return result;
    result.bikes_per_min = static_cast<double>(latest.bikes - baseline->bikes) / (elapsed_seconds / 60.0);
    result.docks_per_min = static_cast<double>(latest.docks - baseline->docks) / (elapsed_seconds / 60.0);
    result.confidence = elapsed_seconds >= static_cast<long long>(window_minutes * 60 * 0.90) ? "high" : "medium";
    result.valid = true;
    return result;
}

DeadZoneResult calculate_dead_zones(const std::deque<Observation>& samples, long long now) {
    DeadZoneResult result;
    if (samples.empty()) return result;
    const long long cutoff = now - 24 * 3600;
    for (std::size_t i = 1; i < samples.size(); ++i) {
        const auto& previous = samples[i - 1];
        const auto& current = samples[i];
        const long long gap = current.epoch - previous.epoch;
        if (previous.epoch < cutoff || gap <= 0 || gap > 300) continue;
        if (previous.renting && current.renting && previous.bikes == 0 && current.bikes == 0) result.empty_bikes_minutes_24h += gap / 60.0;
        if (previous.returning && current.returning && previous.docks == 0 && current.docks == 0) result.full_docks_minutes_24h += gap / 60.0;
    }
    const auto& latest = samples.back();
    const long long age = std::max(0LL, now - latest.epoch);
    if (age <= 120 && latest.renting && latest.bikes == 0) {
        result.currently_empty_minutes = age / 60.0;
        result.empty_bikes_minutes_24h += age / 60.0;
    }
    if (age <= 120 && latest.returning && latest.docks == 0) {
        result.currently_full_minutes = age / 60.0;
        result.full_docks_minutes_24h += age / 60.0;
    }
    if (latest.renting && latest.bikes == 0) {
        for (std::size_t i = samples.size() - 1; i > 0; --i) {
            const auto gap = samples[i].epoch - samples[i - 1].epoch;
            if (!samples[i].renting || !samples[i - 1].renting || samples[i - 1].bikes != 0 || gap <= 0 || gap > 300) break;
            result.currently_empty_minutes += gap / 60.0;
        }
    }
    if (latest.returning && latest.docks == 0) {
        for (std::size_t i = samples.size() - 1; i > 0; --i) {
            const auto gap = samples[i].epoch - samples[i - 1].epoch;
            if (!samples[i].returning || !samples[i - 1].returning || samples[i - 1].docks != 0 || gap <= 0 || gap > 300) break;
            result.currently_full_minutes += gap / 60.0;
        }
    }
    return result;
}

void classify(StationCalc& s, double bike_velocity, double dock_velocity) {
    s.bike_velocity = bike_velocity;
    s.dock_velocity = dock_velocity;
    if (!s.synthetic && (s.data_quality == "stale" || s.data_quality == "invalid" || s.data_quality == "incomplete" || s.data_quality == "missing_status" || s.data_quality == "unknown")) {
        s.risk = "unknown";
        s.risk_type = "insufficient_data";
        s.risk_score = 0;
        s.minutes_to_empty = -1;
        s.minutes_to_full = -1;
        s.reason = "Station status is stale, incomplete or missing; reliable risk and countdown estimates are suppressed.";
        return;
    }
    s.minutes_to_empty = !s.renting ? -1 : ((bike_velocity < -0.0001 && s.bikes > 0) ? s.bikes / -bike_velocity : (s.bikes == 0 ? 0 : -1));
    s.minutes_to_full = !s.returning ? -1 : ((dock_velocity < -0.0001 && s.docks > 0) ? s.docks / -dock_velocity : (s.docks == 0 ? 0 : -1));
    const double bike_ratio = s.capacity > 0 ? static_cast<double>(s.bikes) / s.capacity : 0.0;
    const double dock_ratio = s.capacity > 0 ? static_cast<double>(s.docks) / s.capacity : 0.0;
    const int depletion_score = static_cast<int>(std::clamp((1.0 - bike_ratio) * 35.0 + (bike_velocity < 0 ? std::min(35.0, -bike_velocity * 70.0) : 0.0) + (s.minutes_to_empty >= 0 ? std::max(0.0, 30.0 - s.minutes_to_empty) : 0.0), 0.0, 100.0));
    const int saturation_score = static_cast<int>(std::clamp((1.0 - dock_ratio) * 35.0 + (dock_velocity < 0 ? std::min(35.0, -dock_velocity * 70.0) : 0.0) + (s.minutes_to_full >= 0 ? std::max(0.0, 30.0 - s.minutes_to_full) : 0.0), 0.0, 100.0));
    const bool depletion_critical = s.renting && (s.bikes == 0 || (bike_velocity < 0 && s.minutes_to_empty >= 0 && s.minutes_to_empty <= 20) || (bike_ratio <= 0.12 && bike_velocity < 0));
    const bool saturation_critical = s.returning && (s.docks == 0 || (dock_velocity < 0 && s.minutes_to_full >= 0 && s.minutes_to_full <= 20) || (dock_ratio <= 0.12 && dock_velocity < 0));
    const bool depletion_watch = s.renting && bike_velocity < 0 && (bike_ratio <= 0.30 || (s.minutes_to_empty >= 0 && s.minutes_to_empty <= 45));
    const bool saturation_watch = s.returning && dock_velocity < 0 && (dock_ratio <= 0.30 || (s.minutes_to_full >= 0 && s.minutes_to_full <= 45));
    if (!s.installed || (!s.renting && !s.returning)) {
        s.risk = "unavailable"; s.risk_type = "unavailable"; s.risk_score = 0; return;
    }
    if (depletion_critical || saturation_critical) {
        s.risk = "critical";
        if (depletion_critical && (!saturation_critical || depletion_score >= saturation_score)) { s.risk_type = "critical_depletion"; s.risk_score = depletion_score; }
        else { s.risk_type = "critical_saturation"; s.risk_score = saturation_score; }
    } else if (depletion_watch || saturation_watch) {
        s.risk = "watch";
        if (depletion_watch && (!saturation_watch || depletion_score >= saturation_score)) { s.risk_type = "watch_depletion"; s.risk_score = depletion_score; }
        else { s.risk_type = "watch_saturation"; s.risk_score = saturation_score; }
    } else { s.risk = "normal"; s.risk_type = "none"; s.risk_score = std::max(depletion_score, saturation_score); }
    if (s.risk_type.find("depletion") != std::string::npos) s.reason = s.bikes == 0 ? "No rentable bikes are currently reported." : "Available bike inventory is low and the observed or scenario rate is declining.";
    else if (s.risk_type.find("saturation") != std::string::npos) s.reason = s.docks == 0 ? "No returnable docks are currently reported." : "Available return capacity is low and the observed or scenario rate is declining.";
    else if (s.risk == "normal") s.reason = "No immediate depletion or saturation signal is detected.";
}

void apply_station_forecast(StationCalc& station, const bs::demand::Model& model,
                            const bs::demand::NetworkForecast& network_forecast,
                            double demand_multiplier = 1.0) {
    if (!model.loaded || !network_forecast.available ||
        (!station.renting && !station.returning) || station.data_quality == "stale" ||
        station.data_quality == "invalid" || station.data_quality == "incomplete" ||
        station.data_quality == "unknown" || station.data_quality == "missing_status") return;
    const auto station_it = model.station_profiles.find(station.id);
    if (station_it == model.station_profiles.end()) return;
    const auto profile_it = station_it->second.find(network_forecast.target_hour_of_week);
    if (profile_it == station_it->second.end()) return;
    const auto& profile = profile_it->second;
    const double multiplier = std::clamp(demand_multiplier, 1.0, 3.0);
    station.forecast_departures_60m = network_forecast.departures * profile.departure_share * multiplier;
    station.forecast_arrivals_60m = network_forecast.arrivals * profile.arrival_share * multiplier;
    station.forecast_net_change_60m = station.forecast_arrivals_60m - station.forecast_departures_60m;
    station.forecast_bikes_60m = station.bikes + station.forecast_net_change_60m;
    station.forecast_docks_60m = station.docks - station.forecast_net_change_60m;
    station.forecast_sigma = std::sqrt(
        std::pow(model.rmse_departures * profile.departure_share * multiplier, 2.0) +
        std::pow(model.rmse_arrivals * profile.arrival_share * multiplier, 2.0));
    station.forecast_risk_eligible = model.beats_baseline_departures && model.beats_baseline_arrivals;
    station.forecast_empty_probability = station.renting
        ? bs::demand::zero_probability(station.forecast_bikes_60m, station.forecast_sigma) : 0.0;
    station.forecast_full_probability = station.returning
        ? bs::demand::zero_probability(station.forecast_docks_60m, station.forecast_sigma) : 0.0;
    const int stock_for_confidence = station.renting && station.returning
        ? std::min(station.bikes, station.docks) : (station.renting ? station.bikes : station.docks);
    const double relevant_stock = std::max(1.0, static_cast<double>(stock_for_confidence));
    const double relative_error = station.forecast_sigma / relevant_stock;
    station.forecast_confidence = relative_error <= 0.25 ? "high" : relative_error <= 0.75 ? "medium" : "low";
    if (!station.forecast_risk_eligible) station.forecast_confidence = "exploratory-baseline-not-beaten";
    station.forecast_available = true;
}

void apply_forecast_risk(StationCalc& station) {
    if (!station.forecast_available || !station.forecast_risk_eligible || station.risk == "unknown" || station.risk == "unavailable") return;
    const bool empty_watch = station.renting && station.forecast_empty_probability >= 0.55;
    const bool empty_critical = station.renting && station.forecast_empty_probability >= 0.80;
    const bool full_watch = station.returning && station.forecast_full_probability >= 0.55;
    const bool full_critical = station.returning && station.forecast_full_probability >= 0.80;
    int forecast_severity = 0;
    std::string forecast_type;
    double probability = 0.0;
    if (empty_watch || empty_critical) {
        forecast_severity = empty_critical ? 2 : 1;
        forecast_type = empty_critical ? "critical_depletion" : "watch_depletion";
        probability = station.forecast_empty_probability;
    }
    if (full_watch || full_critical) {
        const int severity = full_critical ? 2 : 1;
        if (severity > forecast_severity || (severity == forecast_severity && station.forecast_full_probability > probability)) {
            forecast_severity = severity;
            forecast_type = full_critical ? "critical_saturation" : "watch_saturation";
            probability = station.forecast_full_probability;
        }
    }
    const int current_severity = station.risk == "critical" ? 2 : station.risk == "watch" ? 1 : 0;
    if (forecast_severity > current_severity ||
        (forecast_severity == current_severity && forecast_severity > 0 && probability * 100.0 > station.risk_score)) {
        station.risk = forecast_severity == 2 ? "critical" : "watch";
        station.risk_type = forecast_type;
        station.risk_score = std::max(station.risk_score, static_cast<int>(std::round(probability * 100.0)));
        station.reason = forecast_type.find("depletion") != std::string::npos
            ? "Demand model forecasts a high probability of zero rentable bikes within the next hour."
            : "Demand model forecasts a high probability of zero returnable docks within the next hour.";
        station.confidence = "model-" + station.forecast_confidence;
    }
}

std::string category_risk(const StationCalc& source, bool bike_availability) {
    if (source.forecast_available) {
        const double probability = bike_availability ? source.forecast_empty_probability : source.forecast_full_probability;
        if (probability >= 0.80) return bike_availability ? "critical_depletion" : "critical_saturation";
        if (probability >= 0.55) return bike_availability ? "watch_depletion" : "watch_saturation";
    }
    StationCalc candidate = source;
    const int reference_capacity = std::max(1, candidate.capacity);
    if (bike_availability) {
        candidate.docks = reference_capacity;
        candidate.returning = true;
        classify(candidate, source.bike_velocity, 0.0);
    } else {
        candidate.bikes = reference_capacity;
        candidate.renting = true;
        classify(candidate, 0.0, source.dock_velocity);
    }
    return candidate.risk_type;
}

json_object* make_station_json(const StationCalc& s) {
    auto* o = json_object_new_object();
    json_object_object_add(o, "station_id", json_object_new_string(s.id.c_str()));
    json_object_object_add(o, "name", json_object_new_string(s.name.c_str()));
    json_object_object_add(o, "region", json_object_new_string(s.region.c_str()));
    json_object_object_add(o, "latitude", json_object_new_double(s.lat));
    json_object_object_add(o, "longitude", json_object_new_double(s.lon));
    json_object_object_add(o, "capacity", json_object_new_int(s.capacity));
    json_object_object_add(o, "available_bikes", json_object_new_int(s.bikes));
    json_object_object_add(o, "available_docks", json_object_new_int(s.docks));
    json_object_object_add(o, "disabled_bikes", json_object_new_int(s.disabled_bikes));
    json_object_object_add(o, "disabled_docks", json_object_new_int(s.disabled_docks));
    json_object_object_add(o, "available_mechanical_bikes", json_object_new_int(s.mechanical_bikes));
    json_object_object_add(o, "available_ebikes", json_object_new_int(s.ebikes));
    json_object_object_add(o, "available_unclassified_bikes", json_object_new_int(s.unclassified_bikes));
    json_object_object_add(o, "effective_bikes", json_object_new_int(s.effective_bikes));
    json_object_object_add(o, "effective_docks", json_object_new_int(s.effective_docks));
    json_object_object_add(o, "data_quality", json_object_new_string(s.data_quality.c_str()));
    json_object_object_add(o, "bike_velocity_per_min", json_object_new_double(s.bike_velocity));
    json_object_object_add(o, "dock_velocity_per_min", json_object_new_double(s.dock_velocity));
    json_object_object_add(o, "bike_velocity_15m_per_min", json_object_new_double(s.bike_velocity_15m));
    json_object_object_add(o, "dock_velocity_15m_per_min", json_object_new_double(s.dock_velocity_15m));
    json_object_object_add(o, "bike_velocity_30m_per_min", json_object_new_double(s.bike_velocity_30m));
    json_object_object_add(o, "dock_velocity_30m_per_min", json_object_new_double(s.dock_velocity_30m));
    json_object_object_add(o, "observed_bike_velocity_per_min", json_object_new_double(s.observed_bike_velocity));
    json_object_object_add(o, "observed_dock_velocity_per_min", json_object_new_double(s.observed_dock_velocity));
    json_object_object_add(o, "scenario_adjusted", json_object_new_boolean(s.scenario_adjusted));
    json_object_object_add(o, "minutes_to_empty", s.minutes_to_empty < 0 ? json_object_new_null() : json_object_new_double(s.minutes_to_empty));
    json_object_object_add(o, "minutes_to_full", s.minutes_to_full < 0 ? json_object_new_null() : json_object_new_double(s.minutes_to_full));
    json_object_object_add(o, "minutes_at_zero_bikes_24h", json_object_new_double(s.empty_bikes_minutes_24h));
    json_object_object_add(o, "minutes_at_zero_docks_24h", json_object_new_double(s.full_docks_minutes_24h));
    json_object_object_add(o, "currently_empty_minutes", json_object_new_double(s.currently_empty_minutes));
    json_object_object_add(o, "currently_full_minutes", json_object_new_double(s.currently_full_minutes));
    json_object_object_add(o, "history_coverage_minutes", json_object_new_double(s.history_coverage_minutes));
    json_object_object_add(o, "history_observations", json_object_new_int(s.history_observations));
    json_object_object_add(o, "risk", json_object_new_string(s.risk.c_str()));
    json_object_object_add(o, "risk_type", json_object_new_string(s.risk_type.c_str()));
    json_object_object_add(o, "risk_score", json_object_new_int(s.risk_score));
    json_object_object_add(o, "reason", json_object_new_string(s.reason.c_str()));
    json_object_object_add(o, "confidence", json_object_new_string(s.confidence.c_str()));
    json_object_object_add(o, "forecast_available", json_object_new_boolean(s.forecast_available));
    json_object_object_add(o, "forecast_source", json_object_new_string(s.forecast_available ? (s.synthetic ? "synthetic_model_validation" : "trained_historical_model") : "not_available"));
    json_object_object_add(o, "forecast_confidence", json_object_new_string(s.forecast_confidence.c_str()));
    json_object_object_add(o, "forecast_risk_eligible", json_object_new_boolean(s.forecast_risk_eligible));
    json_object_object_add(o, "forecast_departures_60m", s.forecast_available ? json_object_new_double(s.forecast_departures_60m) : json_object_new_null());
    json_object_object_add(o, "forecast_arrivals_60m", s.forecast_available ? json_object_new_double(s.forecast_arrivals_60m) : json_object_new_null());
    json_object_object_add(o, "forecast_net_change_60m", s.forecast_available ? json_object_new_double(s.forecast_net_change_60m) : json_object_new_null());
    json_object_object_add(o, "forecast_bikes_60m", s.forecast_available ? json_object_new_double(s.forecast_bikes_60m) : json_object_new_null());
    json_object_object_add(o, "forecast_docks_60m", s.forecast_available ? json_object_new_double(s.forecast_docks_60m) : json_object_new_null());
    json_object_object_add(o, "forecast_empty_probability", s.forecast_available ? json_object_new_double(s.forecast_empty_probability) : json_object_new_null());
    json_object_object_add(o, "forecast_full_probability", s.forecast_available ? json_object_new_double(s.forecast_full_probability) : json_object_new_null());
    json_object_object_add(o, "synthetic", json_object_new_boolean(s.synthetic));
    json_object_object_add(o, "is_installed", json_object_new_boolean(s.installed));
    json_object_object_add(o, "is_renting", json_object_new_boolean(s.renting));
    json_object_object_add(o, "is_returning", json_object_new_boolean(s.returning));
    return o;
}

json_object* make_trend(const std::vector<NetworkObservation>& history, int range_minutes, int max_points) {
    auto* result = json_object_new_array();
    if (history.empty()) return result;
    const long long cutoff = history.back().epoch - static_cast<long long>(range_minutes) * 60;
    std::vector<const NetworkObservation*> selected;
    for (const auto& point : history) if (point.epoch >= cutoff) selected.push_back(&point);
    if (selected.size() > static_cast<std::size_t>(max_points)) {
        const double step = static_cast<double>(selected.size() - 1) / static_cast<double>(max_points - 1);
        std::vector<const NetworkObservation*> reduced;
        reduced.reserve(max_points);
        for (int i = 0; i < max_points; ++i) reduced.push_back(selected[static_cast<std::size_t>(std::round(i * step))]);
        selected.swap(reduced);
    }
    for (const auto* point : selected) {
        auto* item = json_object_new_object();
        json_object_object_add(item, "timestamp", json_object_new_int64(point->epoch));
        json_object_object_add(item, "available_bikes", json_object_new_int(point->bikes));
        json_object_object_add(item, "available_docks", json_object_new_int(point->docks));
        json_object_object_add(item, "active_stations", json_object_new_int(point->stations));
        json_object_object_add(item, "synthetic", json_object_new_boolean(point->synthetic));
        json_object_array_add(result, item);
    }
    return result;
}
}

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal); std::signal(SIGTERM, on_signal);
    int interval_ms = 1000;
    for (int i = 1; i < argc; ++i) if (std::string(argv[i]) == "--interval-ms" && i + 1 < argc) interval_ms = std::max(250, std::atoi(argv[++i]));
    const std::string archive_path = std::getenv("BS_SNAPSHOT_ARCHIVE") ? std::getenv("BS_SNAPSHOT_ARCHIVE") : "data/snapshots/station_snapshots.jsonl";
    const long long retention_hours = std::clamp(std::getenv("BS_HISTORY_RETENTION_HOURS") ? std::atoll(std::getenv("BS_HISTORY_RETENTION_HOURS")) : 24LL, 1LL, 72LL);
    const long long retention_seconds = retention_hours * 3600LL;
    const long long max_archive_bytes = std::clamp(std::getenv("BS_HISTORY_MAX_MB") ? std::atoll(std::getenv("BS_HISTORY_MAX_MB")) : 128LL, 8LL, 1024LL) * 1024LL * 1024LL;
    const std::string model_path = std::getenv("BS_DEMAND_MODEL") ? std::getenv("BS_DEMAND_MODEL") : "data/models/demand_model.json";
    const bs::demand::Model demand_model = bs::demand::load_model(model_path);
    const std::string timezone = std::getenv("BS_TIMEZONE") ? std::getenv("BS_TIMEZONE") : demand_model.timezone;
    ::setenv("TZ", timezone.c_str(), 1);
    ::tzset();
    const bool allow_synthetic_model = std::getenv("BS_ALLOW_SYNTHETIC_MODEL") && std::string(std::getenv("BS_ALLOW_SYNTHETIC_MODEL")) == "1";
    bs::SharedJson network("/bike_station_network"), analytics("/bike_station_analytics"), simulator("/bike_station_simulator");
    if (!network.valid() || !analytics.valid() || !simulator.valid()) { std::cerr << "Unable to open shared memory\n"; return 2; }
    std::map<std::string, std::deque<Observation>> history;
    std::vector<NetworkObservation> network_history;
    const long long now = now_epoch();
    load_archive_file(archive_path + ".1", history, network_history, now - retention_seconds);
    load_archive_file(archive_path, history, network_history, now - retention_seconds);
    std::string last_snapshot;
    long long last_archived_epoch = network_history.empty() ? 0 : network_history.back().epoch;
    std::string persistence_status = network_history.empty() ? "collecting" : "restored";
    std::cout << "[surge_opt_engine] Started. History retention=" << retention_hours << "h; archive=" << archive_path << ".\n";

    while (!g_stop.load()) {
        const auto network_text = network.read();
        auto* root = bs::parse_json(network_text);
        auto* sim_root = bs::parse_json(simulator.read());
        if (root) {
            const std::string source = bs::json_string(root, "source", "unknown");
            const bool synthetic = source != "gbfs_live";
            const std::string updated_at = bs::json_string(root, "updated_at");
            if (network_text != last_snapshot) {
                append_if_new(history, network_history, root, retention_seconds);
                const long long snapshot_epoch = bs::json_integer(root, "snapshot_epoch", now_epoch());
                if (snapshot_epoch > last_archived_epoch) {
                    if (archive_snapshot(archive_path, root, max_archive_bytes)) {
                        last_archived_epoch = snapshot_epoch;
                        persistence_status = "enabled";
                    } else persistence_status = "write_error";
                }
                last_snapshot = network_text;
            }

            const auto network_forecast = bs::demand::forecast_next_hour(demand_model, now_epoch());
            auto* station_array = bs::json_get(root, "stations");
            std::vector<StationCalc> calculated;
            std::map<std::string, StationCalc> by_id;
            int total_bikes = 0, total_docks = 0, total_capacity = 0, installed = 0, stale = 0, incomplete = 0;
            int currently_empty = 0, currently_full = 0;
            double dead_zone_empty_minutes = 0.0, dead_zone_full_minutes = 0.0;
            if (station_array && json_object_is_type(station_array, json_type_array)) {
                for (std::size_t i = 0; i < json_object_array_length(station_array); ++i) {
                    auto* raw = json_object_array_get_idx(station_array, i);
                    StationCalc s;
                    s.id = bs::json_string(raw, "station_id"); s.name = bs::json_string(raw, "name", "Unnamed station");
                    s.region = bs::json_string(raw, "region"); s.lat = bs::json_number(raw, "latitude"); s.lon = bs::json_number(raw, "longitude");
                    s.capacity = static_cast<int>(bs::json_integer(raw, "capacity"));
                    s.bikes = static_cast<int>(bs::json_integer(raw, "available_bikes")); s.docks = static_cast<int>(bs::json_integer(raw, "available_docks"));
                    s.disabled_bikes = static_cast<int>(bs::json_integer(raw, "disabled_bikes")); s.disabled_docks = static_cast<int>(bs::json_integer(raw, "disabled_docks"));
                    s.mechanical_bikes = static_cast<int>(bs::json_integer(raw, "available_mechanical_bikes"));
                    s.ebikes = static_cast<int>(bs::json_integer(raw, "available_ebikes"));
                    s.unclassified_bikes = static_cast<int>(bs::json_integer(raw, "available_unclassified_bikes"));
                    s.effective_bikes = s.bikes; s.effective_docks = s.docks; s.synthetic = synthetic;
                    s.data_quality = bs::json_string(raw, "data_quality", synthetic ? "synthetic" : "unknown");
                    s.installed = bs::json_boolean(raw, "is_installed", true);
                    s.renting = bs::json_boolean(raw, "is_renting", true);
                    s.returning = bs::json_boolean(raw, "is_returning", true);
                    auto history_it = history.find(s.id);
                    if (history_it != history.end() && !history_it->second.empty()) {
                        const auto& observations = history_it->second;
                        s.history_observations = static_cast<int>(observations.size());
                        s.history_coverage_minutes = (observations.back().epoch - observations.front().epoch) / 60.0;
                        auto velocity15 = calculate_velocity(observations, 15);
                        auto velocity30 = calculate_velocity(observations, 30);
                        if (synthetic) {
                            s.bike_velocity_15m = bs::json_number(raw, "demo_bike_velocity_per_min", 0.0);
                            s.dock_velocity_15m = bs::json_number(raw, "demo_dock_velocity_per_min", 0.0);
                            s.bike_velocity_30m = s.bike_velocity_15m;
                            s.dock_velocity_30m = s.dock_velocity_15m;
                            s.confidence = "illustrative";
                        } else {
                            if (velocity15.valid) { s.bike_velocity_15m = velocity15.bikes_per_min; s.dock_velocity_15m = velocity15.docks_per_min; }
                            if (velocity30.valid) { s.bike_velocity_30m = velocity30.bikes_per_min; s.dock_velocity_30m = velocity30.docks_per_min; }
                            s.confidence = velocity15.valid ? velocity15.confidence : "insufficient";
                        }
                        const auto dead = calculate_dead_zones(observations, now_epoch());
                        s.empty_bikes_minutes_24h = dead.empty_bikes_minutes_24h;
                        s.full_docks_minutes_24h = dead.full_docks_minutes_24h;
                        s.currently_empty_minutes = dead.currently_empty_minutes;
                        s.currently_full_minutes = dead.currently_full_minutes;
                    } else if (synthetic) {
                        s.bike_velocity_15m = bs::json_number(raw, "demo_bike_velocity_per_min", 0.0);
                        s.dock_velocity_15m = bs::json_number(raw, "demo_dock_velocity_per_min", 0.0);
                        s.bike_velocity_30m = s.bike_velocity_15m;
                        s.dock_velocity_30m = s.dock_velocity_15m;
                        s.confidence = "illustrative";
                    }
                    s.bike_velocity = s.bike_velocity_15m;
                    s.dock_velocity = s.dock_velocity_15m;
                    s.observed_bike_velocity = s.bike_velocity_15m;
                    s.observed_dock_velocity = s.dock_velocity_15m;
                    classify(s, s.bike_velocity_15m, s.dock_velocity_15m);
                    if (!synthetic || allow_synthetic_model) {
                        apply_station_forecast(s, demand_model, network_forecast, 1.0);
                        apply_forecast_risk(s);
                    }
                    const bool unusable_quality = s.data_quality == "stale" || s.data_quality == "aging" || s.data_quality == "invalid" || s.data_quality == "incomplete" || s.data_quality == "missing_status" || s.data_quality == "unknown";
                    if (!synthetic && s.installed && unusable_quality) ++stale;
                    if (!synthetic && s.installed && s.data_quality == "incomplete") ++incomplete;
                    if (s.risk != "unknown" && s.installed) {
                        total_bikes += s.bikes; total_docks += s.docks;
                        if (s.capacity > 0) total_capacity += s.capacity;
                    }
                    if (s.installed) ++installed;
                    const bool current_status_usable = synthetic || (s.data_quality == "fresh" || s.data_quality == "aging");
                    if (s.installed && current_status_usable && s.renting && (s.currently_empty_minutes > 0 || s.bikes == 0)) ++currently_empty;
                    if (s.installed && current_status_usable && s.returning && (s.currently_full_minutes > 0 || s.docks == 0)) ++currently_full;
                    dead_zone_empty_minutes += s.empty_bikes_minutes_24h;
                    dead_zone_full_minutes += s.full_docks_minutes_24h;
                    calculated.push_back(s); by_id[s.id] = s;
                }
            }

            // Apply virtual hardware impact as a separate overlay. Never mutate observed GBFS values.
            const bool scenario_active = bs::json_boolean(sim_root, "scenario_active", false);
            const std::string target_station = bs::json_string(sim_root, "target_station_id");
            const int blocked_bikes = static_cast<int>(bs::json_integer(sim_root, "blocked_bikes", 0));
            const int blocked_docks = static_cast<int>(bs::json_integer(sim_root, "blocked_docks", 0));
            int pre_fault_bikes = 0, post_fault_bikes = 0, pre_fault_docks = 0, post_fault_docks = 0;
            const double demand_multiplier = std::clamp(bs::json_number(sim_root, "demand_multiplier", 1.0), 1.0, 3.0);
            double effective_bike_velocity = 0.0, effective_dock_velocity = 0.0;
            std::string pre_fault_risk = "not_applicable", post_fault_risk = "not_applicable";
            std::string bike_risk_before = "not_applicable", bike_risk_after = "not_applicable";
            std::string dock_risk_before = "not_applicable", dock_risk_after = "not_applicable";
            bool integrated_forecast_available = false;
            double forecast_bikes_before = 0.0, forecast_bikes_after = 0.0;
            double forecast_docks_before = 0.0, forecast_docks_after = 0.0;
            double forecast_empty_probability_before = 0.0, forecast_empty_probability_after = 0.0;
            double forecast_full_probability_before = 0.0, forecast_full_probability_after = 0.0;
            if (scenario_active && by_id.count(target_station)) {
                auto& target = by_id[target_station];
                pre_fault_bikes = target.bikes; pre_fault_docks = target.docks;
                post_fault_bikes = std::max(0, target.bikes - blocked_bikes);
                post_fault_docks = std::max(0, target.docks - blocked_docks);
                pre_fault_risk = target.risk_type;
                bike_risk_before = category_risk(target, true);
                dock_risk_before = category_risk(target, false);
                integrated_forecast_available = target.forecast_available;
                forecast_bikes_before = target.forecast_bikes_60m;
                forecast_docks_before = target.forecast_docks_60m;
                forecast_empty_probability_before = target.forecast_empty_probability;
                forecast_full_probability_before = target.forecast_full_probability;
                auto it = std::find_if(calculated.begin(), calculated.end(), [&](const StationCalc& x) { return x.id == target_station; });
                if (it != calculated.end()) {
                    StationCalc adjusted = *it;
                    adjusted.bikes = post_fault_bikes; adjusted.docks = post_fault_docks;
                    adjusted.effective_bikes = post_fault_bikes; adjusted.effective_docks = post_fault_docks;
                    adjusted.bike_velocity *= demand_multiplier; adjusted.dock_velocity *= demand_multiplier;
                    adjusted.confidence = "scenario-modelled"; adjusted.scenario_adjusted = true;
                    classify(adjusted, adjusted.bike_velocity, adjusted.dock_velocity);
                    if (!synthetic || allow_synthetic_model) {
                        apply_station_forecast(adjusted, demand_model, network_forecast, demand_multiplier);
                        apply_forecast_risk(adjusted);
                    }
                    post_fault_risk = adjusted.risk_type;
                    bike_risk_after = category_risk(adjusted, true);
                    dock_risk_after = category_risk(adjusted, false);
                    integrated_forecast_available = integrated_forecast_available || adjusted.forecast_available;
                    forecast_bikes_after = adjusted.forecast_bikes_60m;
                    forecast_docks_after = adjusted.forecast_docks_60m;
                    forecast_empty_probability_after = adjusted.forecast_empty_probability;
                    forecast_full_probability_after = adjusted.forecast_full_probability;
                    effective_bike_velocity = adjusted.bike_velocity; effective_dock_velocity = adjusted.dock_velocity;
                    it->effective_bikes = post_fault_bikes; it->effective_docks = post_fault_docks;
                    it->bike_velocity = adjusted.bike_velocity; it->dock_velocity = adjusted.dock_velocity;
                    it->risk = adjusted.risk; it->risk_type = adjusted.risk_type; it->risk_score = adjusted.risk_score;
                    it->minutes_to_empty = adjusted.minutes_to_empty; it->minutes_to_full = adjusted.minutes_to_full;
                    it->confidence = adjusted.confidence; it->scenario_adjusted = true;
                    it->forecast_available = adjusted.forecast_available;
                    it->forecast_risk_eligible = adjusted.forecast_risk_eligible;
                    it->forecast_departures_60m = adjusted.forecast_departures_60m;
                    it->forecast_arrivals_60m = adjusted.forecast_arrivals_60m;
                    it->forecast_net_change_60m = adjusted.forecast_net_change_60m;
                    it->forecast_bikes_60m = adjusted.forecast_bikes_60m;
                    it->forecast_docks_60m = adjusted.forecast_docks_60m;
                    it->forecast_empty_probability = adjusted.forecast_empty_probability;
                    it->forecast_full_probability = adjusted.forecast_full_probability;
                    it->forecast_sigma = adjusted.forecast_sigma;
                    it->forecast_confidence = adjusted.forecast_confidence;
                    it->reason = "Scenario overlay (" + std::to_string(demand_multiplier) + "x demand): " + adjusted.reason;
                }
            }

            const int vehicle_capacity = std::clamp(
                std::getenv("BS_REBALANCE_VEHICLE_CAPACITY") ? std::atoi(std::getenv("BS_REBALANCE_VEHICLE_CAPACITY")) : 8, 1, 40);
            json_object* recs = json_object_new_array();
            auto add_recommendation = [&](const StationCalc& donor, const StationCalc& recipient,
                                          int quantity, const std::string& type, const std::string& reason) {
                if (quantity <= 0) return;
                auto* rec = json_object_new_object();
                json_object_object_add(rec, "recommendation_id", json_object_new_string((type + ":" + donor.id + ":" + recipient.id).c_str()));
                json_object_object_add(rec, "recommendation_type", json_object_new_string(type.c_str()));
                json_object_object_add(rec, "action", json_object_new_string(type == "saturation_overflow" ? "Relocate bikes to free return capacity" : "Replenish a station approaching bike depletion"));
                json_object_object_add(rec, "donor_station_id", json_object_new_string(donor.id.c_str()));
                json_object_object_add(rec, "donor_station_name", json_object_new_string(donor.name.c_str()));
                json_object_object_add(rec, "recipient_station_id", json_object_new_string(recipient.id.c_str()));
                json_object_object_add(rec, "recipient_station_name", json_object_new_string(recipient.name.c_str()));
                json_object_object_add(rec, "bikes_to_move", json_object_new_int(quantity));
                json_object_object_add(rec, "vehicle_capacity", json_object_new_int(vehicle_capacity));
                json_object_object_add(rec, "straight_line_distance_km", json_object_new_double(haversine_km(donor.lat, donor.lon, recipient.lat, recipient.lon)));
                const std::string& urgency = type == "saturation_overflow" ? donor.risk : recipient.risk;
                json_object_object_add(rec, "urgency", json_object_new_string(urgency.c_str()));
                json_object_object_add(rec, "source_risk", json_object_new_string(donor.risk_type.c_str()));
                json_object_object_add(rec, "reason", json_object_new_string(reason.c_str()));
                json_object_object_add(rec, "synthetic", json_object_new_boolean(synthetic));
                json_object_array_add(recs, rec);
            };
            // Rental replenishment: pair a low-bike recipient with a donor that can retain a reserve.
            for (const auto& recipient : calculated) {
                if (!recipient.renting || (recipient.risk_type != "critical_depletion" && recipient.risk_type != "watch_depletion")) continue;
                const StationCalc* best = nullptr; double best_score = 1e9; int best_transfer = 0;
                for (const auto& donor : calculated) {
                    if (donor.id == recipient.id || donor.risk == "unknown" || !donor.installed || !donor.renting ||
                        donor.effective_bikes < 7 || donor.risk == "critical" || donor.capacity <= 0 ||
                        (donor.lat == 0.0 && donor.lon == 0.0) || (recipient.lat == 0.0 && recipient.lon == 0.0)) continue;
                    const int reserve = std::max(4, static_cast<int>(std::ceil(donor.capacity * 0.25)));
                    const int surplus = std::max(0, donor.effective_bikes - reserve);
                    const double projected_bikes = recipient.forecast_available && recipient.forecast_risk_eligible
                        ? recipient.forecast_bikes_60m : recipient.effective_bikes;
                    const int need = std::max(1, static_cast<int>(std::ceil(8.0 - projected_bikes)));
                    const int qty = std::min({surplus, need, vehicle_capacity});
                    if (qty <= 0) continue;
                    const double distance = haversine_km(recipient.lat, recipient.lon, donor.lat, donor.lon);
                    const double score = distance + (donor.risk == "watch" ? 2.0 : 0.0);
                    if (score < best_score) { best = &donor; best_score = score; best_transfer = qty; }
                }
                if (best) add_recommendation(*best, recipient, best_transfer, "depletion_replenishment",
                    "Donor surplus is above its reserve and the recipient is forecast to approach a low-bike condition; ranking uses straight-line proximity.");
            }
            // Return overflow: move bikes away from a near-full station to a nearby station with spare docks.
            for (const auto& source_station : calculated) {
                if (!source_station.returning || (source_station.risk_type != "critical_saturation" && source_station.risk_type != "watch_saturation") ||
                    source_station.capacity <= 0 || source_station.effective_bikes <= 0) continue;
                const int source_reserve = std::max(4, static_cast<int>(std::ceil(source_station.capacity * 0.25)));
                const int movable_bikes = std::max(0, source_station.effective_bikes - source_reserve);
                if (movable_bikes <= 0) continue;
                const StationCalc* best = nullptr; double best_score = 1e9; int best_transfer = 0;
                for (const auto& recipient : calculated) {
                    if (recipient.id == source_station.id || !recipient.installed || !recipient.returning ||
                        recipient.risk == "critical" || recipient.risk == "unknown" || recipient.capacity <= 0 ||
                        (recipient.lat == 0.0 && recipient.lon == 0.0) || (source_station.lat == 0.0 && source_station.lon == 0.0)) continue;
                    const int dock_reserve = std::max(2, static_cast<int>(std::ceil(recipient.capacity * 0.20)));
                    const int spare_docks = std::max(0, recipient.effective_docks - dock_reserve);
                    const int qty = std::min({movable_bikes, spare_docks, vehicle_capacity});
                    if (qty <= 0) continue;
                    const double distance = haversine_km(source_station.lat, source_station.lon, recipient.lat, recipient.lon);
                    const double score = distance + (recipient.risk == "watch" ? 2.0 : 0.0);
                    if (score < best_score) { best = &recipient; best_score = score; best_transfer = qty; }
                }
                if (best) add_recommendation(source_station, *best, best_transfer, "saturation_overflow",
                    "The source station has limited return capacity and movable bikes above its reserve; the recipient has spare return docks.");
            }

            json_object* out = json_object_new_object();
            json_object_object_add(out, "source", json_object_new_string(source.c_str()));
            json_object_object_add(out, "synthetic", json_object_new_boolean(synthetic));
            json_object_object_add(out, "generated_at", json_object_new_string(bs::now_utc().c_str()));
            json_object_object_add(out, "network_updated_at", json_object_new_string(updated_at.c_str()));
            json_object_object_add(out, "window_minutes", json_object_new_int(15));
            json_object_object_add(out, "secondary_window_minutes", json_object_new_int(30));
            json_object_object_add(out, "model_name", json_object_new_string(synthetic ? "Synthetic demonstration profile" : (demand_model.loaded ? demand_model.name.c_str() : "Observed rolling-rate baseline")));
            json_object_object_add(out, "optimization_vehicle_capacity", json_object_new_int(vehicle_capacity));
            json_object* forecast_model_json = json_object_new_object();
            json_object_object_add(forecast_model_json, "status", json_object_new_string(demand_model.status.c_str()));
            json_object_object_add(forecast_model_json, "loaded", json_object_new_boolean(demand_model.loaded));
            json_object_object_add(forecast_model_json, "model_name", json_object_new_string(demand_model.name.c_str()));
            json_object_object_add(forecast_model_json, "timezone", json_object_new_string(timezone.c_str()));
            json_object_object_add(forecast_model_json, "generated_at_utc", json_object_new_string(demand_model.generated_at.c_str()));
            json_object_object_add(forecast_model_json, "training_start_local", json_object_new_string(demand_model.training_start.c_str()));
            json_object_object_add(forecast_model_json, "training_end_local", json_object_new_string(demand_model.training_end.c_str()));
            json_object_object_add(forecast_model_json, "station_profile_training_start_local", json_object_new_string(demand_model.station_profile_training_start.c_str()));
            json_object_object_add(forecast_model_json, "station_profile_training_end_local", json_object_new_string(demand_model.station_profile_training_end.c_str()));
            json_object_object_add(forecast_model_json, "test_start_local", json_object_new_string(demand_model.test_start.c_str()));
            json_object_object_add(forecast_model_json, "test_end_local", json_object_new_string(demand_model.test_end.c_str()));
            json_object_object_add(forecast_model_json, "train_rows", json_object_new_int(demand_model.train_rows));
            json_object_object_add(forecast_model_json, "test_rows", json_object_new_int(demand_model.test_rows));
            json_object_object_add(forecast_model_json, "mae_departures", demand_model.loaded ? json_object_new_double(demand_model.mae_departures) : json_object_new_null());
            json_object_object_add(forecast_model_json, "mae_arrivals", demand_model.loaded ? json_object_new_double(demand_model.mae_arrivals) : json_object_new_null());
            json_object_object_add(forecast_model_json, "baseline_mae_departures", demand_model.loaded ? json_object_new_double(demand_model.baseline_mae_departures) : json_object_new_null());
            json_object_object_add(forecast_model_json, "baseline_mae_arrivals", demand_model.loaded ? json_object_new_double(demand_model.baseline_mae_arrivals) : json_object_new_null());
            json_object_object_add(forecast_model_json, "beats_baseline_departures", json_object_new_boolean(demand_model.beats_baseline_departures));
            json_object_object_add(forecast_model_json, "beats_baseline_arrivals", json_object_new_boolean(demand_model.beats_baseline_arrivals));
            json_object_object_add(forecast_model_json, "station_profiles_training_only", json_object_new_boolean(demand_model.station_profiles_training_only));
            json_object_object_add(forecast_model_json, "rmse_departures", demand_model.loaded ? json_object_new_double(demand_model.rmse_departures) : json_object_new_null());
            json_object_object_add(forecast_model_json, "rmse_arrivals", demand_model.loaded ? json_object_new_double(demand_model.rmse_arrivals) : json_object_new_null());
            json_object_object_add(forecast_model_json, "station_profile_count", json_object_new_int(static_cast<int>(demand_model.station_profiles.size())));
            json_object_object_add(forecast_model_json, "next_hour_available", json_object_new_boolean(network_forecast.available));
            json_object_object_add(forecast_model_json, "next_hour_local", json_object_new_int64(network_forecast.target_hour_epoch));
            json_object_object_add(forecast_model_json, "network_departures_60m", network_forecast.available ? json_object_new_double(network_forecast.departures) : json_object_new_null());
            json_object_object_add(forecast_model_json, "network_arrivals_60m", network_forecast.available ? json_object_new_double(network_forecast.arrivals) : json_object_new_null());
            json_object_object_add(forecast_model_json, "error", json_object_new_string(demand_model.error.c_str()));
            json_object_object_add(out, "forecast_model", forecast_model_json);
            json_object_object_add(out, "active_stations", json_object_new_int(installed));
            json_object_object_add(out, "available_bikes", json_object_new_int(total_bikes));
            json_object_object_add(out, "available_docks", json_object_new_int(total_docks));
            json_object_object_add(out, "capacity", json_object_new_int(total_capacity));
            json_object_object_add(out, "utilization_percent", total_capacity > 0 ? json_object_new_double(100.0 * total_bikes / total_capacity) : json_object_new_null());
            json_object_object_add(out, "availability_coverage_percent", installed > 0 ? json_object_new_double(100.0 * static_cast<double>(installed - stale) / installed) : json_object_new_null());
            json_object_object_add(out, "critical_count", json_object_new_int(0));
            json_object_object_add(out, "watch_count", json_object_new_int(0));
            json_object_object_add(out, "stale_count", json_object_new_int(stale));
            json_object_object_add(out, "incomplete_count", json_object_new_int(incomplete));
            json_object_object_add(out, "currently_empty_station_count", json_object_new_int(currently_empty));
            json_object_object_add(out, "currently_full_station_count", json_object_new_int(currently_full));
            json_object_object_add(out, "empty_station_minutes_24h", json_object_new_double(dead_zone_empty_minutes));
            json_object_object_add(out, "full_station_minutes_24h", json_object_new_double(dead_zone_full_minutes));
            json_object_object_add(out, "history_retention_hours", json_object_new_int(static_cast<int>(retention_hours)));
            json_object_object_add(out, "history_network_samples", json_object_new_int(static_cast<int>(network_history.size())));
            json_object_object_add(out, "history_coverage_minutes", json_object_new_double(network_history.empty() ? 0.0 : (network_history.back().epoch - network_history.front().epoch) / 60.0));
            json_object_object_add(out, "history_persistence", json_object_new_string(persistence_status.c_str()));

            json_object* trends = json_object_new_object();
            json_object_object_add(trends, "15m", make_trend(network_history, 15, 80));
            json_object_object_add(trends, "1h", make_trend(network_history, 60, 80));
            json_object_object_add(trends, "6h", make_trend(network_history, 360, 80));
            json_object_object_add(trends, "24h", make_trend(network_history, 1440, 100));
            json_object_object_add(out, "trends", trends);

            json_object* stations_out = json_object_new_array();
            int critical_count = 0, watch_count = 0;
            for (const auto& s : calculated) {
                if (s.risk == "critical") ++critical_count;
                if (s.risk == "watch") ++watch_count;
                json_object_array_add(stations_out, make_station_json(s));
            }
            json_object_object_add(out, "critical_count", json_object_new_int(critical_count));
            json_object_object_add(out, "watch_count", json_object_new_int(watch_count));
            json_object_object_add(out, "stations", stations_out);
            json_object_object_add(out, "recommendations", recs);

            json_object* integrated = json_object_new_object();
            json_object_object_add(integrated, "active", json_object_new_boolean(scenario_active));
            json_object_object_add(integrated, "target_station_id", json_object_new_string(target_station.c_str()));
            json_object_object_add(integrated, "blocked_bikes", json_object_new_int(blocked_bikes));
            json_object_object_add(integrated, "blocked_docks", json_object_new_int(blocked_docks));
            json_object_object_add(integrated, "demand_multiplier", json_object_new_double(demand_multiplier));
            json_object_object_add(integrated, "effective_bike_velocity_per_min", json_object_new_double(effective_bike_velocity));
            json_object_object_add(integrated, "effective_dock_velocity_per_min", json_object_new_double(effective_dock_velocity));
            json_object_object_add(integrated, "observed_available_bikes", json_object_new_int(pre_fault_bikes));
            json_object_object_add(integrated, "effective_available_bikes", json_object_new_int(post_fault_bikes));
            json_object_object_add(integrated, "observed_available_docks", json_object_new_int(pre_fault_docks));
            json_object_object_add(integrated, "effective_available_docks", json_object_new_int(post_fault_docks));
            json_object_object_add(integrated, "risk_before", json_object_new_string(pre_fault_risk.c_str()));
            json_object_object_add(integrated, "risk_after", json_object_new_string(post_fault_risk.c_str()));
            json_object_object_add(integrated, "bike_risk_before", json_object_new_string(bike_risk_before.c_str()));
            json_object_object_add(integrated, "bike_risk_after", json_object_new_string(bike_risk_after.c_str()));
            json_object_object_add(integrated, "dock_risk_before", json_object_new_string(dock_risk_before.c_str()));
            json_object_object_add(integrated, "dock_risk_after", json_object_new_string(dock_risk_after.c_str()));
            json_object_object_add(integrated, "forecast_available", json_object_new_boolean(integrated_forecast_available));
            json_object_object_add(integrated, "forecast_bikes_60m_before", integrated_forecast_available ? json_object_new_double(forecast_bikes_before) : json_object_new_null());
            json_object_object_add(integrated, "forecast_bikes_60m_after", integrated_forecast_available ? json_object_new_double(forecast_bikes_after) : json_object_new_null());
            json_object_object_add(integrated, "forecast_docks_60m_before", integrated_forecast_available ? json_object_new_double(forecast_docks_before) : json_object_new_null());
            json_object_object_add(integrated, "forecast_docks_60m_after", integrated_forecast_available ? json_object_new_double(forecast_docks_after) : json_object_new_null());
            json_object_object_add(integrated, "forecast_empty_probability_before", integrated_forecast_available ? json_object_new_double(forecast_empty_probability_before) : json_object_new_null());
            json_object_object_add(integrated, "forecast_empty_probability_after", integrated_forecast_available ? json_object_new_double(forecast_empty_probability_after) : json_object_new_null());
            json_object_object_add(integrated, "forecast_full_probability_before", integrated_forecast_available ? json_object_new_double(forecast_full_probability_before) : json_object_new_null());
            json_object_object_add(integrated, "forecast_full_probability_after", integrated_forecast_available ? json_object_new_double(forecast_full_probability_after) : json_object_new_null());
            json_object_object_add(integrated, "recommendation_recalculated", json_object_new_boolean(scenario_active));
            json_object_object_add(out, "integrated_scenario", integrated);
            analytics.publish(bs::json_to_string(out));
            json_object_put(out);
        }
        if (root) json_object_put(root);
        if (sim_root) json_object_put(sim_root);
        bs::sleep_ms(interval_ms);
    }
    return 0;
}
