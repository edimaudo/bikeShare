#include "../common/common.hpp"
#include "../common/shared_json.hpp"
#include "../common/ipc.hpp"

#include <arpa/inet.h>
#include <algorithm>
#include <cstdlib>
#include <csignal>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <deque>
#include <vector>
#include <netinet/in.h>
#include <sstream>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {
std::atomic<bool> g_stop{false};
std::atomic<int> g_active_clients{0};
constexpr int kMaxActiveClients = 16;
constexpr std::size_t kMaxRequestBytes = 1024U * 1024U;
constexpr std::size_t kMaxBodyBytes = 256U * 1024U;
void on_signal(int) { g_stop.store(true); }

bool has_suffix(const std::string& value, const std::string& suffix) {
    return value.size() >= suffix.size() && value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}
std::string mime_type(const std::string& path) {
    if (has_suffix(path, ".html")) return "text/html; charset=utf-8";
    if (has_suffix(path, ".css")) return "text/css; charset=utf-8";
    if (has_suffix(path, ".js")) return "application/javascript; charset=utf-8";
    if (has_suffix(path, ".svg")) return "image/svg+xml";
    if (has_suffix(path, ".json")) return "application/json; charset=utf-8";
    if (has_suffix(path, ".png")) return "image/png";
    if (has_suffix(path, ".ico")) return "image/x-icon";
    return "application/octet-stream";
}

