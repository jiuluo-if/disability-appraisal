cmake_minimum_required(VERSION 3.16)
project(disability_appraisal_backend LANGUAGES CXX)

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${PROJECT_SOURCE_DIR}/out/install" CACHE PATH "Install path prefix" FORCE)
endif()
include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(DEFINED ENV{CONDA_PREFIX})
    list(APPEND CMAKE_PREFIX_PATH "$ENV{CONDA_PREFIX}")
endif()
find_package(Threads REQUIRED)
find_package(ICU REQUIRED COMPONENTS uc i18n)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)

add_library(http STATIC third_party/httplib/httplib.cpp)
target_compile_definitions(http PRIVATE CPPHTTPLIB_EXPECT_100_THRESHOLD=0)
target_include_directories(http SYSTEM PUBLIC third_party/httplib)
target_link_libraries(http PUBLIC Threads::Threads)
if(WIN32)
    target_link_libraries(http PUBLIC ws2_32)
endif()

# Use the same injury catalog as the assessment core.
set(reference_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/appraisal/core")
set(data_files "${reference_dir}/injury.json" data/disability.json data/clause-logic-v1.json)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${data_files})
file(READ "${reference_dir}/injury.json" injury)
file(READ data/disability.json disability)
file(READ data/clause-logic-v1.json rules)
configure_file(src/appraisal/catalog_data.hpp.in generated/catalog_data.hpp @ONLY)

set(sources main.cpp src/appraisal/common.cpp src/appraisal/catalog.cpp
    src/appraisal/input.cpp src/appraisal/wounds.cpp src/appraisal/source_evidence.cpp
    src/appraisal/fact_record.cpp src/appraisal/evidence.cpp src/appraisal/rules.cpp
    src/appraisal/model.cpp src/appraisal/assessment.cpp src/appraisal/t7b.cpp src/appraisal/runtime_paths.cpp)
set(headers src/appraisal/appraisal.hpp src/appraisal/model_contract.hpp
    src/appraisal/runtime_paths.hpp)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${sources} ${headers})
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${reference_dir}/service.py" "${reference_dir}/engine.py" "${reference_dir}/ab_think_ref.py"
    "${reference_dir}/clause_retriever_ref.py" "${reference_dir}/t7b_router_ref.py"
    "${reference_dir}/injury.json" "${reference_dir}/injury_atomic_v2.json" "${reference_dir}/injury_compact.txt")
set(source_hashes "")
foreach(file IN ITEMS ${sources} ${headers})
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${file}" digest)
    string(APPEND source_hashes "${digest}")
endforeach()
foreach(file IN ITEMS service.py engine.py ab_think_ref.py clause_retriever_ref.py t7b_router_ref.py
                      injury.json injury_atomic_v2.json injury_compact.txt)
    file(SHA256 "${reference_dir}/${file}" digest)
    string(APPEND source_hashes "${digest}")
endforeach()
string(SHA256 code_hash "${source_hashes}")
add_executable(appraisal-server ${sources})
target_compile_definitions(appraisal-server PRIVATE
    T7B_REFERENCE_PATH="${reference_dir}"
    DISABILITY_APPRAISAL_DATA_DIR="${CMAKE_INSTALL_DATADIR}/disability-appraisal"
    DISABILITY_APPRAISAL_WEB_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../web/dist")
target_include_directories(appraisal-server PRIVATE src/appraisal "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_include_directories(appraisal-server SYSTEM PRIVATE third_party)
set_property(SOURCE src/appraisal/assessment.cpp APPEND PROPERTY COMPILE_DEFINITIONS APPRAISAL_CODE_HASH="${code_hash}")
target_link_libraries(appraisal-server PRIVATE http ICU::uc ICU::i18n OpenSSL::Crypto)
if(MSVC)
    target_compile_options(appraisal-server PRIVATE /W4 /utf-8)
    target_compile_options(http PRIVATE /utf-8)
else()
    target_compile_options(appraisal-server PRIVATE -Wall -Wextra -Wpedantic)
endif()
install(TARGETS appraisal-server RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES "${reference_dir}/service.py" "${reference_dir}/engine.py" "${reference_dir}/ab_think_ref.py"
    "${reference_dir}/clause_retriever_ref.py" "${reference_dir}/t7b_router_ref.py"
    "${reference_dir}/injury.json" "${reference_dir}/injury_atomic_v2.json" "${reference_dir}/injury_compact.txt"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/disability-appraisal/assessment")
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../web/dist/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/disability-appraisal/web" OPTIONAL)

option(BUILD_TESTING "Build appraisal tests" OFF)
include(CTest)
if(BUILD_TESTING)
    add_executable(appraisal-rules-test tests/appraisal_rules.cpp src/appraisal/common.cpp
        src/appraisal/catalog.cpp src/appraisal/wounds.cpp src/appraisal/source_evidence.cpp
        src/appraisal/fact_record.cpp src/appraisal/evidence.cpp src/appraisal/rules.cpp)
    target_include_directories(appraisal-rules-test PRIVATE src/appraisal "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_include_directories(appraisal-rules-test SYSTEM PRIVATE third_party)
    target_link_libraries(appraisal-rules-test PRIVATE ICU::uc ICU::i18n OpenSSL::Crypto Threads::Threads)
    if(MSVC)
        target_compile_options(appraisal-rules-test PRIVATE /utf-8)
    endif()
    add_test(NAME appraisal-rules COMMAND appraisal-rules-test)
    find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME appraisal-global COMMAND "${Python3_EXECUTABLE}" -B
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_evidence_global.py" "$<TARGET_FILE:appraisal-server>")
        add_test(NAME assessment-core COMMAND "${Python3_EXECUTABLE}" -I -B
                 "${reference_dir}/test_abstract.py")
        add_test(NAME appraisal-t7b COMMAND "${Python3_EXECUTABLE}" -B
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_t7b.py")
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/api.py")
          add_test(NAME appraisal-api COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/api.py" "$<TARGET_FILE:appraisal-server>")
        endif()
    endif()
    if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/windows_platform_test.cpp")
        add_executable(appraisal-windows-platform-tests tests/windows_platform_test.cpp src/appraisal/common.cpp)
        target_include_directories(appraisal-windows-platform-tests PRIVATE src/appraisal third_party)
        target_link_libraries(appraisal-windows-platform-tests PRIVATE ICU::uc ICU::i18n OpenSSL::Crypto)
        add_test(NAME appraisal-windows-platform COMMAND appraisal-windows-platform-tests)
    endif()
endif()
