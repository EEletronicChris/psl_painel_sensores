# versão de compatibilidade do CMake com máquinas mais antigas
cmake_minimum_required(VERSION 3.16)
project(sensorhub C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)

# gui
find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK4 REQUIRED gtk4)

add_executable(sensorhub 
                daemon/main.c 
                daemon/sensors.c 
                comum/protocolo.c
                daemon/comandos.c)

# gui
add_executable(sensorhub-gui
                gui/gui.c
                comum/protocolo.c)

target_include_directories(sensorhub PRIVATE
                                    daemon
                                    comum)
    
# gui
target_include_directories(sensorhub-gui PRIVATE
                                    comum
                                    ${GTK4_INCLUDE_DIRS})

target_compile_options(sensorhub PRIVATE -Wall -Wextra -g)
target_link_libraries(sensorhub PRIVATE Threads::Threads)

# gui
target_compile_options(sensorhub-gui PRIVATE -Wall -Wextra -g ${GTK4_CFLAGS_OTHER})
target_link_libraries(sensorhub-gui PRIVATE ${GTK4_LIBRARIES})