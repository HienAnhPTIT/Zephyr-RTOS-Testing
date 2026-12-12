cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(bcm_tests)

target_include_directories(app PRIVATE ../include)
target_sources(app PRIVATE
    ../src/bcm_core.c
    src/test_bcm.c
)

# Twister can pass a comma-separated case list for Jenkins retry builds.
# Empty means run the complete suite.
if(NOT DEFINED BCM_RETRY_CASES)
    set(BCM_RETRY_CASES "")
endif()
target_compile_definitions(app PRIVATE "BCM_RETRY_CASES=\"${BCM_RETRY_CASES}\"")

# Zero keeps the full suite. A positive value compiles only that ZTEST case,
# used by Jenkins retry_case so the firmware does not emit skips for siblings.
if(NOT DEFINED BCM_RETRY_CASE_ID)
    set(BCM_RETRY_CASE_ID 0)
endif()
target_compile_definitions(app PRIVATE "BCM_RETRY_CASE_ID=${BCM_RETRY_CASE_ID}")
