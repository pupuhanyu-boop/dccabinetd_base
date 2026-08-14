cmake_minimum_required(VERSION 3.16)

project(dccabinetd LANGUAGES CXX)

set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ==========================================================
# 修改点 1：在这里加上 Mqtt 模块
# ==========================================================
find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Core SerialPort Mqtt)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Core SerialPort Mqtt)

add_executable(dccabinetd
  src/core/main.cpp
  src/managers/SerialConfigManager.h
  src/managers/SerialConfigService.h src/managers/SerialConfigService.cpp
  src/managers/SubDeviceManager.h src/managers/SubDeviceManager.cpp
  src/managers/CloudManager.h src/managers/CloudManager.cpp
  src/hardware/MeterService.h src/hardware/MeterService.cpp
  src/utils/Logger.h src/utils/Logger.cpp
  src/hardware/PowerService.h src/hardware/PowerService.cpp
  src/hardware/SingleLightControl.h src/hardware/SingleLightControl.cpp
  src/hardware/LightTransmitterService.h src/hardware/LightTransmitterService.cpp
)

# ==========================================================
# 设置头文件的搜索路径
# ==========================================================
target_include_directories(dccabinetd PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core
    ${CMAKE_CURRENT_SOURCE_DIR}/src/hardware
    ${CMAKE_CURRENT_SOURCE_DIR}/src/managers
    ${CMAKE_CURRENT_SOURCE_DIR}/src/utils
)

# ==========================================================
# 修改点 2：在这里链接 Mqtt 库
# ==========================================================
target_link_libraries(dccabinetd PRIVATE
    Qt${QT_VERSION_MAJOR}::Core
    Qt${QT_VERSION_MAJOR}::SerialPort
    Qt${QT_VERSION_MAJOR}::Mqtt
)

include(GNUInstallDirs)
install(TARGETS dccabinetd
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
