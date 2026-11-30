#include "../common/common.hpp"
#include "../common/shared_json.hpp"
#include "../common/ipc.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <chrono>
#include <csignal>
#include <cmath>
#include <cstring>
#include <iostream>
#include <pthread.h>
#include <sched.h>
#include <sstream>
#include <thread>
#include <vector>

namespace {
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }

struct Port {
    int id = 0;
    std::string state = "EMPTY_READY";
    std::string previous_state = "EMPTY_READY";
    std::string fault = "";
    bool charger_enabled = false;
    double battery_percent = 80.0;
    double temperature_c = 28.0;
    double charging_kw = 0.0;
};

class Simulator {
public:
    Simulator() { ports_.reserve(120); execution_samples_.reserve(1000); events_.reserve(12); reset(); }

    std::string handle(const std::string& request) {
        // IPC worker parses JSON and copies it into a bounded SPSC command queue.
        // The controller thread is the only owner of mutable simulator state.
        auto* raw = bs::parse_json(request);
        if (!raw) return R"({"ok":false,"error":"Invalid JSON command"})";
        Command command;
        const auto action = bs::json_string(raw, "action");
        if (action == "ping") {
            json_object_put(raw);
            return R"({"ok":true,"ready":true,"service":"smart_dock_sim"})";
        }
        bool supported = true;
        if (action == "configure") {
            command.type = CommandType::Configure;
            command.base_dock_count = std::clamp(static_cast<int>(bs::json_integer(raw, "base_dock_count", 20)), 4, 100);
            command.additional_docks = std::clamp(static_cast<int>(bs::json_integer(raw, "additional_docks", 0)), 0, 20);
            command.charger_ratio = std::clamp(bs::json_number(raw, "charger_ratio", 0.35), 0.0, 1.0);
            command.power_cap_kw = std::clamp(bs::json_number(raw, "power_cap_kw", 2.0), 0.5, 25.0);
            command.demand_multiplier = std::clamp(bs::json_number(raw, "demand_multiplier", 1.0), 1.0, 3.0);
            command.fault_rate_percent = std::clamp(static_cast<int>(bs::json_integer(raw, "fault_rate_percent", 0)), 0, 100);
            command.ambient_temp_c = std::clamp(bs::json_number(raw, "ambient_temp_c", 28.0), 15.0, 60.0);
        } else if (action == "simulate_arrival") {
            command.type = CommandType::SimulateArrival;
            command.port_id = static_cast<int>(bs::json_integer(raw, "port_id", 14));
        } else if (action == "request_release") {
            command.type = CommandType::RequestRelease;
            command.port_id = static_cast<int>(bs::json_integer(raw, "port_id", 1));
        } else if (action == "simulate_rental_request") {
            command.type = CommandType::SimulateRentalRequest;
        } else if (action == "simulate_dock_return") {
            command.type = CommandType::SimulateDockReturn;
        } else if (action == "inject_fault") {
            command.type = CommandType::InjectFault;
            command.port_id = static_cast<int>(bs::json_integer(raw, "port_id", 7));
            copy_text(command.fault.data(), command.fault.size(), bs::json_string(raw, "fault", "jammed_latch"));
        } else if (action == "clear_fault") {
            command.type = CommandType::ClearFault;
            command.port_id = static_cast<int>(bs::json_integer(raw, "port_id", 7));
        } else if (action == "run_signature_scenario") {
            command.type = CommandType::RunSignatureScenario;
            command.base_dock_count = std::clamp(static_cast<int>(bs::json_integer(raw, "base_dock_count", 20)), 4, 100);
            command.additional_docks = std::clamp(static_cast<int>(bs::json_integer(raw, "additional_docks", 0)), 0, 20);
            command.charger_ratio = std::clamp(bs::json_number(raw, "charger_ratio", 0.35), 0.0, 1.0);
            command.power_cap_kw = std::clamp(bs::json_number(raw, "power_cap_kw", 2.0), 0.5, 25.0);
            command.ambient_temp_c = std::clamp(bs::json_number(raw, "ambient_temp_c", 28.0), 15.0, 60.0);
            command.demand_multiplier = std::clamp(bs::json_number(raw, "demand_multiplier", 2.0), 1.0, 3.0);
            command.fault_rate_percent = std::clamp(static_cast<int>(bs::json_integer(raw, "fault_rate_percent", 5)), 0, 100);
            copy_text(command.station_id.data(), command.station_id.size(), bs::json_string(raw, "station_id", "DEMO-001"));
        } else if (action == "stop_scenario") {
            command.type = CommandType::StopScenario;
        } else if (action == "reset") {
            command.type = CommandType::Reset;
        } else {
            supported = false;
        }
        json_object_put(raw);
        if (!supported) return R"({"ok":false,"error":"Unknown simulator command"})";

        const auto head = command_head_.load(std::memory_order_relaxed);
        const auto tail = command_tail_.load(std::memory_order_acquire);
        if (head - tail >= command_queue_.size()) return R"({"ok":false,"error":"Controller command queue is full"})";
        command.command_id = next_command_id_.fetch_add(1, std::memory_order_relaxed) + 1;
        command_queue_[head % command_queue_.size()] = command;
        command_head_.store(head + 1, std::memory_order_release);

        auto* response = json_object_new_object();
        json_object_object_add(response, "ok", json_object_new_boolean(true));
        json_object_object_add(response, "accepted", json_object_new_boolean(true));
        json_object_object_add(response, "command_id", json_object_new_int64(static_cast<int64_t>(command.command_id)));
        json_object_object_add(response, "message", json_object_new_string("Command queued for the next controller cycle."));
        const auto result = bs::json_to_string(response); json_object_put(response);
        return result;
    }

