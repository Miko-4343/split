cmake_minimum_required(VERSION 3.16)
project(split LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(SQLite3 REQUIRED)
find_package(OpenSSL REQUIRED)

add_library(split_data STATIC
    data/methods/sqlite_helpers.cpp
    data/methods/user/user_methods.cpp
    data/methods/group/group_methods.cpp
    data/methods/bill/bill_methods.cpp
    data/methods/ledger/ledger_methods.cpp  
    data/methods/auth/auth_methods.cpp
    data/methods/friend/friend_methods.cpp
    data/methods/reminder/reminder_methods.cpp
    data/methods/notification/notification_methods.cpp
)

target_include_directories(split_data PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(split_data PUBLIC
    SQLite::SQLite3
)

add_library(split_service STATIC
    service/split_service.cpp
    service/auth_crypto.cpp
)

target_include_directories(split_service PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(split_service PUBLIC
    split_data
    OpenSSL::Crypto
)

# Receipt scanning: no link-time OCR dependency, it runs the `tesseract` CLI.
add_library(split_receipt STATIC
    service/receipt_scanner.cpp
)

target_include_directories(split_receipt PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

add_executable(test_receipt tests/test_receipt.cpp)
target_link_libraries(test_receipt PRIVATE split_receipt)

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

add_executable(test_reminders_payments tests/test_reminders_payments.cpp)
target_link_libraries(test_reminders_payments PRIVATE split_service)

add_executable(test_notifications tests/test_notifications.cpp)
target_link_libraries(test_notifications PRIVATE split_service)

include(FetchContent)

FetchContent_Declare(
    httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG v0.18.3
)

FetchContent_Declare(
    json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
)

FetchContent_MakeAvailable(httplib json)

add_executable(split_server
    api/main.cpp
    api/server.cpp
)

target_include_directories(split_server PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(split_server PRIVATE
    split_service
    split_receipt
    httplib::httplib
    nlohmann_json::nlohmann_json
)

add_executable(test_api tests/test_api.cpp)
target_include_directories(test_api PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(test_api PRIVATE
    httplib::httplib
    nlohmann_json::nlohmann_json
)