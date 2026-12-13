cmake_minimum_required(VERSION 3.16)

include(${CMAKE_CURRENT_LIST_DIR}/../firmware-common/version.cmake)
taixia_set_project_version("1.0.0")
set(PROJECT_VER_NUMBER 1)

set(HAP_SDK_DIR ${CMAKE_CURRENT_LIST_DIR}/third_party/esp-homekit-sdk)
set(EXTRA_COMPONENT_DIRS
    ${HAP_SDK_DIR}/components
    ${HAP_SDK_DIR}/components/homekit
    ${CMAKE_CURRENT_LIST_DIR}/../firmware-common)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

project(taixia-homekit)