    std::string snapshot() {
        // Snapshot serialization is called by the controller thread after its tick.
        return bs::json_to_string(make_state_unlocked());
    }

    void set_scheduler_result(bool applied, int priority, const std::string& policy) {
        scheduler_applied_ = applied;
        scheduler_priority_ = applied ? priority : 0;
        scheduler_policy_ = policy;
    }

    void set_period_ms(int period_ms) { configured_period_ms_ = period_ms; }

    void tick(double elapsed_ms, double jitter_us, double execution_us) {
        process_pending_commands();
        ++tick_count_;
        last_execution_us_ = execution_us;
        max_execution_us_ = std::max(max_execution_us_, execution_us);
        max_jitter_us_ = std::max(max_jitter_us_, jitter_us);
        if (elapsed_ms > configured_period_ms_ * 1.5) ++deadline_misses_;
        execution_samples_.push_back(execution_us);
        if (execution_samples_.size() > 1000) execution_samples_.erase(execution_samples_.begin());

        const int chargers = static_cast<int>(std::round(ports_.size() * charger_ratio_));
        int active_count = 0;
        for (auto& p : ports_) {
            p.charger_enabled = p.id <= chargers;
            if (!p.charger_enabled && (p.state == "CHARGING_ACTIVE" || p.state == "CHARGING_THROTTLED")) {
                p.state = "OCCUPIED_LOCKED";
                p.charging_kw = 0.0;
            }
            if (p.charger_enabled && (p.state == "CHARGING_ACTIVE" || p.state == "CHARGING_THROTTLED") && p.battery_percent < 99.5 && p.state != "FAULT_ISOLATED") ++active_count;
        }
        const double per_port_requested = 0.25 * demand_multiplier_;
        const double requested_kw = active_count * per_port_requested;
        power_requested_kw_ = requested_kw;
        const bool power_limited = requested_kw > power_cap_kw_;
        const double share = active_count > 0 ? power_cap_kw_ / active_count : 0.0;
        for (auto& p : ports_) {
            if (p.state == "FAULT_ISOLATED") { p.charging_kw = 0; continue; }
            if (p.state == "CHARGING_ACTIVE" || p.state == "CHARGING_THROTTLED") {
                const bool thermal = p.temperature_c + (ambient_temp_c_ - 25.0) * 0.25 >= 45.0;
                if (power_limited || thermal || (p.charging_kw == 0.0 && power_cap_kw_ < 0.5)) {
                    if (p.state != "CHARGING_THROTTLED") ++power_throttling_events_;
                    p.state = "CHARGING_THROTTLED";
                    p.charging_kw = std::max(0.0, std::min(per_port_requested, share));
                } else {
                    p.state = "CHARGING_ACTIVE";
                    p.charging_kw = per_port_requested;
                }
                p.temperature_c = std::min(62.0, ambient_temp_c_ + p.charging_kw * 8.0);
                p.battery_percent = std::min(100.0, p.battery_percent + p.charging_kw * 0.006);
                if (p.battery_percent >= 99.5) { p.state = "OCCUPIED_LOCKED"; p.charging_kw = 0; }
            } else p.charging_kw = 0;
        }
        power_delivered_kw_ = 0.0;
        for (const auto& p : ports_) power_delivered_kw_ += p.charging_kw;
        total_port_ticks_ += ports_.size();
        for (const auto& p : ports_) if (p.state != "FAULT_ISOLATED") ++available_port_ticks_;
        for (auto& p : ports_) {
            if (p.state == "RELEASE_PENDING" && tick_count_ % 50 == 0) {
                p.state = "EMPTY_READY";
                add_event("Release sequence completed", "Port " + std::to_string(p.id) + " returned to EMPTY_READY.");
            }
        }
        if (tick_count_ % 100 == 0) add_event("Controller heartbeat", "Virtual dock controller completed another 100 execution cycles.");
    }

private:
    enum class CommandType : std::uint8_t { Configure, SimulateArrival, RequestRelease, SimulateRentalRequest, SimulateDockReturn, InjectFault, ClearFault, RunSignatureScenario, StopScenario, Reset };
    struct Command {
        std::uint64_t command_id = 0;
        CommandType type = CommandType::Reset;
        int port_id = 0;
        int base_dock_count = 20;
        int additional_docks = 0;
        int fault_rate_percent = 0;
        double charger_ratio = 0.35;
        double power_cap_kw = 2.0;
        double demand_multiplier = 1.0;
        double ambient_temp_c = 28.0;
        std::array<char, 128> station_id{};
        std::array<char, 64> fault{};
    };
    static constexpr std::size_t kCommandQueueCapacity = 64;
    std::array<Command, kCommandQueueCapacity> command_queue_{};
    std::atomic<std::uint64_t> command_head_{0};
    std::atomic<std::uint64_t> command_tail_{0};
    std::atomic<std::uint64_t> next_command_id_{0};
    std::uint64_t last_command_id_ = 0;
    std::string last_command_status_ = "none";
    std::string last_command_message_ = "No commands processed.";
    bool scheduler_applied_ = false;
    int scheduler_priority_ = 0;
    std::string scheduler_policy_ = "host_default";
    int configured_period_ms_ = 100;
    std::vector<Port> ports_;
    std::vector<double> execution_samples_;
    int base_dock_count_ = 20;
    int additional_docks_ = 0;
    double charger_ratio_ = 0.35;
    double power_cap_kw_ = 2.0;
    double demand_multiplier_ = 1.0;
    int fault_rate_percent_ = 0;
    double ambient_temp_c_ = 28.0;
    bool scenario_active_ = false;
    std::string target_station_id_;
    std::string scenario_name_;
    std::uint64_t tick_count_ = 0;
    std::uint64_t deadline_misses_ = 0;
    double last_execution_us_ = 0;
    double max_execution_us_ = 0;
    double max_jitter_us_ = 0;
    double power_requested_kw_ = 0;
    double power_delivered_kw_ = 0;
    std::uint64_t total_port_ticks_ = 0;
    std::uint64_t available_port_ticks_ = 0;
    std::uint64_t unfulfilled_bike_requests_ = 0;
    std::uint64_t blocked_dock_returns_ = 0;
    std::uint64_t power_throttling_events_ = 0;
    std::vector<std::string> events_;

