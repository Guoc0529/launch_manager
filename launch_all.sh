#!/bin/bash

# ============================================================
# 山推无人驾驶铲运机 — 一键启动脚本
# 在同一终端窗口中打开多个 Tab，分别运行感知、规划、控制、作业、数据转发模块
# ============================================================

# 终端窗口标题
WINDOW_TITLE="山推无人驾驶铲运机"

# 创建主窗口（空白命令，防止窗口关闭后 tab 消失）
gnome-terminal --window-with-profile=Default --title="$WINDOW_TITLE" -- bash -c "echo '山推无人驾驶铲运机 · 按 Ctrl+C 退出'; exec bash"

sleep 1

# ----------------------------------------------------------
# Tab 1: 感知 — 激光雷达驱动 + 点云融合 + 定位
# ----------------------------------------------------------
gnome-terminal --window-with-profile=Default --title="感知-lidar" --tab -- bash -c "\
cd /home/nvidia/shantui/driver/mid360_driver; \
source devel/setup.bash; \
roslaunch livox_ros_driver2 msg_MID360_left_right.launch; \
exec bash"

sleep 1

gnome-terminal --window-with-profile=Default --title="感知-lidar-back" --tab -- bash -c "\
cd /home/nvidia/shantui/driver/mid360_driver; \
source devel/setup.bash; \
roslaunch livox_ros_driver2 msg_MID360_back.launch; \
exec bash"

sleep 1

gnome-terminal --window-with-profile=Default --title="感知-avia" --tab -- bash -c "\
cd /home/nvidia/shantui/driver/avia_driver; \
source devel/setup.bash; \
roslaunch livox_ros_driver livox_lidar.launch; \
exec bash"

sleep 1

gnome-terminal --window-with-profile=Default --title="感知-融合" --tab -- bash -c "\
cd /home/nvidia/shantui/driver/fusion_pointcloud; \
source devel/setup.bash; \
roslaunch fusion_pointclouds fusion_pointclouds.launch; \
exec bash"

sleep 1

gnome-terminal --window-with-profile=Default --title="感知-定位" --tab -- bash -c "\
cd /home/nvidia/shantui/slam/FAST-LIO-Localization-QN; \
source devel/setup.bash; \
roslaunch fast_lio_localization_qn run.launch; \
exec bash"

sleep 2

# ----------------------------------------------------------
# Tab 2: 规划 — 中心规划器仿真
# ----------------------------------------------------------
gnome-terminal --window-with-profile=Default --title="规划-chao" --tab -- bash -c "\
cd /home/nvidia/articulated_vehicle_sim_du/articulated-navi-ros/devel; \
source setup.bash; \
roslaunch center_articulation_planner_legacy center_articulation_planner_sim.launch; \
exec bash"

sleep 1

# ----------------------------------------------------------
# Tab 3: 控制 — Hybrid A* 路径规划
# ----------------------------------------------------------
gnome-terminal --window-with-profile=Default --title="控制-li" --tab -- bash -c "\
cd /home/nvidia/articulated_vehicle_sim_du/articulated-navi-ros/devel; \
source setup.bash; \
roslaunch hybrid_a_star run_hybrid_a_star_on_car.launch; \
exec bash"

sleep 1

# ----------------------------------------------------------
# Tab 4: 控制 — 行为树自主装载
# ----------------------------------------------------------
gnome-terminal --window-with-profile=Default --title="控制-guo" --tab -- bash -c "\
cd /home/nvidia/ttttest/behaviorTreev4_ws/devel; \
source setup.bash; \
roslaunch autonomous_loader_bt autonomous_loader_bt.launch; \
exec bash"

sleep 1

# ----------------------------------------------------------
# Tab 5: 作业 — 铲运机 spading / 堆取料 pile / 动作 action
# ----------------------------------------------------------
gnome-terminal --window-with-profile=Default --title="作业-spading" --tab -- bash -c "\
cd /home/nvidia/shantui/spading_ws; \
source devel/setup.bash; \
roslaunch spading spading.launch; \
exec bash"

sleep 1

gnome-terminal --window-with-profile=Default --title="作业-pile" --tab -- bash -c "\
cd /home/nvidia/shantui/pile_ws; \
source devel/setup.bash; \
roslaunch pile pile.launch; \
exec bash"

sleep 1

gnome-terminal --window-with-profile=Default --title="作业-action" --tab -- bash -c "\
cd /home/nvidia/shantui/action_ws; \
source devel/setup.bash; \
roslaunch action action.launch; \
exec bash"

sleep 1