bool send_all(int fd, const std::string& text) {
    std::size_t sent = 0;
    while (sent < text.size()) {
        const auto n = send(fd, text.data() + sent, text.size() - sent, 0);
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

std::string http_response(int status, const std::string& reason, const std::string& type, const std::string& body) {
    std::ostringstream out;
    out << "HTTP/1.1 " << status << " " << reason << "\r\n";
    out << "Content-Type: " << type << "\r\n";
    out << "Content-Length: " << body.size() << "\r\n";
    out << "Cache-Control: no-store\r\n";
    out << "Connection: close\r\n\r\n";
    out << body;
    return out.str();
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream out; out << in.rdbuf(); return out.str();
}


struct PersistentState {
    std::mutex mutex;
    std::string directory = ".run/state";
};

std::string state_path(const PersistentState& state, const std::string& filename) {
    return state.directory + "/" + filename;
}

json_object* read_jsonl_array_locked(const std::string& path, std::size_t limit = 500) {
    std::ifstream input(path);
    std::deque<std::string> lines;
    std::string line;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        lines.push_back(line);
        while (lines.size() > limit) lines.pop_front();
    }
    json_object* array = json_object_new_array();
    for (const auto& item : lines) {
        json_object* record = bs::parse_json(item);
        if (record && json_object_is_type(record, json_type_object)) json_object_array_add(array, record);
        else if (record) json_object_put(record);
    }
    return array;
}

bool append_jsonl(PersistentState& state, const std::string& filename, json_object* record, std::string& error) {
    std::lock_guard<std::mutex> guard(state.mutex);
    try { std::filesystem::create_directories(state.directory); }
    catch (const std::exception& exc) { error = exc.what(); return false; }
    std::ofstream output(state_path(state, filename), std::ios::app);
    if (!output) { error = "Unable to open the application state file for writing."; return false; }
    output << bs::json_to_string(record) << '\n';
    output.flush();
    if (!output.good()) { error = "Unable to persist the application state record."; return false; }
    return true;
}

std::string read_jsonl(PersistentState& state, const std::string& filename) {
    std::lock_guard<std::mutex> guard(state.mutex);
    json_object* array = read_jsonl_array_locked(state_path(state, filename));
    const auto result = bs::json_to_string(array);
    json_object_put(array);
    return result;
}

json_object* find_jsonl_record(PersistentState& state, const std::string& filename,
                               const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> guard(state.mutex);
    json_object* array = read_jsonl_array_locked(state_path(state, filename));
    json_object* found = nullptr;
    for (std::size_t i = 0; i < json_object_array_length(array); ++i) {
        json_object* record = json_object_array_get_idx(array, i);
        json_object* field = nullptr;
        if (json_object_object_get_ex(record, key.c_str(), &field) && field &&
            json_object_is_type(field, json_type_string) && value == json_object_get_string(field)) {
            found = json_object_get(record);
        }
    }
    json_object_put(array);
    return found;
}

bool json_response_ok(const std::string& body) {
    json_object* parsed = bs::parse_json(body);
    const bool ok = parsed && bs::json_boolean(parsed, "ok", false);
    if (parsed) json_object_put(parsed);
    return ok;
}

std::string json_error_response(const std::string& error) {
    json_object* obj = json_object_new_object();
    json_object_object_add(obj, "ok", json_object_new_boolean(false));
    json_object_object_add(obj, "error", json_object_new_string(error.c_str()));
    const auto body = bs::json_to_string(obj);
    json_object_put(obj);
    return body;
}

std::string save_recommendation_decision(PersistentState& state, const std::string& body, const std::string& analytics_json) {
    json_object* input = bs::parse_json(body);
    if (!input || !json_object_is_type(input, json_type_object)) {
        if (input) json_object_put(input);
        return json_error_response("A JSON decision object is required.");
    }
    const std::string recommendation_id = bs::json_string(input, "recommendation_id");
    const std::string decision = bs::json_string(input, "decision");
    const std::string note = bs::json_string(input, "note");
    json_object_put(input);
    if (recommendation_id.empty() || recommendation_id.size() > 220)
        return json_error_response("A valid recommendation_id is required.");
    if (decision != "reviewed" && decision != "accepted" && decision != "declined")
        return json_error_response("Decision must be reviewed, accepted or declined.");
    if (note.size() > 240) return json_error_response("Decision note must be 240 characters or fewer.");

    json_object* analytics = bs::parse_json(analytics_json);
    json_object* recommendations = bs::json_get(analytics, "recommendations");
    json_object* selected_recommendation = nullptr;
    if (recommendations && json_object_is_type(recommendations, json_type_array)) {
        for (std::size_t i = 0; i < json_object_array_length(recommendations); ++i) {
            json_object* candidate = json_object_array_get_idx(recommendations, i);
            if (bs::json_string(candidate, "recommendation_id") == recommendation_id) {
                selected_recommendation = candidate;
                break;
            }
        }
    }
    if (!selected_recommendation) {
        if (analytics) json_object_put(analytics);
        return json_error_response("The recommendation is no longer in the current optimization results. Refresh before recording a decision.");
    }

    json_object* record = json_object_new_object();
    json_object_object_add(record, "recommendation_id", json_object_new_string(recommendation_id.c_str()));
    json_object_object_add(record, "decision", json_object_new_string(decision.c_str()));
    json_object_object_add(record, "note", json_object_new_string(note.c_str()));
    json_object_object_add(record, "created_at", json_object_new_string(bs::now_utc().c_str()));
    json_object_object_add(record, "source", json_object_new_string("operator_review"));
    json_object_object_add(record, "recommendation_type", json_object_new_string(bs::json_string(selected_recommendation, "recommendation_type").c_str()));
    json_object_object_add(record, "donor_station_id", json_object_new_string(bs::json_string(selected_recommendation, "donor_station_id").c_str()));
    json_object_object_add(record, "recipient_station_id", json_object_new_string(bs::json_string(selected_recommendation, "recipient_station_id").c_str()));
    json_object_object_add(record, "donor_station_name", json_object_new_string(bs::json_string(selected_recommendation, "donor_station_name").c_str()));
    json_object_object_add(record, "recipient_station_name", json_object_new_string(bs::json_string(selected_recommendation, "recipient_station_name").c_str()));
    json_object_put(analytics);
    std::string error;
    const bool saved = append_jsonl(state, "recommendation_decisions.jsonl", record, error);
    const std::string record_text = bs::json_to_string(record);
    json_object_put(record);
    if (!saved) return json_error_response(error);
    json_object* response = bs::parse_json(record_text);
    json_object_object_add(response, "ok", json_object_new_boolean(true));
    const auto output = bs::json_to_string(response);
    json_object_put(response);
    return output;
}

std::string save_scenario(PersistentState& state, const std::string& body,
                          const std::string& simulator_json, const std::string& network_json) {
    json_object* input = bs::parse_json(body);
    if (!input || !json_object_is_type(input, json_type_object)) {
        if (input) json_object_put(input);
        return json_error_response("A JSON scenario-save object is required.");
    }
    std::string name = bs::json_string(input, "name");
    json_object_put(input);
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front()))) name.erase(name.begin());
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) name.pop_back();
    if (name.empty() || name.size() > 60) return json_error_response("Scenario name must contain 1–60 characters.");

    json_object* sim = bs::parse_json(simulator_json);
    if (!sim) return json_error_response("Simulator state is not available yet.");
    json_object* record = json_object_new_object();
    static std::atomic<unsigned long long> sequence{0};
    const auto id = "scenario-" + std::to_string(std::time(nullptr)) + "-" + std::to_string(sequence.fetch_add(1));
    json_object_object_add(record, "scenario_id", json_object_new_string(id.c_str()));
    json_object_object_add(record, "name", json_object_new_string(name.c_str()));
    json_object_object_add(record, "created_at", json_object_new_string(bs::now_utc().c_str()));
    json_object_object_add(record, "source", json_object_new_string("simulation_synthetic"));
    json_object_object_add(record, "scenario_active", json_object_new_boolean(bs::json_boolean(sim, "scenario_active", false)));
    const char* string_fields[] = {"target_station_id", "scenario_name"};
    for (const auto* field : string_fields) json_object_object_add(record, field, json_object_new_string(bs::json_string(sim, field).c_str()));
    const char* int_fields[] = {"base_dock_count", "additional_docks", "fault_rate_percent", "dock_count", "faulted_ports", "blocked_bikes", "blocked_docks", "unfulfilled_bike_requests", "blocked_dock_returns", "power_throttling_events"};
    for (const auto* field : int_fields) json_object_object_add(record, field, json_object_new_int64(bs::json_integer(sim, field, 0)));
    const char* number_fields[] = {"charger_ratio", "power_cap_kw", "demand_multiplier", "ambient_temp_c", "power_requested_kw", "power_delivered_kw", "effective_uptime_percent"};
    for (const auto* field : number_fields) json_object_object_add(record, field, json_object_new_double(bs::json_number(sim, field, 0.0)));
    json_object* readiness = bs::json_get(sim, "average_ebike_charge_readiness_percent");
    json_object_object_add(record, "average_ebike_charge_readiness_percent", readiness ? json_object_get(readiness) : json_object_new_null());

    json_object* network = bs::parse_json(network_json);
    const std::string target_id = bs::json_string(sim, "target_station_id");
    std::string target_name;
    json_object* target_station = nullptr;
    json_object* station_array = bs::json_get(network, "stations");
    if (station_array && json_object_is_type(station_array, json_type_array)) {
        for (std::size_t i = 0; i < json_object_array_length(station_array); ++i) {
            json_object* station = json_object_array_get_idx(station_array, i);
            if (bs::json_string(station, "station_id") == target_id) { target_station = station; target_name = bs::json_string(station, "name"); break; }
        }
    }
    json_object_object_add(record, "target_station_name", json_object_new_string(target_name.c_str()));
    json_object_object_add(record, "observed_network_source", json_object_new_string(bs::json_string(network, "source", "unavailable").c_str()));
    json_object_object_add(record, "observed_snapshot_timestamp", json_object_new_string(bs::json_string(network, "updated_at").c_str()));
    if (target_station) {
        json_object_object_add(record, "observed_available_bikes", json_object_new_int64(bs::json_integer(target_station, "available_bikes", 0)));
        json_object_object_add(record, "observed_available_docks", json_object_new_int64(bs::json_integer(target_station, "available_docks", 0)));
        json_object_object_add(record, "observed_station_capacity", json_object_new_int64(bs::json_integer(target_station, "capacity", 0)));
        json_object_object_add(record, "observed_is_renting", json_object_new_boolean(bs::json_boolean(target_station, "is_renting", false)));
        json_object_object_add(record, "observed_is_returning", json_object_new_boolean(bs::json_boolean(target_station, "is_returning", false)));
    } else {
        json_object_object_add(record, "observed_available_bikes", json_object_new_null());
        json_object_object_add(record, "observed_available_docks", json_object_new_null());
        json_object_object_add(record, "observed_station_capacity", json_object_new_null());
    }
    json_object_object_add(record, "restore_mode", json_object_new_string("reconfigure_and_rerun"));
    if (network) json_object_put(network);
    json_object_put(sim);

    std::string error;
    const std::string record_text = bs::json_to_string(record);
    const bool saved = append_jsonl(state, "saved_scenarios.jsonl", record, error);
    json_object_put(record);
    if (!saved) return json_error_response(error);
    json_object* response = bs::parse_json(record_text);
    json_object_object_add(response, "ok", json_object_new_boolean(true));
    const auto output = bs::json_to_string(response);
    json_object_put(response);
    return output;
}

