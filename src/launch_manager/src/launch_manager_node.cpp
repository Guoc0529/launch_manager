/**
 * @file launch_manager_node.cpp
 * @brief Launch Manager Server - on-demand launcher driven by /diagnostics heartbeats.
 *
 * 设计原则:
 *   - 不在启动时自动拉起任何模块。
 *   - "Start" 命令: 扫描 /diagnostics 心跳，只对离线模块执行拉起。
 *   - 在线判定依据 heartbeat_timeout_sec_ 窗口内是否有心跳上报。
 *   - Stop / Restart 仍基于 PID 终止/重启（需要进程句柄）。
 */

#include <ros/ros.h>
#include <diagnostic_msgs/DiagnosticArray.h>
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>
#include <wait.h>
#include <cstdlib>
#include <thread>
#include <mutex>
#include <atomic>
#include <vector>
#include <string>
#include <algorithm>
#include <chrono>
#include "launch_manager/LaunchControl.h"

class LaunchManager {
private:
    struct LaunchItem {
        std::string name;
        std::string workspace;
        std::string launch_file;
        std::string description;
        bool is_monitor = false;
        bool requires_can_init = false;
    };

    struct ProcessInfo {
        std::string name;
        std::string workspace;
        std::string launch_file;
        pid_t pid;
        ros::Time start_time;
        bool is_alive = false;
    };

    ros::NodeHandle nh_;
    ros::NodeHandle private_nh_;
    ros::ServiceServer service_;

    std::vector<LaunchItem> launch_items_;
    std::vector<ProcessInfo> processes_;

    int launch_interval_ms_;
    int monitor_delay_sec_;
    int health_check_interval_sec_;
    double heartbeat_timeout_sec_;

    std::string param_ns_;

    // Heartbeat-based online tracking (replaces PID-based alive check)
    std::map<std::string, ros::Time> last_heartbeat_map_;
    std::map<std::string, ros::Time> last_launch_time_map_;
    ros::Subscriber diag_sub_;

    // Threading (kept for stopAll / restart PID cleanup)
    std::mutex process_mutex_;

public:
    LaunchManager() : private_nh_("~") {
        param_ns_ = "/launch_manager";

        private_nh_.param<int>("launch_interval_ms", launch_interval_ms_, 500);
        private_nh_.param<int>("monitor_delay_sec", monitor_delay_sec_, 5);
        private_nh_.param<int>("health_check_interval_sec", health_check_interval_sec_, 10);
        private_nh_.param<double>("heartbeat_timeout_sec", heartbeat_timeout_sec_, 3.0);

        if (!loadConfig()) {
            ROS_ERROR("Config load failed!");
            return;
        }

        service_ = nh_.advertiseService("launch_manager", &LaunchManager::handleService, this);
        diag_sub_ = nh_.subscribe("/diagnostics", 200, &LaunchManager::diagnosticsCallback, this);

        ROS_INFO("Launch Manager service ready");
        ROS_INFO("Heartbeat timeout: %.1f sec, monitor delay: %d sec, launch interval: %d ms",
                 heartbeat_timeout_sec_, monitor_delay_sec_, launch_interval_ms_);
    }

    ~LaunchManager() {
        stopAll();
    }

    // -------------------------------------------------------------------------
    //  Heartbeat handling
    // -------------------------------------------------------------------------
    void diagnosticsCallback(const diagnostic_msgs::DiagnosticArray::ConstPtr& msg) {
        for (const auto& status : msg->status) {
            if (status.name == "System Manager") continue; // skip self
            last_heartbeat_map_[status.name] = ros::Time::now();
        }
    }

    /**
     * @brief A module is "online" iff we received a heartbeat from it within
     *        heartbeat_timeout_sec_ seconds.
     */
    bool isModuleOnline(const std::string& name) const {
        auto it = last_heartbeat_map_.find(name);
        if (it == last_heartbeat_map_.end()) return false;

        double elapsed = (ros::Time::now() - it->second).toSec();
        return elapsed <= heartbeat_timeout_sec_;
    }

    /**
     * @brief Avoid launching a module that we just launched moments ago
     *        (gives it time to boot and publish its first heartbeat).
     */
    bool shouldLaunch(const std::string& name) const {
        if (isModuleOnline(name)) return false;

        auto it = last_launch_time_map_.find(name);
        if (it != last_launch_time_map_.end()) {
            double since_launch = (ros::Time::now() - it->second).toSec();
            if (since_launch < heartbeat_timeout_sec_) return false;
        }
        return true;
    }

