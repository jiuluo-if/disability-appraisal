cmake_minimum_required(VERSION 3.16)
project(disability_appraisal LANGUAGES CXX)

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${PROJECT_SOURCE_DIR}/out/install" CACHE PATH "Install path prefix" FORCE)
endif()

option(BUILD_TESTING "Build appraisal tests" OFF)
include(CTest)
add_subdirectory(backend)
