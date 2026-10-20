cmake_minimum_required(VERSION 3.10.0)
project(spam_filter VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(spam_filter spam_filter.cpp main.cpp)

find_package(OpenMP REQUIRED)

target_link_libraries(${PROJECT_NAME} OpenMP::OpenMP_CXX)
