# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# "Trim" the build. Include the minimal set of components, main, and anything it depends on.
idf_build_set_property(MINIMAL_BUILD ON)
project(epass)

# ---- 全 GB2312 字库烧录 ----
# flash 目标在 idf_build_process() 内部创建，无法在 CMakeLists.txt 中直接追加。
# 初次烧录或字库更新时，需单独执行一次字库烧录：
#   powershell -NoLogo -NoProfile -File .\flash_fonts.ps1 -Port COM21
# 字库一次写入后永久保留在 Flash 中（不随 idf.py flash 擦除）。
