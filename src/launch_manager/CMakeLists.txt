cmake_minimum_required(VERSION 3.0.2)
project(launch_manager)

find_package(catkin REQUIRED COMPONENTS
  roscpp
  rospy
  std_msgs
  message_generation
  diagnostic_msgs
)

add_service_files(
  FILES
  LaunchControl.srv
)

generate_messages(
  DEPENDENCIES
  std_msgs
)

catkin_package(
  CATKIN_DEPENDS
    roscpp
    rospy
    std_msgs
    diagnostic_msgs
    message_runtime
)

include_directories(
  ${catkin_INCLUDE_DIRS}
)

# 服务端节点
add_executable(launch_manager_node
  src/launch_manager_node.cpp
)
add_dependencies(launch_manager_node
  ${${PROJECT_NAME}_EXPORTED_TARGETS}
  ${catkin_EXPORTED_TARGETS}
)
target_link_libraries(launch_manager_node
  ${catkin_LIBRARIES}
)

catkin_install_python(PROGRAMS
  scripts/launch_control_client.py
  DESTINATION ${CATKIN_PACKAGE_BIN_DESTINATION}
)

# 安装配置文件
install(DIRECTORY config/
  DESTINATION ${CATKIN_PACKAGE_SHARE_DESTINATION}/config
)

# 安装 launch 文件
install(DIRECTORY launch/
  DESTINATION ${CATKIN_PACKAGE_SHARE_DESTINATION}/launch
)
