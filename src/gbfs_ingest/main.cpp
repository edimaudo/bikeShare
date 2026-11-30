#include "../common/common.hpp"
#include "../common/shared_json.hpp"

#include <curl/curl.h>
#include <csignal>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <iomanip>
#include <vector>
#include <map>
#include <set>
#include <sstream>
#include <thread>

namespace {
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }

size_t curl_write(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    const std::size_t bytes = size * nmemb;
    if (out->size() + bytes > 20U * 1024U * 1024U) return 0;
    out->append(ptr, bytes);
    return bytes;
}

std::string fetch_url(const std::string& url, long timeout_seconds = 10) {
    if (url.empty()) return {};
    if (url.rfind("file://", 0) == 0) return bs::read_text_file(url.substr(7));
    if (url.find("://") == std::string::npos) return bs::read_text_file(url);
    CURL* curl = curl_easy_init();
    if (!curl) return {};
    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "BikeStation/1.0 (GBFS client; Toronto Open Data attribution)");
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef CURLOPT_PROTOCOLS_STR
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https,http,file");
#endif
    const CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    if (result != CURLE_OK || (status != 0 && (status < 200 || status >= 300))) return {};
    return response;
}

std::string normalize_feed_name(std::string value) {
    value = bs::lower(std::move(value));
    for (auto& c : value) if (c == ' ' || c == '-') c = '_';
    return value;
}

std::string localized_value(json_object* value) {
    if (!value) return {};
    if (json_object_is_type(value, json_type_string)) return json_object_get_string(value);
    if (json_object_is_type(value, json_type_object)) return bs::json_string(value, "text", bs::json_string(value, "value"));
    if (json_object_is_type(value, json_type_array)) {
        json_object* first_en = nullptr;
        json_object* first = nullptr;
        for (std::size_t i = 0; i < json_object_array_length(value); ++i) {
            auto* item = json_object_array_get_idx(value, i);
            if (!first) first = item;
            if (bs::json_string(item, "language") == "en") { first_en = item; break; }
        }
        auto* selected = first_en ? first_en : first;
        return selected ? bs::json_string(selected, "text", bs::json_string(selected, "value")) : std::string{};
    }
    return {};
}

std::string resolve_url(const std::string& base, const std::string& candidate) {
    if (candidate.empty()) return {};
    if (candidate.rfind("https://", 0) == 0 || candidate.rfind("http://", 0) == 0 || candidate.rfind("file://", 0) == 0) return candidate;
    if (base.rfind("file://", 0) == 0) {
        const auto slash = base.find_last_of('/');
        return slash == std::string::npos ? candidate : base.substr(0, slash + 1) + candidate;
    }
    const auto scheme = base.find("//");
    if (!candidate.empty() && candidate.front() == '/' && scheme != std::string::npos) {
        const auto host_end = base.find('/', scheme + 2);
        return base.substr(0, host_end == std::string::npos ? base.size() : host_end) + candidate;
    }
    const auto slash = base.find_last_of('/');
    return slash == std::string::npos ? candidate : base.substr(0, slash + 1) + candidate;
}

void find_feed(json_object* node, const std::string& wanted, std::string& url) {
    if (!node || !url.empty()) return;
    if (json_object_is_type(node, json_type_object)) {
        if (normalize_feed_name(bs::json_string(node, "name")) == wanted) {
            url = bs::json_string(node, "url");
            if (!url.empty()) return;
        }
        json_object_object_foreach(node, key, value) {
            (void)key;
            find_feed(value, wanted, url);
            if (!url.empty()) return;
        }
    } else if (json_object_is_type(node, json_type_array)) {
        for (std::size_t i = 0; i < json_object_array_length(node); ++i) {
            find_feed(json_object_array_get_idx(node, i), wanted, url);
            if (!url.empty()) return;
        }
    }
}

