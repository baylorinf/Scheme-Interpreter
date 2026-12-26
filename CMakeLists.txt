cmake_minimum_required(VERSION 4.1.2)
project(Scheme_Pro LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 没指定构建类型时默认 Release（-O2）：不加优化时解释器要慢 5 倍左右，OJ 大数据可能超时。
# 调试时用 -DCMAKE_BUILD_TYPE=Debug 重新配置即可。
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# PUBLIC：使用 UTILITY 的目标也能找到 include/ 下的头文件。
add_library(UTILITY STATIC src/Exception.cpp src/Frame.cpp src/Datum.cpp src/GarbageCollector.cpp)
target_include_directories(UTILITY PUBLIC "${PROJECT_SOURCE_DIR}/include")

# 后续阶段虽然还只是占位，也要一起链接：两个入口会引用它们。
add_library(SCHEME_LIB STATIC
    src/Reader.cpp src/Analyzer.cpp src/Evaluator.cpp src/Expander.cpp)
target_link_libraries(SCHEME_LIB PUBLIC UTILITY)

add_executable(SCHEME_INT src/main.cpp)
target_link_libraries(SCHEME_INT PRIVATE SCHEME_LIB)

add_executable(code src/oj_main.cpp)
target_link_libraries(code PRIVATE SCHEME_LIB)
# OJ 从仓库根目录找 code；Ninja 等单配置生成器也输出到这里。
set_target_properties(code PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_SOURCE_DIR}")
foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
    string(TOUPPER "${config}" config_upper)
    set_target_properties(code PROPERTIES
        "RUNTIME_OUTPUT_DIRECTORY_${config_upper}" "${PROJECT_SOURCE_DIR}")
endforeach()

# 非尾递归（如 (+ n (sum (- n 1)))）每层要占好几个 C++ 栈帧。Windows 默认栈只有 1 MB，
# 几千层就会栈溢出（退出码 -1073741571 = 0xC00000FD）；Linux 默认 8 MB。这里把 Windows 下的栈调到 64 MB，
# 只影响本机调试，不影响 OJ（Linux）。
if(WIN32)
    foreach(target IN ITEMS SCHEME_INT code)
        if(MSVC)
            target_link_options(${target} PRIVATE "/STACK:67108864")
        else()
            target_link_options(${target} PRIVATE "-Wl,--stack,67108864")
        endif()
    endforeach()
endif()
