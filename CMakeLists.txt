cmake_minimum_required(VERSION 3.16)
project(split LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(SQLite3 REQUIRED)

add_library(split_data STATIC
    data/methods/sqlite_helpers.cpp
    data/methods/user/user_methods.cpp
    data/methods/group/group_methods.cpp
    data/methods/bill/bill_methods.cpp
    data/methods/ledger/ledger_methods.cpp
)

target_include_directories(split_data PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(split_data PUBLIC
    SQLite::SQLite3
)

add_library(split_service STATIC
    service/split_service.cpp
)

target_include_directories(split_service PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(split_service PUBLIC
    split_data
)

add_executable(test_users tests/test_users.cpp)
target_link_libraries(test_users PRIVATE split_data)

add_executable(test_groups tests/test_groups.cpp)
target_link_libraries(test_groups PRIVATE split_data)

add_executable(test_bills tests/test_bills.cpp)
target_link_libraries(test_bills PRIVATE split_data)

add_executable(test_ledger tests/test_ledger.cpp)
target_link_libraries(test_ledger PRIVATE split_data)

add_executable(test_service tests/test_service.cpp)
target_link_libraries(test_service PRIVATE split_service)