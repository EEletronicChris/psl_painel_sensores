# ---------------------------------------------------------------------------
# CMakeLists.txt -- SensorHub (daemon + GUI GTK4)
#
# Uso:
#   cmake -S . -B build
#   cmake --build build
#   cmake --install build
#
# O prefixo de instalação padrão é ~/.local (se não for passado
# -DCMAKE_INSTALL_PREFIX=...). O binário vai para ~/.local/bin e a unit
# systemd de usuário para ~/.config/systemd/user/sensorhubd.service.
# ---------------------------------------------------------------------------

# Versão mínima de CMake (3.16 é segura em Ubuntu 22.04/24.04/26.04)
cmake_minimum_required(VERSION 3.16)

# Nome do projeto e linguagem (C em maiúsculo -- "c" minúsculo não é reconhecido)
project(sensorhub C)

# Padrão C11; requer que o compilador suporte (falha cedo se não suportar)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
# Se quiser C11 estrito (sem extensões GNU), descomente:
# set(CMAKE_C_EXTENSIONS OFF)

# Se o usuário não passou prefixo, instala no home do usuário (~/.local).
# Se passou (-DCMAKE_INSTALL_PREFIX=...), respeita o valor informado.
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "$ENV{HOME}/.local"
        CACHE PATH "Prefixo de instalação" FORCE)
endif()

# ---------------------------------------------------------------------------
# Dependências
# ---------------------------------------------------------------------------

# pthreads: usado pelo daemon (threads, mutex, condvar)
# Threads::Threads passa -pthread tanto na compilação quanto na linkagem.
find_package(Threads REQUIRED)

# GTK4: usado pela GUI. O IMPORTED_TARGET (PkgConfig::GTK4) já carrega
# include dirs, libs e flags de compilação necessárias.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)

# ---------------------------------------------------------------------------
# Daemon: sensorhub
# ---------------------------------------------------------------------------
add_executable(sensorhub
    daemon/main.c
    daemon/sensors.c
    daemon/comandos.c
    comum/protocolo.c
)

# Diretórios de cabeçalho: "protocolo.h" (comum/) e "sensors.h"/"comandos.h" (daemon/)
target_include_directories(sensorhub PRIVATE
    daemon
    comum
)

target_compile_options(sensorhub PRIVATE -Wall -Wextra -g)
target_link_libraries(sensorhub PRIVATE Threads::Threads)

# ---------------------------------------------------------------------------
# GUI: sensorhub-gui
# ---------------------------------------------------------------------------
add_executable(sensorhub-gui
    gui/gui.c
    comum/protocolo.c
)

target_include_directories(sensorhub-gui PRIVATE
    comum
)

target_compile_options(sensorhub-gui PRIVATE -Wall -Wextra -g)
target_link_libraries(sensorhub-gui PRIVATE PkgConfig::GTK4)

# ---------------------------------------------------------------------------
# Instalação e geração da unit systemd
# ---------------------------------------------------------------------------

# Define CMAKE_INSTALL_BINDIR ("bin") e CMAKE_INSTALL_FULL_BINDIR
# (prefixo + bin), usado para substituir @BINDIR@ no template da unit.
include(GNUInstallDirs)
set(BINDIR "${CMAKE_INSTALL_FULL_BINDIR}")

# Gera sensorhubd.service a partir de systemd/sensorhubd.service.in,
# substituindo @BINDIR@ pelo caminho real. O resultado fica em build/.
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/systemd/sensorhubd.service.in
    ${CMAKE_CURRENT_BINARY_DIR}/sensorhubd.service
    @ONLY
)

# Instala os binários em <prefixo>/bin (por padrão, ~/.local/bin)
install(TARGETS sensorhub     RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS sensorhub-gui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# Instala a unit gerada em ~/.config/systemd/user (user unit).
# Caminho absoluto porque fica fora do prefixo de instalação.
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/sensorhubd.service
        DESTINATION "$ENV{HOME}/.config/systemd/user")