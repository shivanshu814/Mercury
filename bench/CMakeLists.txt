foreach(b bench_parse bench_pipeline bench_loopback)
    add_executable(${b} ${b}.cpp)
    target_link_libraries(${b} PRIVATE mercury::net)
endforeach()
