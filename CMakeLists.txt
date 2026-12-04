cmake_minimum_required(VERSION 3.20)
project(MarketReplay VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_EXTENSIONS OFF)
add_library(market_replay src/reference/order_book.cpp src/session/session.cpp
    src/reference/adapter.cpp src/indexed/engine.cpp)
target_compile_features(market_replay PUBLIC cxx_std_20)
target_include_directories(market_replay PUBLIC include)

option(MARKETREPLAY_CACHE_LEVEL "Experiment: cache the price level in each live ID entry" OFF)
if(MARKETREPLAY_CACHE_LEVEL)
    target_compile_definitions(market_replay PRIVATE MARKETREPLAY_CACHE_LEVEL)
endif()

add_executable(fifo_demo examples/fifo.cpp)
target_link_libraries(fifo_demo PRIVATE market_replay)

add_executable(session_demo examples/session.cpp)
target_link_libraries(session_demo PRIVATE market_replay)

option(MARKETREPLAY_BUILD_CLI "Build the JSONL command line tool" ON)
if(MARKETREPLAY_BUILD_CLI)
    find_package(nlohmann_json 3.11 QUIET)
    add_library(replay_cli STATIC src/cli/log.cpp src/cli/compare.cpp src/cli/shrink.cpp
        src/cli/feed.cpp src/cli/explain.cpp src/cli/digest.cpp src/cli/probe.cpp src/cli/fuzz.cpp)
    target_compile_definitions(replay_cli PRIVATE MARKETREPLAY_VERSION="${PROJECT_VERSION}"
        MR_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
        MR_LEVEL_CACHE=$<BOOL:${MARKETREPLAY_CACHE_LEVEL}>)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(replay_cli PRIVATE src/recovery/codec.cpp src/recovery/journal.cpp
            src/recovery/verify.cpp src/recovery/explain.cpp src/recovery/matrix.cpp
            src/cli/external.cpp src/cli/regress.cpp)
        add_executable(marketreplay_adapter examples/adapter.cpp)
        target_include_directories(marketreplay_adapter PRIVATE src/cli)
        target_link_libraries(marketreplay_adapter PRIVATE replay_cli)
        target_include_directories(replay_cli PRIVATE src/cli)
        add_executable(marketreplay_load bench/load.cpp)
        target_include_directories(marketreplay_load PRIVATE src/cli)
        target_link_libraries(marketreplay_load PRIVATE replay_cli)
        target_compile_definitions(marketreplay_load PRIVATE
            MR_VERSION="${PROJECT_VERSION}" MR_BUILD="$<CONFIG>"
            MR_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
            MR_LEVEL_CACHE=$<BOOL:${MARKETREPLAY_CACHE_LEVEL}>)
    endif()
    target_link_libraries(replay_cli PUBLIC market_replay)
    add_executable(marketreplay src/cli/main.cpp)
    target_compile_definitions(marketreplay PRIVATE MARKETREPLAY_VERSION="${PROJECT_VERSION}")
    target_link_libraries(marketreplay PRIVATE replay_cli)
    # Install the CLI and a standalone acceptance kit. The C++ ABI and
    # benchmark executables remain development interfaces.
    install(TARGETS marketreplay RUNTIME DESTINATION bin)
    install(FILES LICENSE THIRD_PARTY_NOTICES.md DESTINATION share/marketreplay)
    install(FILES examples/fifo.jsonl examples/session.jsonl DESTINATION share/marketreplay/examples)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(BUILD_SHARED_LIBS)
            install(TARGETS market_replay LIBRARY DESTINATION lib)
            set_target_properties(marketreplay PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
        endif()
        install(PROGRAMS examples/acceptance/python_engine.py examples/acceptance/fifo_bug.py
            examples/acceptance/check.py DESTINATION share/marketreplay/examples/acceptance)
        install(FILES examples/acceptance/README.md examples/acceptance/expected.json
            DESTINATION share/marketreplay/examples/acceptance)
        install(FILES scripts/repro.py DESTINATION share/marketreplay/scripts)
        install(FILES docs/repro.md DESTINATION share/marketreplay/docs)
    endif()
    add_executable(marketreplay_bench bench/main.cpp)
    target_include_directories(marketreplay_bench PRIVATE src/cli)
    target_link_libraries(marketreplay_bench PRIVATE replay_cli)
    # Each benchmark process is single threaded. Keep counters out of the CLI.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 8
       AND NOT BUILD_SHARED_LIBS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        foreach(target IN ITEMS marketreplay_bench marketreplay_load)
            target_compile_definitions(${target} PRIVATE COUNT_SCALAR_NEW)
            target_link_options(${target} PRIVATE "LINKER:--wrap=_Znwm")
        endforeach()
    endif()
    if(nlohmann_json_FOUND)
        target_link_libraries(replay_cli PUBLIC nlohmann_json::nlohmann_json)
    else()
        set(json_dir "${CMAKE_CURRENT_BINARY_DIR}/deps")
        file(DOWNLOAD
            https://raw.githubusercontent.com/nlohmann/json/v3.11.3/single_include/nlohmann/json.hpp
            "${json_dir}/nlohmann/json.hpp"
            EXPECTED_HASH SHA256=9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6
            TLS_VERIFY ON TIMEOUT 60)
        target_include_directories(replay_cli SYSTEM PUBLIC "${json_dir}")
    endif()
endif()

include(CTest)
if(BUILD_TESTING)
    if(MARKETREPLAY_BUILD_CLI)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
            add_test(NAME contract.install COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/install.py ${CMAKE_COMMAND}
                ${CMAKE_CURRENT_BINARY_DIR} $<CONFIG>)
            add_test(NAME contract.python COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/python_peer.py $<TARGET_FILE:marketreplay>)
            set_tests_properties(contract.install contract.python PROPERTIES TIMEOUT 90)
            foreach(case IN ITEMS schedule accounting overload regression periodic)
                add_test(NAME load.${case} COMMAND ${Python3_EXECUTABLE} -B
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/load_test.py
                    $<TARGET_FILE_DIR:marketreplay_load> ${case})
                set_tests_properties(load.${case} PROPERTIES TIMEOUT 60)
            endforeach()
            foreach(case IN ITEMS equivalence handshake restart timeout frames depth explain)
                add_test(NAME adapter.${case} COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/adapter.py $<TARGET_FILE:marketreplay>
                    $<TARGET_FILE:marketreplay_adapter> ${case})
                set_tests_properties(adapter.${case} PROPERTIES TIMEOUT 45)
            endforeach()
            add_test(NAME search.external COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/external_shrink.py $<TARGET_FILE:marketreplay>)
            set_tests_properties(search.external PROPERTIES TIMEOUT 120)
            add_test(NAME probe.one_lot COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/probe.py $<TARGET_FILE:marketreplay>
                $<TARGET_FILE:marketreplay_demo>)
            set_tests_properties(probe.one_lot PROPERTIES TIMEOUT 60)
            add_test(NAME repro.external COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/repro.py $<TARGET_FILE:marketreplay>)
            set_tests_properties(repro.external PROPERTIES TIMEOUT 120)
            add_test(NAME regress.external COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/regress.py $<TARGET_FILE:marketreplay>)
            set_tests_properties(regress.external PROPERTIES TIMEOUT 90)
            add_test(NAME fuzz.properties COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz.py $<TARGET_FILE:marketreplay>
                $<TARGET_FILE:marketreplay_demo>)
            set_tests_properties(fuzz.properties PROPERTIES TIMEOUT 120)
            add_test(NAME recovery.explain COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/recovery_explain.py $<TARGET_FILE:marketreplay>)
            set_tests_properties(recovery.explain PROPERTIES TIMEOUT 60)
            foreach(case IN ITEMS noisy budgets matrix recovery identity)
                add_test(NAME search.${case} COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/search.py $<TARGET_FILE:marketreplay>
                    $<TARGET_FILE:marketreplay_demo> ${case})
            endforeach()
            foreach(stage IN ITEMS before-write mid-frame after-sync after-apply after-ack
                    snapshot-write before-rename after-rename corruption identities)
                add_test(NAME recovery.${stage} COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/recovery.py $<TARGET_FILE:marketreplay> ${stage})
            endforeach()
            add_executable(recovery_io_tests tests/recovery_io.cpp)
            target_include_directories(recovery_io_tests PRIVATE src/recovery)
            target_link_libraries(recovery_io_tests PRIVATE replay_cli)
            target_link_options(recovery_io_tests PRIVATE "LINKER:--wrap=write" "LINKER:--wrap=fsync")
            add_test(NAME recovery.io COMMAND recovery_io_tests)
        endif()
        add_test(NAME bench.fifo COMMAND marketreplay_bench
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/fifo.jsonl)
        set_tests_properties(bench.fifo PROPERTIES PASS_REGULAR_EXPRESSION "\"trades\":2")
        # Only the teaching executable compiles the fault injection sites.
        add_executable(marketreplay_demo src/cli/main.cpp src/indexed/engine.cpp)
        target_compile_definitions(marketreplay_demo PRIVATE MARKETREPLAY_TEST_FAULTS
            MARKETREPLAY_VERSION="${PROJECT_VERSION}")
        add_test(NAME contract.history COMMAND ${CMAKE_COMMAND}
            -Dcli=$<TARGET_FILE:marketreplay> -Ddemo=$<TARGET_FILE:marketreplay_demo>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/history.cmake)
        if(MARKETREPLAY_CACHE_LEVEL)
            target_compile_definitions(marketreplay_demo PRIVATE MARKETREPLAY_CACHE_LEVEL)
        endif()
        target_link_libraries(marketreplay_demo PRIVATE replay_cli)
        add_executable(repeat_tests tests/repeat_tests.cpp)
        target_include_directories(repeat_tests PRIVATE src/cli)
        target_link_libraries(repeat_tests PRIVATE replay_cli)
        add_test(NAME explain.repeat COMMAND repeat_tests ${CMAKE_CURRENT_SOURCE_DIR}/examples/fifo.jsonl)
        add_test(NAME explain.report COMMAND ${CMAKE_COMMAND}
            -Dcli=$<TARGET_FILE:marketreplay> -Ddemo=$<TARGET_FILE:marketreplay_demo>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/explain.cmake)
        add_test(NAME feed.gap COMMAND marketreplay feed
            --input ${CMAKE_CURRENT_SOURCE_DIR}/examples/fifo.jsonl --drop-at 2)
        set_tests_properties(feed.gap PROPERTIES PASS_REGULAR_EXPRESSION "\"seq\":\"3\",\"type\":\"snapshot\"")
        foreach(case IN ITEMS match fifo price index errors)
            add_test(NAME compare.${case} COMMAND ${CMAKE_COMMAND}
                -Dcli=$<TARGET_FILE:marketreplay> -Ddemo=$<TARGET_FILE:marketreplay_demo>
                -Dcase=${case} -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/compare.cmake)
        endforeach()

        foreach(case IN ITEMS fifo session generate invalid limits)
            add_test(NAME replay.${case} COMMAND ${CMAKE_COMMAND}
                -Dcli=$<TARGET_FILE:marketreplay> -Dcase=${case}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay.cmake)
        endforeach()
    endif()

    add_executable(engine_tests tests/engine_tests.cpp)
    target_link_libraries(engine_tests PRIVATE market_replay)
    foreach(case IN ITEMS lifecycle limits locations mixed)
        add_test(NAME engine.${case} COMMAND engine_tests ${case})
    endforeach()

    add_executable(book_tests tests/book_tests.cpp)
    target_link_libraries(book_tests PRIVATE market_replay)
    foreach(case IN ITEMS fifo non_crossing sweep invalid invariants)
        add_test(NAME reference.${case} COMMAND book_tests ${case})
    endforeach()

    add_executable(session_tests tests/session_tests.cpp)
    target_link_libraries(session_tests PRIVATE market_replay)
    foreach(case IN ITEMS lifecycle queue identities limits deterministic conservation)
        add_test(NAME session.${case} COMMAND session_tests ${case})
    endforeach()
endif()
