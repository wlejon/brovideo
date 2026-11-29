cmake_minimum_required(VERSION 3.24)
project(brovideo_cpp_example LANGUAGES CXX)

find_package(brovideo CONFIG REQUIRED)

add_executable(cpp_roundtrip main.cpp)
target_link_libraries(cpp_roundtrip PRIVATE brovideo::brovideo)
target_compile_features(cpp_roundtrip PRIVATE cxx_std_20)
