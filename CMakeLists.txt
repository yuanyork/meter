cmake_minimum_required(VERSION 3.20)
project(ttcu_meter LANGUAGES C)

add_library(ttcu_meter STATIC src/meter_session.c src/meter_protocol.c)
target_include_directories(ttcu_meter PUBLIC include)

add_executable(ttcu_meter_demo examples/demo.c)
target_link_libraries(ttcu_meter_demo PRIVATE ttcu_meter)

foreach(target ttcu_meter ttcu_meter_demo)
    set_target_properties(${target} PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

enable_testing()
add_test(NAME ttcu_meter_demo COMMAND ttcu_meter_demo)
