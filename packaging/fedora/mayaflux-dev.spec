%global builddate %(date -u +'%%Y%%m%%d%%H')

Name:           mayaflux-dev
Version:        1.0.0
Release:        dev.%{builddate}%{?dist}
Summary:        Modern C++ framework for real-time graphics and audio with JIT compilation (Development Build)

License:        GPLv3 and Apache-2.0 and BSD-3-Clause and MIT
URL:            https://github.com/MayaFlux/MayaFlux
Source0:        https://github.com/MayaFlux/MayaFlux/archive/refs/heads/main.tar.gz#/%{name}-%{version}.tar.gz

ExclusiveArch:  x86_64

%global __requires_exclude ^pkgconfig\\(

# ALL dependencies are both build AND runtime for MayaFlux
BuildRequires:  gcc-c++ >= 15
BuildRequires:  clang >= 21
BuildRequires:  llvm >= 21
BuildRequires:  llvm-devel >= 21
BuildRequires:  llvm-libs >= 21
BuildRequires:  clang-devel >= 21
BuildRequires:  cmake >= 3.25
BuildRequires:  ninja-build
BuildRequires:  mold
BuildRequires:  pkgconfig
BuildRequires:  glm-devel
BuildRequires:  eigen3-devel
BuildRequires:  spirv-headers-devel
BuildRequires:  spirv-cross-devel
BuildRequires:  spirv-tools-devel
BuildRequires:  vulkan-headers
BuildRequires:  vulkan-loader
BuildRequires:  vulkan-loader-devel
BuildRequires:  vulkan-tools
BuildRequires:  vulkan-validation-layers
BuildRequires:  ffmpeg-free-devel
BuildRequires:  assimp-devel
BuildRequires:  alembic-devel
BuildRequires:  tbb-devel
BuildRequires:  gtest-devel
BuildRequires:  libshaderc-devel
BuildRequires:  glslc
BuildRequires:  wayland-devel
BuildRequires:  wayland-protocols-devel
BuildRequires:  libxkbcommon-devel
BuildRequires:  hidapi-devel
BuildRequires:  asio-standalone
BuildRequires:  freetype-devel
BuildRequires:  utf8proc-devel
BuildRequires:  fontconfig-devel
BuildRequires:  json-devel
BuildRequires:  pugixml-devel
BuildRequires:  libzstd-devel
BuildRequires:  miniz-devel
BuildRequires:  pipewire-devel
BuildRequires:  alsa-lib-devel
BuildRequires:  dbus-devel
BuildRequires:  git
BuildRequires:  ccache

# Runtime = BuildRequires (all needed for live coding/JIT)
Requires:       gcc-c++ >= 15
Requires:       clang >= 21
Requires:       llvm >= 21
Requires:       llvm-devel >= 21
Requires:       llvm-libs >= 21
Requires:       clang-devel >= 21
Requires:       cmake >= 3.25
Requires:       pkgconfig
Requires:       glm-devel
Requires:       eigen3-devel
Requires:       spirv-headers-devel
Requires:       spirv-cross-devel
Requires:       spirv-tools-devel
Requires:       vulkan-headers
Requires:       vulkan-loader
Requires:       vulkan-loader-devel
Requires:       vulkan-tools
Requires:       vulkan-validation-layers
Requires:       ffmpeg-free-devel
Requires:       assimp-devel
Requires:       alembic-devel
Requires:       tbb-devel
Requires:       gtest-devel
Requires:       libshaderc-devel
Requires:       glslc
Requires:       wayland-devel
Requires:       wayland-protocols-devel
Requires:       libxkbcommon-devel
Requires:       hidapi-devel
Requires:       asio-standalone
Requires:       freetype-devel
Requires:       utf8proc-devel
Requires:       fontconfig-devel
Requires:       pipewire-devel
Requires:       alsa-lib-devel
Requires:       json-devel
Requires:       pugixml-devel
Requires:       libzstd-devel
Requires:       miniz-devel

Provides:       mayaflux = %{version}-%{release}
Provides:       bundled(tinyvdb)
Provides:       bundled(tinyexr)
Provides:       bundled(magic_enum)
Provides:       bundled(basis_universal) = 2.50
Provides:       bundled(dlpack) = 1.4
Conflicts:      mayaflux

%description
MayaFlux is a modern C++23 framework for real-time graphics and audio processing.
This is a DEVELOPMENT BUILD from the main branch (built on %(date -d '@%{builddate}' +'%Y-%m-%d %H:%M:%S UTC')).

MayaFlux reimagines digital creative computing by moving beyond analog hardware
metaphors toward truly digital-first paradigms. It treats audio, visual, and
control data as unified numerical streams processed through lock-free node graphs,
C++20 coroutines for temporal coordination, and grammar-driven operation pipelines.

Features:
- Unified audio-visual-control data processing (digital-first paradigm)
- Lock-free real-time audio subsystem with sample-accurate timing
- Vulkan-based graphics pipeline (not just visualizers - full creative tool)
- Live C++ coding via LLVM JIT compilation (Lila subsystem)
- Cross-modal data flow (audio drives physics, logic gates generate rhythm)
- Coroutine-based temporal coordination

NOTE: All development dependencies are required at runtime for JIT compilation
and live coding features. This is intentional.

%prep
%autosetup -n MayaFlux-main

%build
export CCACHE_SLOPPINESS=pch_defines,time_macros,include_file_mtime,include_file_ctime
%cmake --preset linux-ship

%cmake_build

%install
%cmake_install

mkdir -p %{buildroot}%{_sysconfdir}/profile.d
cat > %{buildroot}%{_sysconfdir}/profile.d/mayaflux.sh << 'EOF'
export MAYAFLUX_ROOT="%{_prefix}"
export CMAKE_PREFIX_PATH="%{_prefix}:${CMAKE_PREFIX_PATH}"
EOF

mkdir -p %{buildroot}%{_sysconfdir}/security/limits.d
cat > %{buildroot}%{_sysconfdir}/security/limits.d/50-mayaflux.conf << 'EOF'
@mayaflux    -    rtprio     95
@mayaflux    -    memlock    unlimited
@mayaflux    -    nice       -19
EOF

%check
%{buildroot}%{_bindir}/lila_server --version 2>&1 | grep -q "MayaFlux\|version" || :

%files
%license LICENSE
%doc README.md
%{_bindir}/lila_server
%{_bindir}/mayaflux_reflect
%{_bindir}/mayaflux_signatures
%{_bindir}/mayaflux_precompile
%{_libdir}/libMayaFluxLib.so*
%{_libdir}/libMayaFluxArena.so*
%{_libdir}/libMayaFluxHost.so*
%{_libdir}/libLila.so*
%{_libdir}/libMayaFlux_tinyexr.so*
%{_libdir}/libMayaFlux_tinyvdb.so*
%{_includedir}/MayaFlux/
%{_includedir}/Lila/
%{_datadir}/MayaFlux/
%{_libdir}/pkgconfig/*.pc
%{_libdir}/cmake/MayaFlux/
%{_prefix}/lib/udev/rules.d/70-mayaflux-hid.rules
%config(noreplace) %{_sysconfdir}/profile.d/mayaflux.sh
%config(noreplace) %{_sysconfdir}/security/limits.d/50-mayaflux.conf

%pre
getent group mayaflux > /dev/null 2>&1 || groupadd --system mayaflux

%post -p /sbin/ldconfig

%preun

%postun
/sbin/ldconfig
if [ $1 -eq 0 ]; then
    groupdel mayaflux 2>/dev/null || :
fi

%changelog
* Tue Oct 20 2026 MayaFlux Collective <mayafluxcollective@proton.me> - 1.0.0-0.dev
- Start the 1.0.0 development cycle
* Sun Jun 21 2026 MayaFlux Collective <mayafluxcollective@proton.me> - 0.5.0-0.dev
- Initial development package
- Full source build with C++23 support
- All development dependencies included for JIT/live coding