    static void copy_text(char* destination, std::size_t capacity, const std::string& value) {
        if (capacity == 0) return;
        const auto count = std::min(capacity - 1, value.size());
        std::memcpy(destination, value.data(), count);
        destination[count] = '\0';
    }

    void process_pending_commands() {
        // Single producer (IPC worker), single consumer (controller loop).
        auto tail = command_tail_.load(std::memory_order_relaxed);
        const auto head = command_head_.load(std::memory_order_acquire);
        int processed = 0;
        while (tail < head && processed < 8) {
            const Command command = command_queue_[tail % command_queue_.size()];
            ++tail;
            apply_command(command);
            ++processed;
        }
        command_tail_.store(tail, std::memory_order_release);
    }

    void apply_command(const Command& command) {
        bool ok = true;
        std::string message = "Command applied.";
        switch (command.type) {
        case CommandType::Configure:
            base_dock_count_ = command.base_dock_count;
            additional_docks_ = command.additional_docks;
            charger_ratio_ = command.charger_ratio;
            power_cap_kw_ = command.power_cap_kw;
            demand_multiplier_ = command.demand_multiplier;
            fault_rate_percent_ = command.fault_rate_percent;
            ambient_temp_c_ = command.ambient_temp_c;
            scenario_active_ = false; target_station_id_.clear(); scenario_name_.clear();
            reset_scenario_metrics();
            rebuild_ports(base_dock_count_ + additional_docks_);
            add_event("Configuration updated", "Selected station capacity, additional docks, charger ratio, power cap and demand assumptions were changed.");
            message = "Configuration updated.";
            break;
        case CommandType::SimulateArrival: {
            const int id = command.port_id;
            if (id < 1 || id > static_cast<int>(ports_.size())) { ok = false; message = "Port not found."; break; }
            auto& port = ports_[id - 1];
            if (port.state != "EMPTY_READY") { ok = false; message = "A simulated return requires an EMPTY_READY port."; break; }
            port.battery_percent = 55.0;
            port.state = port.charger_enabled ? "CHARGING_ACTIVE" : "OCCUPIED_LOCKED";
            add_event("Simulated bike return", "A virtual bike was accepted by port " + std::to_string(id) + ".");
            message = "Virtual bike accepted.";
            break;
        }
        case CommandType::RequestRelease: {
            const int id = command.port_id;
            if (id < 1 || id > static_cast<int>(ports_.size())) { ok = false; message = "Port not found."; break; }
            auto& port = ports_[id - 1];
            if (port.state != "OCCUPIED_LOCKED" && port.state != "CHARGING_ACTIVE" && port.state != "CHARGING_THROTTLED") { ok = false; message = "A release request requires an occupied, non-faulted port."; break; }
            port.previous_state = port.state;
            port.state = "RELEASE_PENDING";
            port.charging_kw = 0.0;
            add_event("Release requested", "Port " + std::to_string(id) + " entered RELEASE_PENDING.");
            message = "Virtual release sequence started.";
            break;
        }
        case CommandType::SimulateRentalRequest: {
            auto found = std::find_if(ports_.begin(), ports_.end(), [](const Port& p) {
                return p.state == "OCCUPIED_LOCKED" || p.state == "CHARGING_ACTIVE" || p.state == "CHARGING_THROTTLED";
            });
            if (found == ports_.end()) {
                ++unfulfilled_bike_requests_;
                add_event("Unfulfilled rental request", "No non-faulted rentable virtual bike was available.");
                message = "No rentable virtual bike was available; request recorded as unfulfilled.";
            } else {
                found->previous_state = found->state;
                found->state = "RELEASE_PENDING";
                found->charging_kw = 0.0;
                add_event("Rental request served", "Virtual port " + std::to_string(found->id) + " entered RELEASE_PENDING.");
                message = "Virtual rental request served.";
            }
            break;
        }
        case CommandType::SimulateDockReturn: {
            auto found = std::find_if(ports_.begin(), ports_.end(), [](const Port& p) { return p.state == "EMPTY_READY"; });
            if (found == ports_.end()) {
                ++blocked_dock_returns_;
                add_event("Blocked dock return", "No EMPTY_READY virtual dock was available to accept the returning bike.");
                message = "No returnable virtual dock was available; blocked return recorded.";
            } else {
                found->battery_percent = 55.0;
                found->state = found->charger_enabled ? "CHARGING_ACTIVE" : "OCCUPIED_LOCKED";
                add_event("Dock return accepted", "Virtual bike accepted by port " + std::to_string(found->id) + ".");
                message = "Virtual dock return accepted.";
            }
            break;
        }
        case CommandType::InjectFault:
            ok = inject_fault(command.port_id, command.fault.data()[0] ? command.fault.data() : "jammed_latch");
            message = ok ? "Fault injected and port isolated." : "Port not found or already faulted.";
            break;
        case CommandType::ClearFault:
            ok = clear_fault_unlocked(command.port_id);
            message = ok ? "Fault cleared; port returned to a valid state." : "Port not found or is not isolated.";
            break;
        case CommandType::RunSignatureScenario: {
            target_station_id_ = command.station_id.data()[0] ? command.station_id.data() : "DEMO-001";
            scenario_active_ = true;
            scenario_name_ = "Predicted shortage + simulated dock fault";
            base_dock_count_ = command.base_dock_count;
            additional_docks_ = command.additional_docks;
            charger_ratio_ = command.charger_ratio;
            power_cap_kw_ = command.power_cap_kw;
            ambient_temp_c_ = command.ambient_temp_c;
            demand_multiplier_ = command.demand_multiplier;
            fault_rate_percent_ = command.fault_rate_percent;
            reset_scenario_metrics();
            rebuild_ports(base_dock_count_ + additional_docks_);
            const int requested_faults = static_cast<int>(std::ceil(ports_.size() * fault_rate_percent_ / 100.0));
            std::array<int, 120> occupied_candidates{};
            std::array<int, 120> empty_candidates{};
            int occupied_count = 0, empty_count = 0;
            for (const auto& port : ports_) {
                if (port.state == "OCCUPIED_LOCKED" || port.state == "CHARGING_ACTIVE" || port.state == "CHARGING_THROTTLED" || port.state == "RELEASE_PENDING") occupied_candidates[occupied_count++] = port.id;
                else if (port.state == "EMPTY_READY") empty_candidates[empty_count++] = port.id;
            }
            const int occupied_target = std::min(occupied_count, static_cast<int>(std::ceil(requested_faults * 0.75)));
            int injected = 0;
            for (int i = 0; i < occupied_target && injected < requested_faults; ++i) {
                if (inject_fault(occupied_candidates[i], "jammed_latch")) ++injected;
            }
            for (int i = 0; i < empty_count && injected < requested_faults; ++i) {
                if (inject_fault(empty_candidates[i], "dock_unavailable")) ++injected;
            }
            for (int i = occupied_target; i < occupied_count && injected < requested_faults; ++i) {
                if (inject_fault(occupied_candidates[i], "jammed_latch")) ++injected;
            }
            add_event("Integrated scenario started", "Demand forecast and " + std::to_string(injected) + " virtual bike/dock capacity fault(s) are now linked to " + target_station_id_ + ".");
            message = "Integrated predictive-fault scenario started.";
            break;
        }
        case CommandType::StopScenario:
            scenario_active_ = false; target_station_id_.clear(); scenario_name_.clear();
            for (auto& port : ports_) if (port.state == "FAULT_ISOLATED") clear_fault_unlocked(port.id);
            add_event("Scenario stopped", "Simulation overlay cleared; virtual station returned to its baseline configuration.");
            message = "Scenario stopped.";
            break;
        case CommandType::Reset:
            reset_unlocked();
            message = "Simulator reset to baseline.";
            break;
        }
        last_command_id_ = command.command_id;
        last_command_status_ = ok ? "applied" : "rejected";
        last_command_message_ = message;
        if (!ok) add_event("Command rejected", message);
    }

