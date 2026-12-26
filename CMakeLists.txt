cmake_minimum_required(VERSION 3.16)

# For a CMake project that does not use libnima. In your CMakeLists.txt:
#
#   add_subdirectory(osal)
#   add_subdirectory(pn532)
#   target_link_libraries(${CMAKE_PROJECT_NAME} nimaltd::pn532)
#
# INTERFACE on purpose, the same kind of target libnima writes: pn532.c is
# compiled as part of your own target, so it finds main.h and the HAL with your
# include paths and defines. The host tests are a project of their own, in test/.

add_library(pn532_lib INTERFACE)
add_library(nimaltd::pn532 ALIAS pn532_lib)

target_sources(pn532_lib INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src/pn532.c)
target_include_directories(pn532_lib INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(pn532_lib INTERFACE c_std_11)

# pn532.c waits through osal. Add it to the build as well, with
# add_subdirectory(osal), before or after this one.
target_link_libraries(pn532_lib INTERFACE nimaltd::osal)
