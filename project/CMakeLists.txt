cmake_minimum_required(VERSION 3.20)
project(Evently VERSION 1.0.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(EVENTLY_SANITIZERS "Enable address and undefined behavior sanitizers" OFF)
find_package(OpenSSL 1.1.1 REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)
add_library(evently_sqlite STATIC vendor/sqlite/sqlite3.c)
target_include_directories(evently_sqlite PUBLIC vendor/sqlite)
target_compile_definitions(evently_sqlite PRIVATE SQLITE_THREADSAFE=1 SQLITE_DQS=0)
target_link_libraries(evently_sqlite PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
add_library(evently_core
  src/database.cpp src/domain.cpp src/context.cpp src/auth.cpp
  src/catalog.cpp src/booking.cpp src/attendance.cpp src/reporting.cpp
  src/worker.cpp src/demo.cpp)
target_include_directories(evently_core PUBLIC include)
target_include_directories(evently_core SYSTEM PUBLIC vendor)
target_link_libraries(evently_core PUBLIC evently_sqlite OpenSSL::Crypto Threads::Threads)
if(MSVC)
  target_compile_options(evently_core PRIVATE /W4 /utf-8)
else()
  target_compile_options(evently_core PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()
add_executable(evently src/main.cpp src/cli.cpp)
target_link_libraries(evently PRIVATE evently_core)
if(NOT MSVC)
  target_compile_options(evently PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()
if(EVENTLY_SANITIZERS AND NOT MSVC)
  foreach(target evently_core evently)
    target_compile_options(${target} PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(${target} PUBLIC -fsanitize=address,undefined)
  endforeach()
endif()
include(CTest)
if(BUILD_TESTING)
  add_executable(capacity_tests tests/capacity_test.cpp)
  target_link_libraries(capacity_tests PRIVATE evently_core)
  add_test(NAME capacity_boundaries COMMAND capacity_tests)
  add_executable(evently_tests tests/test_main.cpp)
  target_link_libraries(evently_tests PRIVATE evently_core)
  add_test(NAME evently_business_tests COMMAND evently_tests)
  add_test(NAME evently_cli_help COMMAND evently help)
endif()
install(TARGETS evently RUNTIME DESTINATION bin)
set(CPACK_PACKAGE_FILE_NAME "evently-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}")
set(CPACK_GENERATOR ZIP)
include(CPack)

file(GLOB_RECURSE EVENTLY_STYLE_FILES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp")
find_program(EVENTLY_CLANG_FORMAT clang-format)
if(EVENTLY_CLANG_FORMAT)
  add_custom_target(format-check
    COMMAND ${EVENTLY_CLANG_FORMAT} --dry-run --Werror ${EVENTLY_STYLE_FILES}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Checking Google C++ formatting")
endif()
find_program(EVENTLY_CPPLINT cpplint)
if(EVENTLY_CPPLINT)
  add_custom_target(lint
    COMMAND ${EVENTLY_CPPLINT} --recursive include src tests
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Checking C++ code style")
endif()