std::string load_scenario(PersistentState& state, const std::string& body) {
    json_object* input = bs::parse_json(body);
    if (!input || !json_object_is_type(input, json_type_object)) {
        if (input) json_object_put(input);
        return json_error_response("A JSON scenario-load object is required.");
    }
    const std::string id = bs::json_string(input, "scenario_id");
    json_object_put(input);
    if (id.empty() || id.size() > 120) return json_error_response("A valid scenario_id is required.");
    json_object* saved = find_jsonl_record(state, "saved_scenarios.jsonl", "scenario_id", id);
    if (!saved) return json_error_response("Saved scenario was not found.");
    json_object* command = json_object_new_object();
    const bool active = bs::json_boolean(saved, "scenario_active", false);
    json_object_object_add(command, "action", json_object_new_string(active ? "run_signature_scenario" : "configure"));
    json_object_object_add(command, "station_id", json_object_new_string(bs::json_string(saved, "target_station_id").c_str()));
    const char* int_fields[] = {"base_dock_count", "additional_docks", "fault_rate_percent"};
    for (const auto* field : int_fields) json_object_object_add(command, field, json_object_new_int(static_cast<int>(bs::json_integer(saved, field, 0))));
    const char* number_fields[] = {"charger_ratio", "power_cap_kw", "demand_multiplier", "ambient_temp_c"};
    for (const auto* field : number_fields) json_object_object_add(command, field, json_object_new_double(bs::json_number(saved, field, 0.0)));
    json_object_put(saved);
    const std::string command_result = bs::ipc_request("smart_dock_sim", bs::json_to_string(command));
    json_object_put(command);
    json_object* nested = bs::parse_json(command_result);
    if (!nested || !bs::json_boolean(nested, "ok", false)) {
        if (nested) json_object_put(nested);
        return json_error_response("The simulator did not accept the saved configuration.");
    }
    json_object* response = json_object_new_object();
    json_object_object_add(response, "ok", json_object_new_boolean(true));
    json_object_object_add(response, "scenario_id", json_object_new_string(id.c_str()));
    json_object_object_add(response, "simulator_command", nested);
    const auto result = bs::json_to_string(response);
    json_object_put(response);
    return result;
}

