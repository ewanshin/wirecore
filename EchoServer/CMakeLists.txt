add_executable(EchoServer main.cpp)
target_link_libraries(EchoServer PRIVATE wirecore_common wirecore_echo)
