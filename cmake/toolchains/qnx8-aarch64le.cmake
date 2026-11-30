# QNX SDP 8.0 toolchain file for AArch64 little-endian Neutrino.
# Source qnxsdp-env.sh before configuring so QNX_HOST and QNX_TARGET are set.
set(CMAKE_SYSTEM_NAME QNX)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if(NOT DEFINED ENV{QNX_HOST} OR NOT DEFINED ENV{QNX_TARGET})
  message(FATAL_ERROR "QNX_HOST and QNX_TARGET must be set. Source qnxsdp-env.sh first.")
endif()

set(CMAKE_C_COMPILER "$ENV{QNX_HOST}/usr/bin/qcc")
set(CMAKE_CXX_COMPILER "$ENV{QNX_HOST}/usr/bin/q++")
set(CMAKE_C_FLAGS_INIT "-Vgcc_ntoaarch64le")
set(CMAKE_CXX_FLAGS_INIT "-Vgcc_ntoaarch64le")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-Vgcc_ntoaarch64le")

set(CMAKE_FIND_ROOT_PATH "$ENV{QNX_TARGET}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Install QNX-compatible libcurl and json-c ports into the target sysroot before building.
