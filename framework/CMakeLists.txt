cmake_minimum_required(VERSION 3.16.0)
# 全部业务组件都在 lib/ 下自注册；src/ 只保留 main.cpp 与 lv_conf.h。
# components/lvgl 是把 libdeps 中 LVGL 源码注册为 IDF 组件的 shim。
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/lib" "${CMAKE_CURRENT_SOURCE_DIR}/components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(dibao)