    // -------------------------------------------------------------------------
    //  Process management (used by stop / restart / Start offline launch)
    // -------------------------------------------------------------------------
    pid_t launchProcess(const LaunchItem& item) {
        std::string cmd = "cd " + item.workspace +
                          " && source devel/setup.bash > /dev/null 2>&1" +
                          " && roslaunch " + item.launch_file + " > /dev/null 2>&1 &";

        pid_t pid = fork();
        if (pid < 0) {
            ROS_ERROR("fork failed: %s", item.name.c_str());
            return -1;
        }

        if (pid == 0) {
            execl("/bin/bash", "bash", "-c", cmd.c_str(), nullptr);
            exit(1);
        }

        ProcessInfo info;
        info.name = item.name;
        info.workspace = item.workspace;
        info.launch_file = item.launch_file;
        info.pid = pid;
        info.start_time = ros::Time::now();
        info.is_alive = true;

        {
            std::lock_guard<std::mutex> lock(process_mutex_);
            // Remove stale entry for same module name if any, then add fresh.
            processes_.erase(
                std::remove_if(processes_.begin(), processes_.end(),
                               [&](const ProcessInfo& p) { return p.name == item.name; }),
                processes_.end());
            processes_.push_back(info);
        }

        last_launch_time_map_[item.name] = ros::Time::now();
        ROS_INFO("Started [%s] (PID: %d)", item.name.c_str(), pid);
        return pid;
    }

    pid_t restartProcess(const ProcessInfo& dead_info) {
        std::string cmd = "cd " + dead_info.workspace +
                          " && source devel/setup.bash > /dev/null 2>&1" +
                          " && roslaunch " + dead_info.launch_file + " > /dev/null 2>&1 &";

        pid_t pid = fork();
        if (pid < 0) {
            ROS_ERROR("fork failed: %s", dead_info.name.c_str());
            return -1;
        }

        if (pid == 0) {
            execl("/bin/bash", "bash", "-c", cmd.c_str(), nullptr);
            exit(1);
        }

        ROS_INFO("Restarted [%s] (new PID: %d)", dead_info.name.c_str(), pid);
        return pid;
    }

    /**
     * @brief Launch all configured modules (used by "restart").
     *        Monitors first, then regular modules, honoring monitor_delay_sec_.
     */
    void startAll() {
        std::vector<LaunchItem> monitor_items;
        std::vector<LaunchItem> regular_items;
        bool needs_can_init = false;

        for (const auto& item : launch_items_) {
            if (item.is_monitor) {
                monitor_items.push_back(item);
            } else {
                regular_items.push_back(item);
            }
            if (item.requires_can_init) needs_can_init = true;
        }

        if (needs_can_init) {
            ROS_INFO("=== Initializing CAN bus ===");
            int result = system("bash /home/wh/shantui/onekey_start/scripts/init_can.sh");
            if (result != 0) ROS_WARN("CAN init returned non-zero: %d", result);
            sleep(1);
        }

        if (!monitor_items.empty()) {
            ROS_INFO("=== Starting %zu monitor module(s) ===", monitor_items.size());
            for (const auto& item : monitor_items) {
                launchProcess(item);
                usleep(launch_interval_ms_ * 1000);
            }
            ROS_INFO("Waiting %d seconds for monitor to initialize...", monitor_delay_sec_);
            sleep(monitor_delay_sec_);
        }

        if (!regular_items.empty()) {
            ROS_INFO("=== Starting %zu module(s) ===", regular_items.size());
            for (const auto& item : regular_items) {
                launchProcess(item);
                usleep(launch_interval_ms_ * 1000);
            }
        }

        ROS_INFO("=== All modules launched ===");
    }

