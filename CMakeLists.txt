cmake_minimum_required(VERSION 3.5)
# CoAP is not used, and its DTLS submodule is no longer downloadable.
set(EXCLUDE_COMPONENTS coap)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(tvad_beacon)
