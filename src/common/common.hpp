#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <json-c/json.h>

namespace bs {

constexpr std::size_t kSharedPayloadBytes = 2 * 1024 * 1024;

std::string now_utc();
std::string read_text_file(const std::string& path);
bool write_text_file(const std::string& path, const std::string& content);
std::string json_string(json_object* obj, const char* key, const std::string& fallback = "");
double json_number(json_object* obj, const char* key, double fallback = 0.0);
long long json_integer(json_object* obj, const char* key, long long fallback = 0);
bool json_boolean(json_object* obj, const char* key, bool fallback = false);
json_object* json_get(json_object* obj, const char* key);
std::string json_to_string(json_object* obj);
json_object* parse_json(const std::string& value);
std::string lower(std::string value);
void sleep_ms(int ms);

using IpcHandler = std::function<std::string(const std::string&)>;
std::string ipc_request(const std::string& service, const std::string& payload, int timeout_ms = 1500);
void ipc_serve(const std::string& service, IpcHandler handler, std::atomic<bool>& stop_flag);

} // namespace bs
