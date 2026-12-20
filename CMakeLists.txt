# versão de compatibilidade do CMake com máquinas mais antigas
cmake_minimum_required(VERSION 3.16)
project(sensorhub C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)

add_executable(sensorhub 
                daemon/main.c 
                daemon/sensors.c 
                comum/protocolo.c)

target_include_directories(sensorhub PRIVATE
                                    daemon
                                    comum)

target_compile_options(sensorhub PRIVATE -Wall -Wextra -g)
target_link_libraries(sensorhub PRIVATE Threads::Threads)