    /**
     * @brief Launch only modules whose heartbeat says they are offline.
     *        Monitors first, then regular modules, honoring monitor_delay_sec_.
     */
    void launchOfflineModules() {
        std::vector<LaunchItem> offline_monitors;
        std::vector<LaunchItem> offline_regulars;
        bool needs_can_init = false;

        for (const auto& item : launch_items_) {
            if (!shouldLaunch(item.name)) continue;
            if (item.is_monitor) {
                offline_monitors.push_back(item);
            } else {
                offline_regulars.push_back(item);
            }
            if (item.requires_can_init) needs_can_init = true;
        }

        if (offline_monitors.empty() && offline_regulars.empty()) {
            ROS_INFO("All modules already online, nothing to launch.");
            return;
        }

        if (needs_can_init) {
            ROS_INFO("=== Initializing CAN bus ===");
            int result = system("bash /home/wh/shantui/onekey_start/scripts/init_can.sh");
            if (result != 0) ROS_WARN("CAN init returned non-zero: %d", result);
            sleep(1);
        }

        if (!offline_monitors.empty()) {
            ROS_INFO("=== Starting %zu offline monitor module(s) ===", offline_monitors.size());
            for (const auto& item : offline_monitors) {
                launchProcess(item);
                usleep(launch_interval_ms_ * 1000);
            }
            ROS_INFO("Waiting %d seconds for monitor to initialize...", monitor_delay_sec_);
            sleep(monitor_delay_sec_);
        }

        if (!offline_regulars.empty()) {
            ROS_INFO("=== Starting %zu offline module(s) ===", offline_regulars.size());
            for (const auto& item : offline_regulars) {
                launchProcess(item);
                usleep(launch_interval_ms_ * 1000);
            }
        }

        ROS_INFO("=== Offline modules launched ===");
    }

    void stopAll() {
        if (processes_.empty()) {
            return;
        }

        ROS_INFO("Stopping all modules...");
        for (auto& p : processes_) {
            if (p.pid > 0) {
                kill(p.pid, SIGTERM);
                ROS_INFO("Terminated [%s] (PID: %d)", p.name.c_str(), p.pid);
            }
        }

        int status;
        for (auto& p : processes_) {
            if (p.pid > 0) waitpid(p.pid, &status, 0);
        }

        processes_.clear();
        ROS_INFO("All modules stopped");
    }

    /**
     * @brief Clean up stale PID entries from processes_ list.
     *        Still useful for Stop / Restart where we need valid PIDs to kill.
     */
    void updateProcessStatus() {
        std::lock_guard<std::mutex> lock(process_mutex_);

        for (auto it = processes_.begin(); it != processes_.end(); ) {
            bool alive = (kill(it->pid, 0) == 0);
            it->is_alive = alive;

            if (!alive) {
                // Process died -> heartbeat can no longer be valid, clear it
                // so isModuleOnline() reports the module as offline.
                last_heartbeat_map_.erase(it->name);
                ROS_WARN("Process exited [%s] (PID: %d)", it->name.c_str(), it->pid);
                it = processes_.erase(it);
            } else {
                ++it;
            }
        }
    }

    // -------------------------------------------------------------------------
    //  Config
    // -------------------------------------------------------------------------
    bool loadConfig() {
        XmlRpc::XmlRpcValue launches_list;

        std::string global_ns = param_ns_ + "/global";
        if (nh_.hasParam(global_ns + "/launch_interval_ms")) {
            nh_.getParam(global_ns + "/launch_interval_ms", launch_interval_ms_);
        }
        if (nh_.hasParam(global_ns + "/monitor_delay_sec")) {
            nh_.getParam(global_ns + "/monitor_delay_sec", monitor_delay_sec_);
        }
        ROS_INFO("Launch interval: %d ms, monitor delay: %d sec", launch_interval_ms_, monitor_delay_sec_);

        std::string launches_ns = param_ns_ + "/launches";
        if (!nh_.getParam(launches_ns, launches_list)) {
            ROS_ERROR("Parameter not found: %s", launches_ns.c_str());
            return false;
        }

        if (launches_list.getType() != XmlRpc::XmlRpcValue::TypeArray) {
            ROS_ERROR("Parameter %s is not an array", launches_ns.c_str());
            return false;
        }

        launch_items_.clear();
        for (int i = 0; i < launches_list.size(); ++i) {
            XmlRpc::XmlRpcValue& item = launches_list[i];

            if (item.getType() != XmlRpc::XmlRpcValue::TypeStruct) {
                ROS_WARN("Skipping invalid config item %d", i);
                continue;
            }

            LaunchItem launch;
            launch.name = (std::string)item["name"];
            launch.workspace = (std::string)item["workspace"];
            launch.launch_file = (std::string)item["launch_file"];
            launch.description = item.hasMember("description") ?
                                 (std::string)item["description"] : "";

            std::string lower_name = launch.name;
            std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(), ::tolower);
            if (lower_name.find("diagnostic") != std::string::npos ||
                lower_name.find("monitor") != std::string::npos) {
                launch.is_monitor = true;
            }

            if (launch.workspace.find("diagnostic_system") != std::string::npos ||
                launch.launch_file.find("diagnostic_system") != std::string::npos) {
                launch.is_monitor = true;
            }

            if (item.hasMember("requires_can_init")) {
                launch.requires_can_init = (bool)item["requires_can_init"];
            }

            launch_items_.push_back(launch);
            ROS_INFO("[%d] %s -> %s %s", i + 1, launch.name.c_str(),
                     launch.launch_file.c_str(),
                     launch.is_monitor ? "[MONITOR]" : "");
            if (launch.requires_can_init) {
                ROS_INFO("     [requires CAN init]");
            }
        }