    void rebuild_ports(int count) {
        count = std::clamp(count, 4, 120);
        ports_.clear();
        for (int i = 1; i <= count; ++i) {
            Port p; p.id = i;
            if (i <= 7) p.state = "OCCUPIED_LOCKED";
            else if (i <= 11) p.state = "CHARGING_ACTIVE";
            else if (i == 12) p.state = "CHARGING_THROTTLED";
            else if (i == 13) p.state = "RELEASE_PENDING";
            else p.state = "EMPTY_READY";
            p.battery_percent = 35.0 + ((i * 11) % 60);
            p.temperature_c = ambient_temp_c_ + (p.state.find("CHARGING") == 0 ? 4.0 : 0.0);
            ports_.push_back(p);
        }
    }

    void reset_unlocked() {
        base_dock_count_ = 20; additional_docks_ = 0; charger_ratio_ = 0.35; power_cap_kw_ = 2.0; demand_multiplier_ = 1.0; fault_rate_percent_ = 0; ambient_temp_c_ = 28;
        scenario_active_ = false; target_station_id_.clear(); scenario_name_.clear(); tick_count_ = 0; deadline_misses_ = 0;
        reset_scenario_metrics();
        last_command_status_ = "none"; last_command_message_ = "No commands processed.";
        last_execution_us_ = 0; max_execution_us_ = 0; max_jitter_us_ = 0; power_requested_kw_ = 0; power_delivered_kw_ = 0; total_port_ticks_ = 0; available_port_ticks_ = 0; execution_samples_.clear(); events_.clear();
        rebuild_ports(base_dock_count_); add_event("Simulator reset", "Baseline 20-port virtual station initialized.");
    }
    void reset() { reset_unlocked(); }

