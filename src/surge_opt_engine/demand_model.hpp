#pragma once

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <json-c/json.h>

namespace bs::demand {

struct Tree {
    std::vector<int> left, right, feature;
    std::vector<double> threshold, value;
    bool valid() const {
        const auto n = left.size();
        return n > 0 && right.size() == n && feature.size() == n && threshold.size() == n && value.size() == n;
    }
    double predict(const std::vector<double>& x) const {
        if (!valid()) return 0.0;
        int node = 0;
        std::size_t steps = 0;
        while (node >= 0 && static_cast<std::size_t>(node) < feature.size() && steps++ <= feature.size()) {
            const int f = feature[static_cast<std::size_t>(node)];
            if (f < 0) return value[static_cast<std::size_t>(node)];
            if (static_cast<std::size_t>(f) >= x.size()) return 0.0;
            node = x[static_cast<std::size_t>(f)] <= threshold[static_cast<std::size_t>(node)]
                ? left[static_cast<std::size_t>(node)] : right[static_cast<std::size_t>(node)];
        }
        return 0.0;
    }
};

struct StationProfile { double departure_share = 0.0, arrival_share = 0.0; };
struct CalendarProfile { double departures = 0.0, arrivals = 0.0; };

struct Model {
    bool loaded = false;
    std::string status = "not_trained";
    std::string name = "Observed rolling-rate baseline";
    std::string timezone = "America/Toronto";
    std::string generated_at;
    std::string training_start, training_end, test_start, test_end;
    std::string station_profile_training_start, station_profile_training_end;
    std::string error;
    int train_rows = 0, test_rows = 0;
    double learning_rate = 0.0;
    double base_departures = 0.0, base_arrivals = 0.0;
    double rmse_departures = 0.0, rmse_arrivals = 0.0;
    double mae_departures = 0.0, mae_arrivals = 0.0;
    double baseline_mae_departures = 0.0, baseline_mae_arrivals = 0.0;
    bool beats_baseline_departures = false, beats_baseline_arrivals = false;
    bool station_profiles_training_only = false;
    std::vector<Tree> departure_trees, arrival_trees;
    std::map<std::pair<int,int>, CalendarProfile> calendar;
    std::map<std::string, std::map<int, StationProfile>> station_profiles;

    double evaluate(const std::vector<Tree>& trees, double base, const std::vector<double>& features) const {
        double result = base;
        for (const auto& tree : trees) result += learning_rate * tree.predict(features);
        return std::max(0.0, result);
    }
};

inline bool get_array(json_object* parent, const char* key, std::vector<double>& out) {
    json_object* array = nullptr;
    if (!parent || !json_object_object_get_ex(parent, key, &array) || !array || !json_object_is_type(array, json_type_array)) return false;
    out.clear();
    const auto length = json_object_array_length(array);
    out.reserve(length);
    for (std::size_t i = 0; i < length; ++i) {
        json_object* v = json_object_array_get_idx(array, i);
        out.push_back(v ? json_object_get_double(v) : 0.0);
    }
    return true;
}

inline bool get_int_array(json_object* parent, const char* key, std::vector<int>& out) {
    json_object* array = nullptr;
    if (!parent || !json_object_object_get_ex(parent, key, &array) || !array || !json_object_is_type(array, json_type_array)) return false;
    out.clear();
    const auto length = json_object_array_length(array);
    out.reserve(length);
    for (std::size_t i = 0; i < length; ++i) {
        json_object* v = json_object_array_get_idx(array, i);
        out.push_back(v ? json_object_get_int(v) : -1);
    }
    return true;
}

inline bool parse_trees(json_object* root, const char* key, std::vector<Tree>& trees) {
    json_object* array = nullptr;
    if (!root || !json_object_object_get_ex(root, key, &array) || !array || !json_object_is_type(array, json_type_array)) return false;
    const auto count = json_object_array_length(array);
    if (count == 0 || count > 300) return false;
    trees.clear();
    trees.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto* raw = json_object_array_get_idx(array, i);
        Tree tree;
        if (!get_int_array(raw, "left", tree.left) || !get_int_array(raw, "right", tree.right) ||
            !get_int_array(raw, "feature", tree.feature) || !get_array(raw, "threshold", tree.threshold) ||
            !get_array(raw, "value", tree.value) || !tree.valid()) return false;
        for (std::size_t j = 0; j < tree.feature.size(); ++j) {
            if (tree.feature[j] >= 9 || tree.left[j] >= static_cast<int>(tree.feature.size()) ||
                tree.right[j] >= static_cast<int>(tree.feature.size())) return false;
        }
        trees.push_back(std::move(tree));
    }
    return true;
}