json_object* data_array(json_object* root, const char* key) {
    auto* data = bs::json_get(root, "data");
    if (!data) return nullptr;
    auto* direct = bs::json_get(data, key);
    if (direct) return direct;
    // GBFS v1 discovery and some localized legacy payloads nest feeds under data.en / data.fr.
    json_object_object_foreach(data, language, localized) {
        (void)language;
        auto* found = bs::json_get(localized, key);
        if (found) return found;
    }
    return nullptr;
}

std::string get_id(json_object* object) {
    auto id = bs::json_string(object, "station_id");
    if (id.empty()) id = bs::json_string(object, "id");
    return id;
}

bool has_key(json_object* object, const char* key) { return bs::json_get(object, key) != nullptr; }

long long timestamp_seconds(json_object* object, const char* key, long long fallback = 0) {
    auto* value = bs::json_get(object, key);
    if (!value || json_object_is_type(value, json_type_null)) return fallback;
    if (json_object_is_type(value, json_type_int) || json_object_is_type(value, json_type_double)) {
        long long number = json_object_get_int64(value);
        if (number > 1000000000000LL) number /= 1000LL;
        return number;
    }
    if (!json_object_is_type(value, json_type_string)) return fallback;
    const std::string text = json_object_get_string(value);
    if (text.empty()) return fallback;
    char* end = nullptr;
    const long long numeric = std::strtoll(text.c_str(), &end, 10);
    if (end && *end == '\0') return numeric > 1000000000000LL ? numeric / 1000LL : numeric;
    std::tm tm{};
    std::istringstream input(text.substr(0, std::min<std::size_t>(19, text.size())));
    input >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%S");
    if (input.fail()) return fallback;
    long long epoch = static_cast<long long>(timegm(&tm));
    if (text.size() >= 25 && (text[19] == '+' || text[19] == '-')) {
        const int sign = text[19] == '+' ? 1 : -1;
        const int hours = std::atoi(text.substr(20, 2).c_str());
        const int minutes = std::atoi(text.substr(23, 2).c_str());
        epoch -= sign * (hours * 3600LL + minutes * 60LL);
    }
    return epoch;
}

std::string quality_for_age(long long age_seconds, bool has_timestamp) {
    if (!has_timestamp) return "unknown";
    if (age_seconds < -60) return "invalid";
    if (age_seconds > 300) return "stale";
    if (age_seconds > 240) return "aging";
    return "fresh";
}

struct VehicleType { std::string propulsion; std::string form_factor; std::string name; };
struct Station {
    std::string id, name, region_id, region, last_reported, data_quality = "unknown";
    double lat = 0, lon = 0;
    int capacity = 0, bikes = 0, docks = 0, disabled_bikes = 0, disabled_docks = 0;
    int mechanical_bikes = 0, ebikes = 0, unclassified_bikes = 0;
    bool installed = true, renting = true, returning = true;
    bool status_present = false, availability_complete = false;
};

struct FeedResult {
    std::string payload;
    std::string error;
};

