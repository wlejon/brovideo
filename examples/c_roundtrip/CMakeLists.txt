cmake_minimum_required(VERSION 3.24)
project(brovideo_c_example LANGUAGES C)

find_package(brovideo CONFIG REQUIRED)

add_executable(c_roundtrip main.c)
if(TARGET brovideo::shared)
    target_link_libraries(c_roundtrip PRIVATE brovideo::shared)
else()
    target_link_libraries(c_roundtrip PRIVATE brovideo::brovideo)
endif()
set_target_properties(c_roundtrip PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)