    void reset_scenario_metrics() {
        // Capacity and service metrics are scoped to the current configuration/scenario.
        // Controller lifetime diagnostics (tick count, jitter and deadline misses) remain cumulative.
        unfulfilled_bike_requests_ = 0;
        blocked_dock_returns_ = 0;
        power_throttling_events_ = 0;
        total_port_ticks_ = 0;
        available_port_ticks_ = 0;
        power_requested_kw_ = 0.0;
        power_delivered_kw_ = 0.0;
    }

    bool inject_fault(int id, const std::string& fault) {
        if (id < 1 || id > static_cast<int>(ports_.size())) return false;
        auto& p = ports_[id - 1];
        if (p.state == "FAULT_ISOLATED") return false;
        p.previous_state = p.state; p.state = "FAULT_ISOLATED"; p.fault = fault; p.charging_kw = 0;
        add_event("Dock fault isolated", "Port " + std::to_string(id) + " isolated: " + fault + ".");
        return true;
    }
    bool clear_fault(int id) {
        if (id < 1 || id > static_cast<int>(ports_.size())) return false;
        return clear_fault_unlocked(id);
    }
    bool clear_fault_unlocked(int id) {
        if (id < 1 || id > static_cast<int>(ports_.size())) return false;
        auto& p = ports_[id - 1]; if (p.state != "FAULT_ISOLATED") return false;
        p.state = p.previous_state.empty() ? "EMPTY_READY" : p.previous_state;
        p.fault.clear(); p.charging_kw = 0;
        add_event("Dock fault cleared", "Port " + std::to_string(id) + " returned to " + p.state + ".");
        return true;
    }
    void add_event(const std::string& title, const std::string& detail) {
        std::ostringstream s; s << bs::now_utc() << " | " << title << " | " << detail;
        events_.insert(events_.begin(), s.str()); if (events_.size() > 12) events_.resize(12);
    }