FeedResult build_live_snapshot(const std::string& discovery_url) {
    const std::string discovery_text = fetch_url(discovery_url);
    json_object* discovery = bs::parse_json(discovery_text);
    if (!discovery) return {{}, "Discovery document could not be retrieved or parsed."};

    std::string info_url, status_url, region_url, vehicle_url;
    find_feed(discovery, "station_information", info_url);
    find_feed(discovery, "station_status", status_url);
    find_feed(discovery, "system_regions", region_url);
    find_feed(discovery, "vehicle_types", vehicle_url);
    info_url = resolve_url(discovery_url, info_url);
    status_url = resolve_url(discovery_url, status_url);
    region_url = resolve_url(discovery_url, region_url);
    vehicle_url = resolve_url(discovery_url, vehicle_url);
    if (info_url.empty() || status_url.empty()) {
        json_object_put(discovery);
        return {{}, "Discovery document does not publish both station_information and station_status."};
    }

    json_object* info_root = bs::parse_json(fetch_url(info_url));
    json_object* status_root = bs::parse_json(fetch_url(status_url));
    json_object* regions_root = region_url.empty() ? nullptr : bs::parse_json(fetch_url(region_url));
    json_object* vehicles_root = vehicle_url.empty() ? nullptr : bs::parse_json(fetch_url(vehicle_url));
    if (!info_root || !status_root) {
        if (info_root) json_object_put(info_root);
        if (status_root) json_object_put(status_root);
        if (regions_root) json_object_put(regions_root);
        if (vehicles_root) json_object_put(vehicles_root);
        json_object_put(discovery);
        return {{}, "Required station information or status feed could not be retrieved or parsed."};
    }

    auto* info_arr = data_array(info_root, "stations");
    auto* status_arr = data_array(status_root, "stations");
    if (!info_arr || !status_arr || !json_object_is_type(info_arr, json_type_array) || !json_object_is_type(status_arr, json_type_array)) {
        json_object_put(info_root); json_object_put(status_root);
        if (regions_root) json_object_put(regions_root);
        if (vehicles_root) json_object_put(vehicles_root);
        json_object_put(discovery);
        return {{}, "Required feeds do not contain data.stations arrays."};
    }

    std::map<std::string, std::string> region_names;
    auto* regions = data_array(regions_root, "regions");
    if (regions && json_object_is_type(regions, json_type_array)) {
        for (std::size_t i = 0; i < json_object_array_length(regions); ++i) {
            auto* raw = json_object_array_get_idx(regions, i);
            const auto id = bs::json_string(raw, "region_id");
            const auto name = localized_value(bs::json_get(raw, "name"));
            if (!id.empty() && !name.empty()) region_names[id] = name;
        }
    }

    std::map<std::string, VehicleType> vehicle_types;
    auto* types = data_array(vehicles_root, "vehicle_types");
    if (types && json_object_is_type(types, json_type_array)) {
        for (std::size_t i = 0; i < json_object_array_length(types); ++i) {
            auto* raw = json_object_array_get_idx(types, i);
            const auto id = bs::json_string(raw, "vehicle_type_id");
            if (id.empty()) continue;
            vehicle_types[id] = {bs::json_string(raw, "propulsion_type", "unknown"),
                                 bs::json_string(raw, "form_factor", "unknown"),
                                 localized_value(bs::json_get(raw, "name"))};
        }
    }

    std::map<std::string, Station> stations;
    int rejected_station_information = 0;
    for (std::size_t i = 0; i < json_object_array_length(info_arr); ++i) {
        auto* raw = json_object_array_get_idx(info_arr, i);
        Station station;
        station.id = get_id(raw);
        station.name = localized_value(bs::json_get(raw, "name"));
        station.lat = bs::json_number(raw, "lat", bs::json_number(raw, "latitude", 0.0));
        station.lon = bs::json_number(raw, "lon", bs::json_number(raw, "long", bs::json_number(raw, "longitude", 0.0)));
        station.capacity = static_cast<int>(bs::json_integer(raw, "capacity", 0));
        station.installed = bs::json_boolean(raw, "is_installed", bs::json_boolean(raw, "installed", true));
        station.region_id = bs::json_string(raw, "region_id");
        station.region = region_names.count(station.region_id) ? region_names[station.region_id] : station.region_id;
        const bool coordinates_valid = std::isfinite(station.lat) && std::isfinite(station.lon) && station.lat >= -90.0 && station.lat <= 90.0 && station.lon >= -180.0 && station.lon <= 180.0;
        if (station.id.empty() || !coordinates_valid || station.capacity < 0) { ++rejected_station_information; continue; }
        if (station.name.empty()) station.name = "Unnamed station";
        stations[station.id] = station;
    }

    const long long now = static_cast<long long>(std::time(nullptr));
    const long long status_updated = timestamp_seconds(status_root, "last_updated", timestamp_seconds(status_root, "lastUpdate", 0));
    const bool has_status_timestamp = status_updated > 0;
    const long long status_age = has_status_timestamp ? std::max(-86400LL, now - status_updated) : -1;
    const long long status_ttl = bs::json_integer(status_root, "ttl", -1);
    int unmatched_status = 0, rejected_status = 0, missing_status = 0;
    std::set<std::string> matched_status;
    for (std::size_t i = 0; i < json_object_array_length(status_arr); ++i) {
        auto* raw = json_object_array_get_idx(status_arr, i);
        const auto id = get_id(raw);
        auto it = stations.find(id);
        if (id.empty() || it == stations.end()) { ++unmatched_status; continue; }
        auto& station = it->second;
        station.status_present = true;
        matched_status.insert(id);
        const bool bikes_present = has_key(raw, "num_vehicles_available") || has_key(raw, "num_bikes_available") || has_key(raw, "nbBikes") || has_key(raw, "vehicle_types_available");
        const bool docks_present = has_key(raw, "num_docks_available") || has_key(raw, "nbEmptyDocks");
        station.bikes = static_cast<int>(bs::json_integer(raw, "num_vehicles_available", bs::json_integer(raw, "num_bikes_available", bs::json_integer(raw, "nbBikes", 0))));
        if (!has_key(raw, "num_vehicles_available") && !has_key(raw, "num_bikes_available") && !has_key(raw, "nbBikes")) {
            auto* available_by_type = bs::json_get(raw, "vehicle_types_available");
            if (available_by_type && json_object_is_type(available_by_type, json_type_array)) {
                for (std::size_t j = 0; j < json_object_array_length(available_by_type); ++j) {
                    station.bikes += static_cast<int>(bs::json_integer(json_object_array_get_idx(available_by_type, j), "count", 0));
                }
            }
        }
        station.docks = static_cast<int>(bs::json_integer(raw, "num_docks_available", bs::json_integer(raw, "nbEmptyDocks", 0)));
        station.disabled_bikes = static_cast<int>(bs::json_integer(raw, "num_vehicles_disabled", bs::json_integer(raw, "num_bikes_disabled", 0)));
        station.disabled_docks = static_cast<int>(bs::json_integer(raw, "num_docks_disabled", 0));
        station.installed = bs::json_boolean(raw, "is_installed", bs::json_boolean(raw, "installed", station.installed));
        station.renting = bs::json_boolean(raw, "is_renting", true);
        station.returning = bs::json_boolean(raw, "is_returning", true);
        station.last_reported = bs::json_string(raw, "last_reported", bs::json_string(status_root, "last_updated", bs::json_string(status_root, "lastUpdate")));
        if (station.last_reported.empty()) {
            const long long legacy_reported = timestamp_seconds(raw, "lastCommWithServer", 0);
            if (legacy_reported > 0) station.last_reported = std::to_string(legacy_reported);
        }
        station.availability_complete = bikes_present && docks_present && station.bikes >= 0 && station.docks >= 0 && station.disabled_bikes >= 0 && station.disabled_docks >= 0;
        if (station.bikes < 0 || station.docks < 0 || station.disabled_bikes < 0 || station.disabled_docks < 0) {
            station.data_quality = "invalid";
            ++rejected_status;
            continue;
        }
        auto* type_counts = bs::json_get(raw, "vehicle_types_available");
        if (type_counts && json_object_is_type(type_counts, json_type_array) && !vehicle_types.empty()) {
            int classified_total = 0;
            for (std::size_t j = 0; j < json_object_array_length(type_counts); ++j) {
                auto* count = json_object_array_get_idx(type_counts, j);
                const auto type_id = bs::json_string(count, "vehicle_type_id");
                const int amount = static_cast<int>(bs::json_integer(count, "count", 0));
                if (amount < 0) { station.availability_complete = false; continue; }
                classified_total += amount;
                auto type = vehicle_types.find(type_id);
                if (type == vehicle_types.end()) station.unclassified_bikes += amount;
                else if (type->second.propulsion == "human") station.mechanical_bikes += amount;
                else if (type->second.propulsion == "electric_assist" || type->second.propulsion == "electric") station.ebikes += amount;
                else station.unclassified_bikes += amount;
            }
            if (classified_total != station.bikes) station.availability_complete = false;
        } else {
            station.unclassified_bikes = station.bikes;
        }
        if (station.capacity <= 0) station.capacity = station.bikes + station.docks + station.disabled_bikes + station.disabled_docks;
        if (station.capacity > 0 && station.bikes + station.docks + station.disabled_bikes + station.disabled_docks > station.capacity) station.availability_complete = false;
        const long long reported = timestamp_seconds(raw, "last_reported", timestamp_seconds(raw, "lastCommWithServer", status_updated));
        station.data_quality = quality_for_age(reported > 0 ? std::max(-86400LL, now - reported) : status_age, reported > 0 || has_status_timestamp);
        if (!station.availability_complete && (station.data_quality == "fresh" || station.data_quality == "unknown")) station.data_quality = "incomplete";
    }
    for (auto& pair : stations) {
        if (!pair.second.status_present) {
            ++missing_status;
            pair.second.data_quality = "missing_status";
            pair.second.availability_complete = false;
        }
    }

    json_object* root = json_object_new_object();
    json_object_object_add(root, "source", json_object_new_string("gbfs_live"));
    json_object_object_add(root, "synthetic", json_object_new_boolean(false));
    json_object_object_add(root, "mode", json_object_new_string("live"));
    json_object_object_add(root, "system_name", json_object_new_string("Bike Share Toronto"));
    json_object_object_add(root, "updated_at", json_object_new_string(bs::now_utc().c_str()));
    json_object_object_add(root, "snapshot_epoch", json_object_new_int64(static_cast<int64_t>(now)));
    json_object_object_add(root, "source_last_updated", json_object_new_string(bs::json_string(status_root, "last_updated", bs::json_string(status_root, "lastUpdate")).c_str()));
    json_object_object_add(root, "feed_age_seconds", has_status_timestamp ? json_object_new_int64(status_age) : json_object_new_null());
    json_object_object_add(root, "feed_ttl_seconds", status_ttl >= 0 ? json_object_new_int64(status_ttl) : json_object_new_null());
    json_object_object_add(root, "feed_freshness", json_object_new_string(quality_for_age(status_age, has_status_timestamp).c_str()));
    json_object_object_add(root, "station_count", json_object_new_int(static_cast<int>(stations.size())));
    json_object_object_add(root, "rejected_station_information", json_object_new_int(rejected_station_information));
    json_object_object_add(root, "rejected_station_status", json_object_new_int(rejected_status));
    json_object_object_add(root, "unmatched_status_records", json_object_new_int(unmatched_status));
    json_object_object_add(root, "stations_missing_status", json_object_new_int(missing_status));
    json_object_object_add(root, "discovery_url", json_object_new_string(discovery_url.c_str()));
    json_object_object_add(root, "gbfs_version", json_object_new_string(bs::json_string(discovery, "version", "unknown").c_str()));
    json_object_object_add(root, "regions_available", json_object_new_boolean(!region_url.empty() && regions_root != nullptr));
    json_object_object_add(root, "vehicle_types_available", json_object_new_boolean(!vehicle_url.empty() && vehicles_root != nullptr));
    json_object_object_add(root, "vehicle_type_count", json_object_new_int(static_cast<int>(vehicle_types.size())));
    json_object_object_add(root, "system_region_count", json_object_new_int(static_cast<int>(region_names.size())));
    json_object* output = json_object_new_array();
    for (const auto& pair : stations) {
        const auto& station = pair.second;
        json_object* item = json_object_new_object();
        json_object_object_add(item, "station_id", json_object_new_string(station.id.c_str()));
        json_object_object_add(item, "name", json_object_new_string(station.name.c_str()));
        json_object_object_add(item, "latitude", json_object_new_double(station.lat));
        json_object_object_add(item, "longitude", json_object_new_double(station.lon));
        json_object_object_add(item, "capacity", json_object_new_int(station.capacity));
        json_object_object_add(item, "available_bikes", json_object_new_int(station.bikes));
        json_object_object_add(item, "available_mechanical_bikes", json_object_new_int(station.mechanical_bikes));
        json_object_object_add(item, "available_ebikes", json_object_new_int(station.ebikes));
        json_object_object_add(item, "available_unclassified_bikes", json_object_new_int(station.unclassified_bikes));
        json_object_object_add(item, "available_docks", json_object_new_int(station.docks));
        json_object_object_add(item, "disabled_bikes", json_object_new_int(station.disabled_bikes));
        json_object_object_add(item, "disabled_docks", json_object_new_int(station.disabled_docks));
        json_object_object_add(item, "is_installed", json_object_new_boolean(station.installed));
        json_object_object_add(item, "is_renting", json_object_new_boolean(station.renting));
        json_object_object_add(item, "is_returning", json_object_new_boolean(station.returning));
        json_object_object_add(item, "last_reported", json_object_new_string(station.last_reported.c_str()));
        json_object_object_add(item, "region_id", json_object_new_string(station.region_id.c_str()));
        json_object_object_add(item, "region", json_object_new_string(station.region.c_str()));
        json_object_object_add(item, "status_present", json_object_new_boolean(station.status_present));
        json_object_object_add(item, "availability_complete", json_object_new_boolean(station.availability_complete));
        json_object_object_add(item, "data_quality", json_object_new_string(station.data_quality.c_str()));
        json_object_array_add(output, item);
    }
    json_object_object_add(root, "stations", output);
    const auto payload = bs::json_to_string(root);
    json_object_put(root);
    json_object_put(info_root);
    json_object_put(status_root);
    if (regions_root) json_object_put(regions_root);
    if (vehicles_root) json_object_put(vehicles_root);
    json_object_put(discovery);
    if (stations.empty()) return {{}, "No valid station records remained after validation."};
    return {payload, {}};
}

