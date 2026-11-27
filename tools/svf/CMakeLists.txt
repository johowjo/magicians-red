cmake_minimum_required(VERSION 3.23)
project(pta_svf_export LANGUAGES CXX)
find_package(SVF 3.4 CONFIG REQUIRED)
add_executable(pta_svf_export export.cpp)
target_compile_features(pta_svf_export PRIVATE cxx_std_17)
target_link_libraries(pta_svf_export PRIVATE SVF::SvfLLVM SVF::SvfCore)

if(PTA_REFERENCE)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  find_program(PTA_CLANG clang REQUIRED)
  enable_testing()
  set(PTA_TEST_ARGS
    --clang ${PTA_CLANG}
    --exporter $<TARGET_FILE:pta_svf_export>
    --reference ${PTA_REFERENCE})
  if(PTA_SVF_WPA)
    list(APPEND PTA_TEST_ARGS --svf ${PTA_SVF_WPA})
  endif()
  if(PTA_HIP)
    list(APPEND PTA_TEST_ARGS --hip ${PTA_HIP})
  endif()
  add_test(NAME pta_svf_examples
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/frontend/check.py
            ${PTA_TEST_ARGS})
endif()