    json_object* make_state_unlocked() {
        int empty = 0, occupied = 0, charging = 0, throttled = 0, faulted = 0, blocked = 0;
        json_object* ports = json_object_new_array();
        for (const auto& p : ports_) {
            if (p.state == "EMPTY_READY") ++empty;
            if (p.state == "OCCUPIED_LOCKED" || p.state == "RELEASE_PENDING") ++occupied;
            if (p.state == "CHARGING_ACTIVE") ++charging;
            if (p.state == "CHARGING_THROTTLED") ++throttled;
            if (p.state == "FAULT_ISOLATED") {
                ++faulted;
                if (p.previous_state == "OCCUPIED_LOCKED" || p.previous_state == "RELEASE_PENDING" || p.previous_state.find("CHARGING") == 0) ++blocked;
            }
            auto* o = json_object_new_object();
            json_object_object_add(o, "port_id", json_object_new_int(p.id));
            json_object_object_add(o, "state", json_object_new_string(p.state.c_str()));
            json_object_object_add(o, "previous_state", json_object_new_string(p.previous_state.c_str()));
            json_object_object_add(o, "fault", json_object_new_string(p.fault.c_str()));
            json_object_object_add(o, "battery_percent", json_object_new_double(p.battery_percent));
            json_object_object_add(o, "temperature_c", json_object_new_double(p.temperature_c));
            json_object_object_add(o, "charging_kw", json_object_new_double(p.charging_kw));
            json_object_array_add(ports, o);
        }
        int blocked_docks = 0, electric_bikes = 0, ready_electric_bikes = 0;
        double electric_battery_total = 0.0;
        for (const auto& port : ports_) {
            if (port.state == "FAULT_ISOLATED" && port.previous_state == "EMPTY_READY") ++blocked_docks;
            const bool has_bike = port.state == "OCCUPIED_LOCKED" || port.state == "RELEASE_PENDING" || port.state == "CHARGING_ACTIVE" || port.state == "CHARGING_THROTTLED";
            if (port.charger_enabled && has_bike && port.state != "FAULT_ISOLATED") {
                ++electric_bikes;
                electric_battery_total += port.battery_percent;
                if (port.battery_percent >= 80.0) ++ready_electric_bikes;
            }
        }
        json_object* root = json_object_new_object();
        json_object_object_add(root, "source", json_object_new_string("simulation_synthetic"));
        json_object_object_add(root, "synthetic", json_object_new_boolean(true));
        json_object_object_add(root, "updated_at", json_object_new_string(bs::now_utc().c_str()));
        json_object_object_add(root, "scenario_active", json_object_new_boolean(scenario_active_));
        json_object_object_add(root, "scenario_name", json_object_new_string(scenario_name_.c_str()));
        json_object_object_add(root, "target_station_id", json_object_new_string(target_station_id_.c_str()));
        json_object_object_add(root, "dock_count", json_object_new_int(static_cast<int>(ports_.size())));
        json_object_object_add(root, "base_dock_count", json_object_new_int(base_dock_count_));
        json_object_object_add(root, "additional_docks", json_object_new_int(additional_docks_));
        json_object_object_add(root, "charger_ratio", json_object_new_double(charger_ratio_));
        json_object_object_add(root, "power_cap_kw", json_object_new_double(power_cap_kw_));
        json_object_object_add(root, "demand_multiplier", json_object_new_double(demand_multiplier_));
        json_object_object_add(root, "fault_rate_percent", json_object_new_int(fault_rate_percent_));
        json_object_object_add(root, "last_command_id", json_object_new_int64(static_cast<int64_t>(last_command_id_)));
        json_object_object_add(root, "last_command_status", json_object_new_string(last_command_status_.c_str()));
        json_object_object_add(root, "last_command_message", json_object_new_string(last_command_message_.c_str()));
        json_object_object_add(root, "ambient_temp_c", json_object_new_double(ambient_temp_c_));
        json_object_object_add(root, "empty_ports", json_object_new_int(empty));
        json_object_object_add(root, "occupied_ports", json_object_new_int(occupied));
        json_object_object_add(root, "charging_ports", json_object_new_int(charging));
        json_object_object_add(root, "throttled_ports", json_object_new_int(throttled));
        json_object_object_add(root, "faulted_ports", json_object_new_int(faulted));
        json_object_object_add(root, "blocked_bikes", json_object_new_int(blocked));
        json_object_object_add(root, "blocked_docks", json_object_new_int(blocked_docks));
        json_object_object_add(root, "unfulfilled_bike_requests", json_object_new_int64(static_cast<int64_t>(unfulfilled_bike_requests_)));
        json_object_object_add(root, "blocked_dock_returns", json_object_new_int64(static_cast<int64_t>(blocked_dock_returns_)));
        json_object_object_add(root, "power_throttling_events", json_object_new_int64(static_cast<int64_t>(power_throttling_events_)));
        json_object_object_add(root, "electric_bikes_in_service", json_object_new_int(electric_bikes));
        json_object_object_add(root, "electric_bikes_ready", json_object_new_int(ready_electric_bikes));
        json_object_object_add(root, "average_ebike_charge_readiness_percent", electric_bikes > 0 ? json_object_new_double(100.0 * ready_electric_bikes / electric_bikes) : json_object_new_null());
        json_object_object_add(root, "average_ebike_battery_percent", electric_bikes > 0 ? json_object_new_double(electric_battery_total / electric_bikes) : json_object_new_null());
        json_object_object_add(root, "ebike_readiness_threshold_percent", json_object_new_double(80.0));
        json_object_object_add(root, "power_requested_kw", json_object_new_double(power_requested_kw_));
        json_object_object_add(root, "power_delivered_kw", json_object_new_double(power_delivered_kw_));
        json_object_object_add(root, "effective_uptime_percent", json_object_new_double(total_port_ticks_ > 0 ? 100.0 * static_cast<double>(available_port_ticks_) / static_cast<double>(total_port_ticks_) : 100.0));
        json_object_object_add(root, "controller", json_object_new_object());
        json_object* controller = bs::json_get(root, "controller");
        json_object_object_add(controller, "process", json_object_new_string("smart_dock_sim"));
        json_object_object_add(controller, "tick_count", json_object_new_int64(static_cast<int64_t>(tick_count_)));
        json_object_object_add(controller, "deadline_misses", json_object_new_int64(static_cast<int64_t>(deadline_misses_)));
        json_object_object_add(controller, "last_execution_us", json_object_new_double(last_execution_us_));
        json_object_object_add(controller, "max_execution_us", json_object_new_double(max_execution_us_));
        json_object_object_add(controller, "max_jitter_us", json_object_new_double(max_jitter_us_));
        json_object_object_add(controller, "configured_period_ms", json_object_new_int(configured_period_ms_));
        json_object_object_add(controller, "scheduler_policy", json_object_new_string(scheduler_policy_.c_str()));
        json_object_object_add(controller, "scheduler_applied", json_object_new_boolean(scheduler_applied_));
        json_object_object_add(controller, "scheduler_priority", json_object_new_int(scheduler_priority_));
        json_object_object_add(root, "ports", ports);
        json_object* events = json_object_new_array();
        for (const auto& event : events_) json_object_array_add(events, json_object_new_string(event.c_str()));
        json_object_object_add(root, "events", events);
        return root;
    }
};

