# free signals: https://194-242-56-10.sslip.io/m/gh
cmake_minimum_required(VERSION 3.20)
project(MarketReplayLiquibook LANGUAGES CXX)

# Standalone build. The main project never fetches or links this engine.
set(LIQUIBOOK_SOURCE_DIR "" CACHE PATH "Unmodified Liquibook source tree")
set(revision "891f39d0cfe78f8202535da75af9a6b4480eeeaa")
if(NOT EXISTS "${LIQUIBOOK_SOURCE_DIR}/src/book/order_book.h")
    message(FATAL_ERROR "Set LIQUIBOOK_SOURCE_DIR to Liquibook ${revision} (see README.md)")
endif()

# Check the actual headers and notice, including local edits or archive builds.
# file(READ) normalizes CRLF. Use relative names so the path is immaterial.
file(GLOB headers CONFIGURE_DEPENDS RELATIVE "${LIQUIBOOK_SOURCE_DIR}"
    "${LIQUIBOOK_SOURCE_DIR}/src/book/*.h")
set(tree "")
foreach(name IN ITEMS license.txt ${headers})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${LIQUIBOOK_SOURCE_DIR}/${name}")
    file(READ "${LIQUIBOOK_SOURCE_DIR}/${name}" content)
    string(SHA256 tree "${tree}:${name}:${content}")
endforeach()
if(NOT tree STREQUAL "3756c55ce76ffd5de2ef5fac40ec5550692e490f2a012d06bbdbf73ed8ca8b75")
    message(FATAL_ERROR "Expected Liquibook ${revision}, unexpected headers or license (${tree})")
endif()

find_package(nlohmann_json 3.11 QUIET)
add_executable(marketreplay_liquibook main.cpp)
target_compile_features(marketreplay_liquibook PRIVATE cxx_std_20)
set_target_properties(marketreplay_liquibook PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(marketreplay_liquibook SYSTEM PRIVATE "${LIQUIBOOK_SOURCE_DIR}/src")
if(nlohmann_json_FOUND)
    target_link_libraries(marketreplay_liquibook PRIVATE nlohmann_json::nlohmann_json)
else()
    find_path(JSON_INCLUDE_DIR nlohmann/json.hpp REQUIRED)
    target_include_directories(marketreplay_liquibook SYSTEM PRIVATE "${JSON_INCLUDE_DIR}")
endif()
target_compile_definitions(marketreplay_liquibook PRIVATE LIQUIBOOK_REVISION="${revision}")
configure_file("${LIQUIBOOK_SOURCE_DIR}/license.txt" Liquibook-license.txt COPYONLY)
configure_file(../../THIRD_PARTY_NOTICES.md THIRD_PARTY_NOTICES.md COPYONLY)
configure_file(../../LICENSE LICENSE COPYONLY)

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    add_test(NAME liquibook.protocol COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_peer.py" $<TARGET_FILE:marketreplay_liquibook>)
    set_tests_properties(liquibook.protocol PROPERTIES TIMEOUT 30)
endif()