        ROS_INFO("Loaded %zu launch configs (%zu monitor, %zu modules)",
                 launch_items_.size(),
                 std::count_if(launch_items_.begin(), launch_items_.end(),
                               [](const LaunchItem& item) { return item.is_monitor; }),
                 launch_items_.size() - std::count_if(launch_items_.begin(), launch_items_.end(),
                               [](const LaunchItem& item) { return item.is_monitor; }));
        return !launch_items_.empty();
    }

    bool reloadConfig() {
        stopAll();
        return loadConfig();
    }

    // -------------------------------------------------------------------------
    //  Service handler
    // -------------------------------------------------------------------------
    bool handleService(launch_manager::LaunchControl::Request& req,
                       launch_manager::LaunchControl::Response& res) {
        updateProcessStatus();

        if (req.command == "start") {
            // Count offline modules BEFORE launching, so we can report what we did.
            int offline_count = 0;
            for (const auto& item : launch_items_) {
                if (shouldLaunch(item.name)) offline_count++;
            }

            if (offline_count == 0) {
                res.running = true;
                res.message = "All modules already online, nothing to launch";
            } else {
                launchOfflineModules();
                res.running = true;
                res.message = "Launched " + std::to_string(offline_count) + " offline module(s)";
            }
        }
        else if (req.command == "stop") {
            stopAll();
            res.running = false;
            res.message = processes_.empty() ? "No modules running" : "All modules stopped";
        }
        else if (req.command == "reload") {
            reloadConfig();
            res.running = !processes_.empty();
            res.message = "Config reloaded, current " + std::to_string(launch_items_.size()) + " modules";
        }
        else if (req.command == "status") {
            res.running = !processes_.empty();
            if (processes_.empty()) {
                res.message = "No modules launched";
            } else {
                int online_count = 0;
                for (const auto& item : launch_items_) {
                    if (isModuleOnline(item.name)) online_count++;
                }
                res.message = std::to_string(online_count) + " / " +
                              std::to_string(launch_items_.size()) + " modules online";
            }
        }
        else if (req.command == "list") {
            res.running = !processes_.empty();
            res.message = "Total " + std::to_string(launch_items_.size()) + " modules configured";
            for (const auto& item : launch_items_) {
                std::string marker = item.is_monitor ? " [MONITOR]" : "";
                std::string status_marker = isModuleOnline(item.name) ? " [ONLINE]" : " [OFFLINE]";
                res.processes.push_back(item.name + ": " + item.launch_file + marker + status_marker);
            }
            return true;
        }
        else if (req.command == "restart") {
            stopAll();
            startAll();
            res.running = true;
            res.message = "All modules restarted";
        }
        else {
            res.running = !processes_.empty();
            res.message = "Unknown command. Options: start / stop / status / reload / list / restart";
        }

        // Fill running processes list (used by status / list / others)
        std::lock_guard<std::mutex> lock(process_mutex_);
        for (const auto& p : processes_) {
            res.processes.push_back(p.name + " (PID:" + std::to_string(p.pid) + ")" +
                                   (p.is_alive ? "" : " [DEAD]"));
        }

        ROS_INFO("Received command [%s], response: %s", req.command.c_str(), res.message.c_str());
        return true;
    }
};

int main(int argc, char** argv) {
    ros::init(argc, argv, "launch_manager_node");
    ros::NodeHandle nh;

    LaunchManager manager;
    ros::spin();

    return 0;
}
