# Panel viewer firmware for the Seeed Studio XIAO ePaper Display Board EE05
# (ESP32-S3 + 7.5" 800x480 UC8179 panel, GDEY075T7 glass); see ../README.md.
cmake_minimum_required(VERSION 3.16)

# The shared wire-protocol component (../components/epi_protocol).
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(epaper_panel_viewer_ee05)
