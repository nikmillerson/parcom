cmake_minimum_required(VERSION 3.18)
project(buffer_overflow LANGUAGES CXX CUDA)

add_executable(buffer_overflow buffer_overflow.cu)
set_target_properties(buffer_overflow PROPERTIES
    CUDA_STANDARD 17
    CUDA_STANDARD_REQUIRED ON)
