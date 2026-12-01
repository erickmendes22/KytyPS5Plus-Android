# The fast CI job invokes g++ on a little-endian Ubuntu runner without a
# native CMake configure. Generate the real project header for that target.
if(NOT DEFINED OUTPUT_DIR OR OUTPUT_DIR STREQUAL "")
    message(FATAL_ERROR "OUTPUT_DIR is required")
endif()
set(KYTY_VERSION "host-test")
set(KYTY_ENDIAN KYTY_ENDIAN_LITTLE)
set(KYTY_PLATFORM KYTY_PLATFORM_LINUX)
set(KYTY_COMPILER GCC)
set(KYTY_LINKER LD)
set(KYTY_BUILD KYTY_BUILD_RELEASE)
file(MAKE_DIRECTORY "${OUTPUT_DIR}")
configure_file("${CMAKE_CURRENT_LIST_DIR}/../../src/cmake_config.h.in"
               "${OUTPUT_DIR}/cmake_config.h" @ONLY)
