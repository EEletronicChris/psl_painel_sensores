#!/bin/sh
# build.sh -- Verifica dependencias, instala o que faltar e compila o SensorHub
# Alvos compilados: build/sensorhub (daemon) e build/sensorhub-gui (interface GTK4)

set -eu

BUILD_DIR="build"

# Garante que o script esta sendo executado na raiz do projeto
if [ ! -f "CMakeLists.txt" ]; then
    echo "Erro: CMakeLists.txt nao encontrado no diretorio atual." >&2
    echo "Execute este script a partir da raiz do projeto SensorHub." >&2
    exit 1
fi

echo "==> Verificando dependencias de compilacao..."

FALTA_CC=0
FALTA_MAKE=0
FALTA_CMAKE=0
FALTA_PKGCFG=0
FALTA_GTK4=0

command -v gcc >/dev/null 2>&1        || FALTA_CC=1
command -v make >/dev/null 2>&1       || FALTA_MAKE=1
command -v cmake >/dev/null 2>&1      || FALTA_CMAKE=1
command -v pkg-config >/dev/null 2>&1 || FALTA_PKGCFG=1

if [ "$FALTA_PKGCFG" -eq 0 ]; then
    pkg-config --exists gtk4 >/dev/null 2>&1 || FALTA_GTK4=1
else
    FALTA_GTK4=1
fi

PRECISA_INSTALAR=$((FALTA_CC + FALTA_MAKE + FALTA_CMAKE + FALTA_PKGCFG + FALTA_GTK4))

if [ "$PRECISA_INSTALAR" -gt 0 ]; then
    echo "==> Dependencias ausentes detectadas. Preparando instalacao..."

    SUDO=""
    if [ "$(id -u)" -ne 0 ]; then
        if command -v sudo >/dev/null 2>&1; then
            SUDO="sudo"
        else
            echo "Erro: execute como root ou instale o sudo para instalar pacotes." >&2
            exit 1
        fi
    fi

    PACOTES=""

    if command -v apt-get >/dev/null 2>&1; then
        # Ubuntu / Debian
        if [ "$FALTA_CC" -eq 1 ] || [ "$FALTA_MAKE" -eq 1 ]; then
            PACOTES="$PACOTES build-essential"
        fi
        [ "$FALTA_CMAKE" -eq 1 ]  && PACOTES="$PACOTES cmake"
        [ "$FALTA_PKGCFG" -eq 1 ] && PACOTES="$PACOTES pkg-config"
        [ "$FALTA_GTK4" -eq 1 ]   && PACOTES="$PACOTES libgtk-4-dev"

        echo "==> Instalando via apt-get:$PACOTES"
        $SUDO apt-get update
        # shellcheck disable=SC2086
        $SUDO apt-get install -y $PACOTES

    elif command -v dnf >/dev/null 2>&1; then
        # Fedora / Fedora Toolbox
        [ "$FALTA_CC" -eq 1 ]     && PACOTES="$PACOTES gcc"
        [ "$FALTA_MAKE" -eq 1 ]   && PACOTES="$PACOTES make"
        [ "$FALTA_CMAKE" -eq 1 ]  && PACOTES="$PACOTES cmake"
        [ "$FALTA_PKGCFG" -eq 1 ] && PACOTES="$PACOTES pkgconf-pkg-config"
        [ "$FALTA_GTK4" -eq 1 ]   && PACOTES="$PACOTES gtk4-devel"

        echo "==> Instalando via dnf:$PACOTES"
        # shellcheck disable=SC2086
        $SUDO dnf install -y $PACOTES

    else
        echo "Erro: gerenciador de pacotes nao suportado (esperado apt-get ou dnf)." >&2
        echo "Instale manualmente: gcc, make, cmake, pkg-config e arquivos de desenvolvimento do GTK4." >&2
        exit 1
    fi

    echo "==> Revalidando dependencias apos a instalacao..."
    for cmd in gcc make cmake pkg-config; do
        if ! command -v "$cmd" >/dev/null 2>&1; then
            echo "Erro: '$cmd' ainda nao esta disponivel no PATH." >&2
            exit 1
        fi
    done
    if ! pkg-config --exists gtk4; then
        echo "Erro: biblioteca de desenvolvimento GTK4 (gtk4.pc) nao encontrada." >&2
        exit 1
    fi
else
    echo "==> Todas as dependencias ja estao instaladas."
fi

echo "==> Configurando projeto com CMake..."
cmake -S . -B "$BUILD_DIR"

JOBS=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)

echo "==> Compilando 'sensorhub' e 'sensorhub-gui' usando $JOBS thread(s)..."
cmake --build "$BUILD_DIR" --target sensorhub sensorhub-gui -j "$JOBS"

echo ""
echo "==> Compilacao concluida com sucesso!"
echo "    Daemon:    ./$BUILD_DIR/sensorhub"
echo "    Interface: ./$BUILD_DIR/sensorhub-gui"
