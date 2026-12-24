# Each test is a plain executable whose exit status is non-zero on any failed
# check (check.h); a watchdog in each turns a hang into a failure.
#   brovideo_test(<name> [sources...] [TIMEOUT s])
function(brovideo_test name)
    cmake_parse_arguments(PARSE_ARGV 1 BT "" "TIMEOUT" "")
    add_executable(${name} ${name}.cpp ${BT_UNPARSED_ARGUMENTS})
    target_link_libraries(${name} PRIVATE brovideo)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    if(WIN32)
        target_compile_definitions(${name} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    if(NOT BT_TIMEOUT)
        set(BT_TIMEOUT 300)
    endif()
    set_tests_properties(${name} PROPERTIES TIMEOUT ${BT_TIMEOUT})
endfunction()

brovideo_test(test_raw TIMEOUT 120)
brovideo_test(test_camera TIMEOUT 60)
if(BROVIDEO_WITH_V4L2 AND BROVIDEO_WITH_SYSTEM_JPEG)
    brovideo_test(test_v4l2_unpack TIMEOUT 60)
    target_include_directories(test_v4l2_unpack PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(test_v4l2_unpack PRIVATE JPEG::JPEG)
endif()
brovideo_test(test_bitstream_fuzz TIMEOUT 180)
target_include_directories(test_bitstream_fuzz PRIVATE ${PROJECT_SOURCE_DIR}/src)
if(BROVIDEO_WITH_VAAPI)
    target_compile_definitions(test_bitstream_fuzz PRIVATE
        BROVIDEO_HAVE_VAAPI
        BROVIDEO_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    )
    target_link_libraries(test_bitstream_fuzz PRIVATE PkgConfig::BROVIDEO_VA)
endif()

add_library(brovideo_c_headers_check STATIC test_c_headers.c)
target_link_libraries(brovideo_c_headers_check PRIVATE brovideo)
set_target_properties(brovideo_c_headers_check PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(brovideo_c_headers_check PRIVATE -std=c11 -Wall -Wextra -Werror)
endif()

add_executable(test_c_api test_c_api.c)
target_link_libraries(test_c_api PRIVATE brovideo)
set_target_properties(test_c_api PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_c_api PRIVATE -std=c11 -Wall -Wextra)
endif()
add_test(NAME test_c_api COMMAND test_c_api)
set_tests_properties(test_c_api PROPERTIES TIMEOUT 120)

# The VA-API encoder against ffmpeg (skipped, exit 77, without a VA encoder).
# brodmabuf's GBM supplies the dmabuf frames.
if(BROVIDEO_WITH_VAAPI)
    brovideo_test(test_vaapi test_pattern.cpp TIMEOUT 900)
    target_link_libraries(test_vaapi PRIVATE brodmabuf::brodmabuf)
    set_tests_properties(test_vaapi PROPERTIES SKIP_RETURN_CODE 77)

    brovideo_test(test_vaapi_decode test_pattern.cpp TIMEOUT 600)
    target_compile_definitions(test_vaapi_decode PRIVATE BROVIDEO_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    target_link_libraries(test_vaapi_decode PRIVATE PkgConfig::BROVIDEO_VA)
    set_tests_properties(test_vaapi_decode PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Text on a live desktop through whichever hardware encoder the machine has
# (VA-API or Media Foundation), driven as broremote drives it.
if(BROVIDEO_WITH_VAAPI OR BROVIDEO_WITH_MF)
    brovideo_test(test_text_quality TIMEOUT 900)
    set_tests_properties(test_text_quality PROPERTIES SKIP_RETURN_CODE 77)
endif()

# The Media Foundation backend: decoder and hardware encoder tests.
if(BROVIDEO_WITH_MF)
    brovideo_test(test_mf test_pattern.cpp TIMEOUT 600)
    target_compile_definitions(test_mf PRIVATE BROVIDEO_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    target_link_libraries(test_mf PRIVATE d3d11)

    brovideo_test(test_mf_encode test_pattern.cpp TIMEOUT 600)
    set_tests_properties(test_mf_encode PROPERTIES SKIP_RETURN_CODE 77)
endif()
