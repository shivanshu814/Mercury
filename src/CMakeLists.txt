add_library(mercury_net STATIC
    net/socket.cpp
    net/udp.cpp
    net/recovery_client.cpp
    sim/recovery_server.cpp
)
add_library(mercury::net ALIAS mercury_net)
target_link_libraries(mercury_net PUBLIC mercury::core Threads::Threads PRIVATE mercury_warnings)