std::string load_demo(const std::string& file, const std::string& error = {}) {
    auto* root = bs::parse_json(bs::read_text_file(file));
    if (!root) return {};
    json_object_object_add(root, "updated_at", json_object_new_string(bs::now_utc().c_str()));
    json_object_object_add(root, "snapshot_epoch", json_object_new_int64(static_cast<int64_t>(std::time(nullptr))));
    json_object_object_add(root, "source", json_object_new_string("demo_synthetic"));
    json_object_object_add(root, "synthetic", json_object_new_boolean(true));
    json_object_object_add(root, "mode", json_object_new_string("demo"));
    json_object_object_add(root, "fallback_reason", json_object_new_string(error.c_str()));
    json_object_object_add(root, "feed_freshness", json_object_new_string("not_applicable"));
    auto* stations = bs::json_get(root, "stations");
    if (stations && json_object_is_type(stations, json_type_array)) {
        for (std::size_t i = 0; i < json_object_array_length(stations); ++i) {
            auto* station = json_object_array_get_idx(stations, i);
            json_object_object_add(station, "data_quality", json_object_new_string("synthetic"));
            json_object_object_add(station, "availability_complete", json_object_new_boolean(true));
            json_object_object_add(station, "status_present", json_object_new_boolean(true));
            json_object_object_add(station, "available_mechanical_bikes", json_object_new_int(static_cast<int>(bs::json_integer(station, "available_bikes", 0))));
            json_object_object_add(station, "available_ebikes", json_object_new_int(0));
            json_object_object_add(station, "available_unclassified_bikes", json_object_new_int(0));
        }
    }
    const auto result = bs::json_to_string(root);
    json_object_put(root);
    return result;
}

