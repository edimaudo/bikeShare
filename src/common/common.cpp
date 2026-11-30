#include "common.hpp"

#include <chrono>
#include <cctype>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <thread>

namespace bs {

std::string now_utc() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    std::ostringstream out;
    out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
}

std::string read_text_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

bool write_text_file(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << content;
    return static_cast<bool>(out);
}

json_object* json_get(json_object* obj, const char* key) {
    json_object* value = nullptr;
    if (obj && json_object_is_type(obj, json_type_object)) json_object_object_get_ex(obj, key, &value);
    return value;
}

std::string json_string(json_object* obj, const char* key, const std::string& fallback) {
    json_object* value = json_get(obj, key);
    if (!value || json_object_is_type(value, json_type_null)) return fallback;
    if (json_object_is_type(value, json_type_string)) return json_object_get_string(value);
    if (json_object_is_type(value, json_type_int) || json_object_is_type(value, json_type_double)) return json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN);
    return fallback;
}

double json_number(json_object* obj, const char* key, double fallback) {
    json_object* value = json_get(obj, key);
    if (!value || json_object_is_type(value, json_type_null)) return fallback;
    if (json_object_is_type(value, json_type_int) || json_object_is_type(value, json_type_double)) return json_object_get_double(value);
    if (json_object_is_type(value, json_type_string)) {
        try { return std::stod(json_object_get_string(value)); } catch (...) { return fallback; }
    }
    return fallback;
}

long long json_integer(json_object* obj, const char* key, long long fallback) {
    json_object* value = json_get(obj, key);
    if (!value || json_object_is_type(value, json_type_null)) return fallback;
    if (json_object_is_type(value, json_type_int) || json_object_is_type(value, json_type_double)) return json_object_get_int64(value);
    if (json_object_is_type(value, json_type_string)) {
        try { return std::stoll(json_object_get_string(value)); } catch (...) { return fallback; }
    }
    return fallback;
}

bool json_boolean(json_object* obj, const char* key, bool fallback) {
    json_object* value = json_get(obj, key);
    if (!value || json_object_is_type(value, json_type_null)) return fallback;
    if (json_object_is_type(value, json_type_boolean)) return json_object_get_boolean(value) != 0;
    if (json_object_is_type(value, json_type_int)) return json_object_get_int(value) != 0;
    if (json_object_is_type(value, json_type_string)) {
        const auto s = lower(json_object_get_string(value));
        return s == "true" || s == "1" || s == "yes";
    }
    return fallback;
}

std::string json_to_string(json_object* obj) {
    if (!obj) return "{}";
    return json_object_to_json_string_ext(obj, JSON_C_TO_STRING_PLAIN);
}

json_object* parse_json(const std::string& value) {
    json_tokener* tok = json_tokener_new();
    if (!tok) return nullptr;
    json_object* obj = json_tokener_parse_ex(tok, value.c_str(), static_cast<int>(value.size()));
    const auto err = json_tokener_get_error(tok);
    json_tokener_free(tok);
    if (err != json_tokener_success) {
        if (obj) json_object_put(obj);
        return nullptr;
    }
    return obj;
}

std::string lower(std::string value) {
    for (auto& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

} // namespace bs