struct SchedulerConfiguration { bool applied = false; int priority = 0; std::string policy = "host_default"; };

SchedulerConfiguration configure_scheduler() {
#ifdef __QNXNTO__
    int priority = 10;
    if (const char* env = std::getenv("BS_CONTROLLER_PRIORITY")) priority = std::atoi(env);
    const int min_priority = sched_get_priority_min(SCHED_FIFO);
    const int max_priority = sched_get_priority_max(SCHED_FIFO);
    if (min_priority >= 0 && max_priority >= min_priority) priority = std::clamp(priority, min_priority, max_priority);
    sched_param param{}; param.sched_priority = priority;
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &param) != 0) {
        std::cerr << "[smart_dock_sim] Could not set SCHED_FIFO priority; continuing with inherited scheduling.\n";
        return {false, 0, "inherited"};
    }
    return {true, priority, "SCHED_FIFO"};
#else
    std::cout << "[smart_dock_sim] Linux development mode: QNX scheduling policy is not active.\n";
    return {false, 0, "host_default"};
#endif
}
}

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal); std::signal(SIGTERM, on_signal);
    int period_ms = 100;
    for (int i = 1; i < argc; ++i) if (std::string(argv[i]) == "--period-ms" && i + 1 < argc) period_ms = std::clamp(std::atoi(argv[++i]), 20, 1000);
    bs::SharedJson simulator("/bike_station_simulator");
    if (!simulator.valid()) { std::cerr << "Unable to open simulator shared memory\n"; return 2; }
    Simulator controller;
    std::atomic<bool> ipc_stop{false};
    std::thread ipc_thread([&] { bs::ipc_serve("smart_dock_sim", [&](const std::string& req) { return controller.handle(req); }, ipc_stop); });
    controller.set_period_ms(period_ms);
    const auto scheduler = configure_scheduler();
    controller.set_scheduler_result(scheduler.applied, scheduler.priority, scheduler.policy);
    std::cout << "[smart_dock_sim] Virtual dock controller started; period=" << period_ms << "ms.\n";
    auto next = std::chrono::steady_clock::now();
    auto last = next;
    double previous_exec_us = 0.0;
    while (!g_stop.load()) {
        next += std::chrono::milliseconds(period_ms);
        std::this_thread::sleep_until(next);
        const auto start = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double, std::milli>(start - last).count();
        const double jitter = std::abs(elapsed - period_ms) * 1000.0;
        controller.tick(elapsed, jitter, previous_exec_us);
        const auto end = std::chrono::steady_clock::now();
        previous_exec_us = std::chrono::duration<double, std::micro>(end - start).count();
        simulator.publish(controller.snapshot());
        last = start;
    }
    ipc_stop.store(true);
    ipc_thread.detach();
    return 0;
}