std::vector<std::string> discovery_candidates(const std::string& primary, bool allow_fallback) {
    std::vector<std::string> urls{primary};
    if (!allow_fallback) return urls;
    const std::vector<std::string> fallbacks = {
        "https://toronto.publicbikesystem.net/customer/gbfs/v2/",
        "https://toronto.publicbikesystem.net/ube/gbfs/v1/"
    };
    for (const auto& url : fallbacks) if (url != primary) urls.push_back(url);
    return urls;
}
}

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::string discovery = "https://toronto.publicbikesystem.net/customer/gbfs/v3.0/gbfs.json";
    std::string demo_file = "data/demo/network.json";
    int interval = 30;
    bool force_demo = false, once = false, allow_fallback = true, explicit_discovery = false;
    std::string snapshot_output;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--discovery-url" && i + 1 < argc) { discovery = argv[++i]; explicit_discovery = true; }
        else if (arg == "--demo-file" && i + 1 < argc) demo_file = argv[++i];
        else if (arg == "--interval" && i + 1 < argc) interval = std::max(5, std::atoi(argv[++i]));
        else if (arg == "--demo") force_demo = true;
        else if (arg == "--once") once = true;
        else if (arg == "--snapshot-output" && i + 1 < argc) snapshot_output = argv[++i];
        else if (arg == "--no-version-fallback") allow_fallback = false;
    }
    if (const char* env = std::getenv("BS_DISCOVERY_URL")) { discovery = env; explicit_discovery = true; }
    if (const char* env = std::getenv("BS_DEMO_FILE")) demo_file = env;
    if (const char* env = std::getenv("BS_MODE")) force_demo = std::string(env) == "demo";
    if (explicit_discovery && !allow_fallback) allow_fallback = false;

    curl_global_init(CURL_GLOBAL_DEFAULT);
    bs::SharedJson network("/bike_station_network");
    if (!network.valid()) { std::cerr << "Unable to open shared network snapshot\n"; return 2; }
    std::cout << "[gbfs_ingest] Primary discovery=" << discovery << " fallback=" << (allow_fallback ? "enabled" : "disabled") << "\n";

    do {
        std::string snapshot;
        std::string last_error;
        std::string successful_url;
        if (!force_demo) {
            for (const auto& candidate : discovery_candidates(discovery, allow_fallback)) {
                const auto result = build_live_snapshot(candidate);
                if (!result.payload.empty()) { snapshot = result.payload; successful_url = candidate; break; }
                last_error = candidate + ": " + result.error;
                std::cerr << "[gbfs_ingest] " << last_error << "\n";
            }
        }
        if (snapshot.empty()) {
            snapshot = load_demo(demo_file, force_demo ? "Demo mode was explicitly selected." : last_error);
            if (snapshot.empty()) { std::cerr << "Unable to load demo data: " << demo_file << "\n"; return 2; }
            std::cout << "[gbfs_ingest] Published labelled synthetic fallback.\n";
        } else {
            std::cout << "[gbfs_ingest] Published GBFS snapshot from " << successful_url << ".\n";
        }
        if (!network.publish(snapshot)) std::cerr << "[gbfs_ingest] Snapshot publish failed (shared payload size limit).\n";
        if (!snapshot_output.empty() && !bs::write_text_file(snapshot_output, snapshot)) {
            std::cerr << "[gbfs_ingest] Unable to write snapshot output: " << snapshot_output << "\n";
            curl_global_cleanup();
            return 3;
        }
        if (once) break;
        for (int elapsed = 0; elapsed < interval * 10 && !g_stop.load(); ++elapsed) bs::sleep_ms(100);
    } while (!g_stop.load());
    curl_global_cleanup();
    return 0;
}
