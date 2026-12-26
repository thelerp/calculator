cmake_minimum_required(VERSION 3.22)
project(lerp-calculator VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(LerpKit 1.0 REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(QALCULATE REQUIRED IMPORTED_TARGET libqalculate)

lerpkit_add_app(calc
  APP_SOURCE src/CalcApp.cpp
  CORE_SOURCES
    core/CalcEngine.cpp
    core/QalculateBridge.cpp
  INCLUDES
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/core"
  DESKTOP_FILES desktop/org.lerp.Calculator.desktop
)

target_link_libraries(lerp-core-calc PRIVATE PkgConfig::QALCULATE)
target_compile_options(lerp-core-calc PRIVATE -Wall -Wextra)

option(LERP_CALCULATOR_BUILD_TESTS "Build CalcEngine unit tests" ON)
if(LERP_CALCULATOR_BUILD_TESTS)
  enable_testing()
  add_executable(tst_calc_core tests/calc_core_test.cpp)
  target_link_libraries(tst_calc_core PRIVATE lerp-core-calc)
  target_compile_options(tst_calc_core PRIVATE -Wall -Wextra -O2)
  add_test(NAME calc_core COMMAND tst_calc_core)
endif()