void handle_client(int fd, const std::string& frontend, bs::SharedJson& network, bs::SharedJson& analytics, bs::SharedJson& simulator, PersistentState& state) {
    std::string request; request.reserve(4096);
    char buffer[8192];
    std::size_t header_end = std::string::npos;
    int content_length = 0;
    bool too_large = false;
    while (request.size() < kMaxRequestBytes) {
        const auto n = recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) break;
        request.append(buffer, static_cast<std::size_t>(n));
        header_end = request.find("\r\n\r\n");
        if (header_end != std::string::npos) {
            const auto headers = request.substr(0, header_end);
            auto pos = headers.find("Content-Length:");
            if (pos == std::string::npos) pos = headers.find("content-length:");
            if (pos != std::string::npos) {
                pos = headers.find(':', pos) + 1;
                try { content_length = std::stoi(headers.substr(pos)); } catch (...) { content_length = -1; }
            }
            if (content_length < 0 || static_cast<std::size_t>(content_length) > kMaxBodyBytes) { too_large = true; break; }
            if (request.size() >= header_end + 4 + static_cast<std::size_t>(std::max(0, content_length))) break;
        }
    }
    if (header_end == std::string::npos) { close(fd); return; }
    if (too_large || request.size() >= kMaxRequestBytes) {
        send_all(fd, http_response(413, "Payload Too Large", "text/plain; charset=utf-8", "Request exceeds the configured limit"));
        close(fd);
        return;
    }
    const auto first_line_end = request.find("\r\n");
    const auto first_line = request.substr(0, first_line_end);
    std::istringstream line(first_line);
    std::string method, path, version; line >> method >> path >> version;
    const auto query = path.find('?'); if (query != std::string::npos) path.resize(query);
    const auto body = request.substr(header_end + 4, std::min(static_cast<std::size_t>(std::max(0, content_length)), request.size() - header_end - 4));
    std::string response;

    if (method == "OPTIONS") {
        response = http_response(204, "No Content", "text/plain", "");
    } else if (method == "GET" && path == "/api/v1/health") {
        auto* obj = json_object_new_object();
        json_object_object_add(obj, "ok", json_object_new_boolean(true));
        json_object_object_add(obj, "app", json_object_new_string("Bike Station"));
        json_object_object_add(obj, "api_version", json_object_new_string("1.0"));
        auto* n = bs::parse_json(network.read()); auto* a = bs::parse_json(analytics.read()); auto* s = bs::parse_json(simulator.read());
        json_object_object_add(obj, "network_source", json_object_new_string(bs::json_string(n, "source", "waiting").c_str()));
        json_object* analytics_stations = bs::json_get(a, "stations");
        json_object* sim_ports = bs::json_get(s, "ports");
        const bool analytics_ready = analytics_stations && json_object_is_type(analytics_stations, json_type_array) && json_object_array_length(analytics_stations) > 0;
        const bool simulator_ready = sim_ports && json_object_is_type(sim_ports, json_type_array) && json_object_array_length(sim_ports) > 0;
        json_object_object_add(obj, "analytics_ready", json_object_new_boolean(analytics_ready));
        json_object_object_add(obj, "simulator_ready", json_object_new_boolean(simulator_ready));
        json_object_object_add(obj, "updated_at", json_object_new_string(bs::now_utc().c_str()));
        if (n) json_object_put(n);
        if (a) json_object_put(a);
        if (s) json_object_put(s);
        response = http_response(200, "OK", "application/json; charset=utf-8", bs::json_to_string(obj)); json_object_put(obj);
    } else if (method == "GET" && path == "/api/v1/network") {
        response = http_response(200, "OK", "application/json; charset=utf-8", network.read());
    } else if (method == "GET" && path == "/api/v1/analytics") {
        response = http_response(200, "OK", "application/json; charset=utf-8", analytics.read());
    } else if (method == "GET" && path == "/api/v1/simulator") {
        response = http_response(200, "OK", "application/json; charset=utf-8", simulator.read());
    } else if (method == "GET" && path == "/api/v1/recommendation-decisions") {
        response = http_response(200, "OK", "application/json; charset=utf-8", read_jsonl(state, "recommendation_decisions.jsonl"));
    } else if (method == "POST" && path == "/api/v1/recommendation-decisions") {
        const auto result = save_recommendation_decision(state, body, analytics.read());
        const bool ok = json_response_ok(result);
        response = http_response(ok ? 201 : 400, ok ? "Created" : "Bad Request", "application/json; charset=utf-8", result);
    } else if (method == "GET" && path == "/api/v1/scenarios") {
        response = http_response(200, "OK", "application/json; charset=utf-8", read_jsonl(state, "saved_scenarios.jsonl"));
    } else if (method == "POST" && path == "/api/v1/scenarios/save") {
        const auto result = save_scenario(state, body, simulator.read(), network.read());
        const bool ok = json_response_ok(result);
        response = http_response(ok ? 201 : 400, ok ? "Created" : "Bad Request", "application/json; charset=utf-8", result);
    } else if (method == "POST" && path == "/api/v1/scenarios/load") {
        const auto result = load_scenario(state, body);
        const bool ok = json_response_ok(result);
        response = http_response(ok ? 200 : 400, ok ? "OK" : "Bad Request", "application/json; charset=utf-8", result);
    } else if (method == "POST" && (path == "/api/v1/simulator/commands" || path == "/api/v1/scenarios")) {
        const auto result = bs::ipc_request("smart_dock_sim", body);
        response = http_response(200, "OK", "application/json; charset=utf-8", result);
    } else if (method == "GET") {
        if (path == "/") path = "/index.html";
        if (path.find("..") != std::string::npos || path.find('\\') != std::string::npos) {
            response = http_response(400, "Bad Request", "text/plain; charset=utf-8", "Invalid path");
        } else {
            const auto file = frontend + path;
            const auto content = read_file(file);
            if (content.empty()) response = http_response(404, "Not Found", "text/plain; charset=utf-8", "Not found");
            else response = http_response(200, "OK", mime_type(file), content);
        }
    } else {
        response = http_response(405, "Method Not Allowed", "text/plain; charset=utf-8", "Method not allowed");
    }
    send_all(fd, response);
    close(fd);
}
}

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal); std::signal(SIGTERM, on_signal);
    int port = 8787;
    std::string bind_address = "127.0.0.1";
    if (const char* env = std::getenv("BS_HTTP_PORT")) port = std::clamp(std::atoi(env), 1024, 65535);
    if (const char* env = std::getenv("BS_HTTP_BIND_ADDRESS")) bind_address = env;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) port = std::clamp(std::atoi(argv[++i]), 1024, 65535);
        else if (arg == "--bind-address" && i + 1 < argc) bind_address = argv[++i];
    }
