cmake_minimum_required(VERSION 3.18)
project(rootkit_scan LANGUAGES CXX CUDA)
add_executable(rootkit_scan rootkit.cu)
set_target_properties(rootkit_scan PROPERTIES CUDA_STANDARD 17 CUDA_STANDARD_REQUIRED ON)