inline Model load_model(const std::string& path) {
    Model model;
    if (path.empty()) return model;
    std::ifstream input(path);
    if (!input) return model;
    std::string contents((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    json_tokener* tokener = json_tokener_new();
    json_object* root = json_tokener_parse_ex(tokener, contents.c_str(), static_cast<int>(contents.size()));
    const auto parse_error = json_tokener_get_error(tokener);
    json_tokener_free(tokener);
    if (!root || parse_error != json_tokener_success || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        model.status = "invalid_model";
        model.error = "Demand model JSON could not be parsed.";
        return model;
    }
    auto string_value = [&](const char* key, const std::string& fallback = std::string()) {
        json_object* value = nullptr;
        return json_object_object_get_ex(root, key, &value) && value && json_object_is_type(value, json_type_string)
            ? std::string(json_object_get_string(value)) : fallback;
    };
    auto number_value = [&](const char* key, double fallback = 0.0) {
        json_object* value = nullptr;
        return json_object_object_get_ex(root, key, &value) && value ? json_object_get_double(value) : fallback;
    };
    auto integer_value = [&](const char* key, int fallback = 0) {
        json_object* value = nullptr;
        return json_object_object_get_ex(root, key, &value) && value ? json_object_get_int(value) : fallback;
    };
    model.name = string_value("model_name", model.name);
    model.timezone = string_value("timezone", model.timezone);
    model.generated_at = string_value("generated_at_utc");
    model.training_start = string_value("training_start_local");
    model.training_end = string_value("training_end_local");
    model.test_start = string_value("test_start_local");
    model.test_end = string_value("test_end_local");
    model.station_profile_training_start = string_value("station_profile_training_start_local");
    model.station_profile_training_end = string_value("station_profile_training_end_local");
    model.train_rows = integer_value("train_rows");
    model.test_rows = integer_value("test_rows");
    model.learning_rate = number_value("learning_rate");
    model.base_departures = number_value("base_departures");
    model.base_arrivals = number_value("base_arrivals");
    model.rmse_departures = number_value("rmse_departures");
    model.rmse_arrivals = number_value("rmse_arrivals");
    model.mae_departures = number_value("mae_departures");
    model.mae_arrivals = number_value("mae_arrivals");
    model.baseline_mae_departures = number_value("baseline_mae_departures");
    model.baseline_mae_arrivals = number_value("baseline_mae_arrivals");
    json_object* beats_departures = nullptr;
    if (json_object_object_get_ex(root, "beats_baseline_departures", &beats_departures) && beats_departures)
        model.beats_baseline_departures = json_object_get_boolean(beats_departures) != 0;
    json_object* beats_arrivals = nullptr;
    if (json_object_object_get_ex(root, "beats_baseline_arrivals", &beats_arrivals) && beats_arrivals)
        model.beats_baseline_arrivals = json_object_get_boolean(beats_arrivals) != 0;
    json_object* profiles_training_only = nullptr;
    if (json_object_object_get_ex(root, "station_profiles_training_only", &profiles_training_only) && profiles_training_only)
        model.station_profiles_training_only = json_object_get_boolean(profiles_training_only) != 0;
    const bool training_window_valid = model.station_profiles_training_only &&
        !model.station_profile_training_start.empty() && !model.station_profile_training_end.empty() &&
        !model.test_start.empty() && model.station_profile_training_end <= model.test_start;
    const bool required = integer_value("schema_version") == 2 && training_window_valid &&
        string_value("model_type") == "gradient_boosting_regressor" &&
        model.learning_rate > 0.0 && model.learning_rate <= 0.2 &&
        model.train_rows >= 100 && model.test_rows >= 30 &&
        parse_trees(root, "trees_departures", model.departure_trees) &&
        parse_trees(root, "trees_arrivals", model.arrival_trees);
    if (!required) {
        model.status = "invalid_model";
        model.error = "Demand model schema, training-only station profile window, training coverage or tree arrays failed validation.";
        json_object_put(root);
        return model;
    }
    json_object* calendar = nullptr;
    if (json_object_object_get_ex(root, "calendar_profiles", &calendar) && calendar && json_object_is_type(calendar, json_type_array)) {
        for (std::size_t i = 0; i < json_object_array_length(calendar); ++i) {
            auto* raw = json_object_array_get_idx(calendar, i);
            json_object* month = nullptr; json_object* how = nullptr; json_object* dep = nullptr; json_object* arr = nullptr;
            if (!json_object_object_get_ex(raw, "month", &month) || !json_object_object_get_ex(raw, "hour_of_week", &how) ||
                !json_object_object_get_ex(raw, "departures", &dep) || !json_object_object_get_ex(raw, "arrivals", &arr)) continue;
            const int m = json_object_get_int(month), h = json_object_get_int(how);
            if (m < 0 || m > 12 || h < 0 || h > 167) continue;
            model.calendar[{m,h}] = {json_object_get_double(dep), json_object_get_double(arr)};
        }
    }
    json_object* station_profiles = nullptr;
    if (json_object_object_get_ex(root, "station_profiles", &station_profiles) && station_profiles && json_object_is_type(station_profiles, json_type_array)) {
        for (std::size_t i = 0; i < json_object_array_length(station_profiles); ++i) {
            auto* raw = json_object_array_get_idx(station_profiles, i);
            json_object* id = nullptr; json_object* how = nullptr; json_object* dep = nullptr; json_object* arr = nullptr;
            if (!json_object_object_get_ex(raw, "station_id", &id) || !json_object_object_get_ex(raw, "hour_of_week", &how) ||
                !json_object_object_get_ex(raw, "departure_share", &dep) || !json_object_object_get_ex(raw, "arrival_share", &arr)) continue;
            const std::string station_id = json_object_get_string(id);
            const int h = json_object_get_int(how);
            if (station_id.empty() || h < 0 || h > 167) continue;
            model.station_profiles[station_id][h] = {std::clamp(json_object_get_double(dep), 0.0, 1.0), std::clamp(json_object_get_double(arr), 0.0, 1.0)};
        }
    }
    model.loaded = true;
    model.status = "trained";
    json_object_put(root);
    return model;
}

inline int hour_of_week(const std::tm& value) {
    const int monday_zero_weekday = (value.tm_wday + 6) % 7;
    return monday_zero_weekday * 24 + value.tm_hour;
}

inline CalendarProfile calendar_lookup(const Model& model, int month, int how) {
    auto exact = model.calendar.find({month, how});
    if (exact != model.calendar.end()) return exact->second;
    auto global = model.calendar.find({0, how});
    return global != model.calendar.end() ? global->second : CalendarProfile{};
}

struct NetworkForecast {
    bool available = false;
    long long target_hour_epoch = 0;
    int target_hour = 0, target_weekday = 0, target_month = 0, target_hour_of_week = 0;
    double departures = 0.0, arrivals = 0.0;
    std::string reason;
};

inline NetworkForecast forecast_next_hour(const Model& model, long long now_epoch) {
    NetworkForecast result;
    if (!model.loaded) { result.reason = "No trained historical demand model is loaded."; return result; }
    const std::time_t now = static_cast<std::time_t>(now_epoch);
    std::tm target{};
    if (!localtime_r(&now, &target)) { result.reason = "Unable to resolve local forecast time."; return result; }
    target.tm_min = 0; target.tm_sec = 0; target.tm_isdst = -1;
    const std::time_t target_epoch = std::mktime(&target) + 3600;
    if (!localtime_r(&target_epoch, &target)) { result.reason = "Unable to resolve next forecast hour."; return result; }
    result.target_hour_epoch = static_cast<long long>(target_epoch);
    result.target_hour = target.tm_hour;
    result.target_weekday = (target.tm_wday + 6) % 7;
    result.target_month = target.tm_mon + 1;
    result.target_hour_of_week = hour_of_week(target);
    std::vector<double> features = {static_cast<double>(result.target_hour), static_cast<double>(result.target_weekday), static_cast<double>(result.target_month)};
    const int lags[] = {1, 24, 168};
    for (int lag : lags) {
        const std::time_t lag_epoch = target_epoch - static_cast<std::time_t>(lag) * 3600;
        std::tm lag_time{};
        if (!localtime_r(&lag_epoch, &lag_time)) { result.reason = "Unable to resolve forecast lag feature."; return result; }
        const auto profile = calendar_lookup(model, lag_time.tm_mon + 1, hour_of_week(lag_time));
        features.push_back(profile.departures);
        features.push_back(profile.arrivals);
    }
    result.departures = model.evaluate(model.departure_trees, model.base_departures, features);
    result.arrivals = model.evaluate(model.arrival_trees, model.base_arrivals, features);
    result.available = true;
    result.reason = "Gradient-boosted forecast trained on historical hourly trip records.";
    return result;
}

inline double zero_probability(double expected_count, double standard_deviation) {
    if (standard_deviation <= 1e-6) return expected_count <= 0.0 ? 1.0 : 0.0;
    const double z = (expected_count - 0.5) / (standard_deviation * std::sqrt(2.0));
    return std::clamp(0.5 * std::erfc(z), 0.0, 1.0);
}

} // namespace bs::demand