#ifdef BS_FRONTEND_DIR
    std::string frontend = BS_FRONTEND_DIR;
#else
    std::string frontend = "frontend";
#endif
    if (const char* env = std::getenv("BS_FRONTEND_DIR")) frontend = env;
    if (!frontend.empty() && frontend.back() != '/') frontend += '/';

    in_addr parsed_bind{};
    if (inet_pton(AF_INET, bind_address.c_str(), &parsed_bind) != 1 || (ntohl(parsed_bind.s_addr) >> 24U) != 127U) {
        std::cerr << "This prototype only permits loopback HTTP binding. Use a local browser or a protected SSH tunnel.\n";
        return 2;
    }
    PersistentState persistent_state;
    if (const char* env = std::getenv("BS_STATE_DIR")) persistent_state.directory = env;
    try { std::filesystem::create_directories(persistent_state.directory); }
    catch (const std::exception& exc) { std::cerr << "Unable to create state directory: " << exc.what() << "\n"; return 2; }
    bs::SharedJson network("/bike_station_network"), analytics("/bike_station_analytics"), simulator("/bike_station_simulator");
    if (!network.valid() || !analytics.valid() || !simulator.valid()) { std::cerr << "Unable to open shared memory\n"; return 2; }
    const int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) { std::cerr << "HTTP socket creation failed\n"; return 2; }
    int yes = 1; setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, bind_address.c_str(), &address.sin_addr) != 1) {
        std::cerr << "Invalid IPv4 bind address: " << bind_address << "\n";
        close(server);
        return 2;
    }
    if (bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || listen(server, kMaxActiveClients) != 0) {
        std::cerr << "Unable to bind HTTP port " << port << "\n"; close(server); return 2;
    }
    std::cout << "[bike_station_ui] Serving " << frontend << " at http://" << bind_address << ":" << port << " (max clients=" << kMaxActiveClients << ")\n";
    while (!g_stop.load()) {
        fd_set set; FD_ZERO(&set); FD_SET(server, &set); timeval tv{0, 250000};
        const int ready = select(server + 1, &set, nullptr, nullptr, &tv);
        if (ready <= 0) continue;
        const int client = accept(server, nullptr, nullptr);
        if (client < 0) continue;
        if (g_active_clients.fetch_add(1) >= kMaxActiveClients) {
            g_active_clients.fetch_sub(1);
            send_all(client, http_response(503, "Service Unavailable", "text/plain; charset=utf-8", "Server is at its client limit"));
            close(client);
            continue;
        }
        timeval timeout{5, 0};
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        std::thread([client, frontend, &network, &analytics, &simulator, &persistent_state]() {
            handle_client(client, frontend, network, analytics, simulator, persistent_state);
            g_active_clients.fetch_sub(1);
        }).detach();
    }
    close(server);
    return 0;
}
