foreach(app mercury_exchange mercury_feed)
    add_executable(${app} ${app}.cpp)
    target_link_libraries(${app} PRIVATE mercury::net mercury_warnings)
endforeach()
