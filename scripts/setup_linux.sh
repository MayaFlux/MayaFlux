#!/bin/env bash

# Weave - MayaFlux Linux Setup
# Installs dependencies based on detected package manager
# Supports: Arch (pacman), Fedora (dnf), Ubuntu/Debian (apt), openSUSE (zypper)

set -e

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

detect_distro() {
    if command -v pacman &>/dev/null; then
        echo "arch"
    elif command -v dnf &>/dev/null; then
        echo "fedora"
    elif command -v apt-get &>/dev/null; then
        echo "ubuntu"
    elif command -v zypper &>/dev/null; then
        echo "opensuse"
    else
        echo "unknown"
    fi
}

install_arch() {
    echo -e "${BLUE}Installing dependencies for Arch Linux...${NC}"

    PACKAGES=(
        "llvm"
        "llvm-libs"
        "clang"
        "cmake"
        "mold"
        "pkg-config"
        "glm"
        "eigen"
        "spirv-headers"
        "spirv-tools"
        "spirv-cross"
        "vulkan-headers"
        "vulkan-icd-loader"
        "vulkan-tools"
        "vulkan-utility-libraries"
        "vulkan-validation-layers"
        "wayland"
        "wayland-protocols"
        "libxkbcommon"
        "dbus"
        "ffmpeg"
        "assimp"
        "alembic"
        "hidapi"
        "asio"
        "freetype2"
        "libutf8proc"
        "fontconfig"
        "nlohmann-json"
        "pugixml"
        "zstd"
        "miniz"
        "libpipewire"
    )
    if pacman -Qs jack >/dev/null 2>&1; then
        printf "JACK installation detected, would you like to install required package \"pipewire-jack\"? Y/N "
        read answer
        if [ "$answer" != "${answer#[Yy]}" ]; then
            PACKAGES+=("pipewire-jack")
        else
            echo "WARNING: Not installing \"pipewire-jack\" may cause issues initializing and playing audio in MayaFlux"
        fi
    fi
    echo -e "${YELLOW}Installing: ${PACKAGES[*]}${NC}"
    sudo pacman -Syu --noconfirm "${PACKAGES[@]}"
}

install_fedora() {
    echo -e "${BLUE}Installing dependencies for Fedora...${NC}"

    sudo dnf copr enable -y ranjithshegde/spirv-cross
    sudo dnf copr enable -y ranjithshegde/asio-standalone

    PACKAGES=(
        "gcc-c++"
        "clang"
        "llvm"
        "llvm-devel"
        "llvm-libs"
        "clang-devel"
        "cmake"
        "ninja-build"
        "mold"
        "pkgconfig"
        "glm-devel"
        "eigen3-devel"
        "glslc"
        "spirv-headers-devel"
        "spirv-cross-devel"
        "spirv-tools"
        "vulkan-headers"
        "vulkan-loader"
        "vulkan-loader-devel"
        "vulkan-tools"
        "vulkan-validation-layers"
        "ffmpeg-free-devel"
        "assimp-devel"
        "alembic-devel"
        "tbb-devel"
        "gtest-devel"
        "libshaderc-devel"
        "hidapi-devel"
        "asio-standalone"
        "wayland-devel"
        "wayland-protocols-devel"
        "libxkbcommon-devel"
        "freetype-devel"
        "utf8proc-devel"
        "fontconfig-devel"
        "json-devel"
        "pugixml-devel"
        "libzstd-devel"
        "miniz-devel"
        "pipewire-devel"
        "alsa-lib-devel"
        "dbus-devel"
        "git"
    )

    echo -e "${YELLOW}Installing: ${PACKAGES[*]}${NC}"
    sudo dnf install -y "${PACKAGES[@]}"
}

install_ubuntu() {
    echo -e "${BLUE}Installing dependencies for Ubuntu/Debian...${NC}"

    if [ -r /etc/os-release ]; then
        . /etc/os-release
        if [ "${ID:-}" = "ubuntu" ]; then
            if ! command -v add-apt-repository >/dev/null 2>&1; then
                sudo apt-get update
                sudo apt-get install -y software-properties-common
            fi
            sudo add-apt-repository -y ppa:mayaflux/mayaflux-dev
        fi
    fi

    # Update package lists
    sudo apt-get update

    PACKAGES=(
        "cmake"
        "mold"
        "git"
        "gcc"
        "g++"
        "pkg-config"
        "llvm-22"
        "llvm-22-dev"
        "clang-22"
        "libclang-22-dev"
        "libtbb-dev"
        "vulkan-validationlayers"
        "vulkan-tools"
        "vulkan-utility-libraries-dev"
        "libspirv-cross-c-shared-dev"
        "libvulkan-dev"
        "libvulkan1"
        "wayland-protocols"
        "libwayland-dev"
        "libxkbcommon-dev"
        "glslc"
        "libshaderc-dev"
        "libglm-dev"
        "libeigen3-dev"
        "ffmpeg"
        "libassimp-dev"
        "libalembic-graphics-dev"
        "libavcodec-dev"
        "libavformat-dev"
        "libswscale-dev"
        "libhidapi-dev"
        "libgtest-dev"
        "libasio-dev"
        "libfreetype-dev"
        "libutf8proc-dev"
        "libfontconfig1-dev"
        "libpipewire-0.3-dev"
        "libasound2-dev"
        "libdbus-1-dev"
        "nlohmann-json3-dev"
        "libpugixml-dev"
        "libzstd-dev"
        "libminiz-dev"
    )

    echo -e "${YELLOW}Installing: ${PACKAGES[*]}${NC}"
    sudo apt-get install -y "${PACKAGES[@]}"
}

install_opensuse() {
    echo -e "${BLUE}Installing dependencies for openSUSE...${NC}"

    PACKAGES=(
        "llvm-devel"
        "clang"
        "cmake"
        "mold"
        "pkg-config"
        "vulkan-devel"
        "ffmpeg-devel"
        "alembic-devel"
        "doxygen"
        "git"
        "miniz-devel"
    )

    echo -e "${YELLOW}Installing: ${PACKAGES[*]}${NC}"
    sudo zypper install -y "${PACKAGES[@]}"

    echo -e "${YELLOW}Installing eigen (header-only)...${NC}"
    sudo zypper install -y eigen3-devel
}

main() {
    echo -e "${BLUE}Herald - MayaFlux Linux Dependency Installation${NC}"
    echo -e "${BLUE}================================================${NC}\n"

    DISTRO=$(detect_distro)

    if [ "$DISTRO" = "unknown" ]; then
        echo -e "${RED}Error: Could not detect package manager.${NC}"
        echo -e "${YELLOW}Supported: pacman (Arch), dnf (Fedora), apt (Ubuntu/Debian), zypper (openSUSE)${NC}"
        exit 1
    fi

    echo -e "${GREEN}Detected: $DISTRO${NC}\n"

    case "$DISTRO" in
    arch)
        install_arch
        ;;
    fedora)
        install_fedora
        ;;
    ubuntu)
        install_ubuntu
        ;;
    opensuse)
        install_opensuse
        ;;
    esac

    echo -e "\n${GREEN}Installation complete!${NC}"
    echo -e "${BLUE}You can now proceed with: cmake -B build && cmake --build build${NC}"
}

main "$@"
