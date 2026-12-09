#!/bin/sh

set -e

# Install extra dependencies for VTK
dnf install -y --setopt=install_weak_deps=False \
    bzip2 patch git-core git-lfs

# Documentation tools
dnf install -y --setopt=install_weak_deps=False \
    doxygen perl-Digest-MD5

# English locale, since ParaView's tests expect its number formatting.
dnf install -y --setopt=install_weak_deps=False \
    glibc-langpack-en

# Development tools
dnf install -y --setopt=install_weak_deps=False \
    libasan libtsan libubsan clang-tools-extra \
    gcc gcc-c++ gcc-gfortran

# MPI dependencies
dnf install -y --setopt=install_weak_deps=False \
    openmpi-devel mpich-devel

# External repository support
dnf install -y --setopt=install_weak_deps=False \
    dnf-plugins-core

# RPMFusion (for ffmpeg)
dnf install -y --setopt=install_weak_deps=False \
    https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-44.noarch.rpm

# RPMFusion external dependencies
dnf install -y --setopt=install_weak_deps=False \
    ffmpeg-devel

# Qt6 dependencies. Qt's private Gui module, which QVTKWebGPUWidget uses for
# QRhiWidget, requires the xkbcommon development files.
dnf install -y --setopt=install_weak_deps=False \
    xcb-util-cursor libxkbcommon-devel

# Mesa dependencies
dnf install -y --setopt=install_weak_deps=False \
    mesa-compat-libOSMesa-devel mesa-compat-libOSMesa mesa-dri-drivers mesa-libGL* mesa-vulkan-drivers glx-utils

# External dependencies
dnf install -y --setopt=install_weak_deps=False \
    libXcursor-devel libharu-devel utf8cpp-devel pugixml-devel libtiff-devel \
    eigen3-devel lz4-devel expat-devel glew-devel \
    hdf5-devel hdf5-mpich-devel hdf5-openmpi-devel hdf5-devel netcdf-devel \
    netcdf-mpich-devel netcdf-openmpi-devel libogg-devel libtheora-devel \
    jsoncpp-devel gl2ps-devel protobuf-devel boost-devel PDAL-devel \
    cgnslib-devel libxcrypt-compat libxkbcommon atk at-spi2-atk \
    postgresql-server-devel postgresql-private-devel \
    mariadb-devel libiodbc-devel liblas-devel openslide-devel \
    libarchive-devel freeglut-devel sqlite-devel PEGTL-devel  \
    proj-devel wkhtmltopdf cli11-devel fmt-devel openvdb-devel json-devel \
    openxr openxr-devel fast_float-devel libharu-devel blosc-devel

# Python dependencies
dnf install -y --setopt=install_weak_deps=False \
    python3 python3-devel python3-pip python3-numpy python3-tkinter \
    python3-mpi4py-mpich python3-mpi4py-openmpi python3-matplotlib \
    python3-xarray python3-cftime netcdf4-python python3-setuptools

# CI dependencies packages
dnf install -y --setopt=install_weak_deps=False \
    ninja-build cmake

# Tcl/Tk dependencies (for building RenderingTk)
dnf install -y --setopt=install_weak_deps=False \
    tcl-devel tk-devel

# wslink will bring aiohttp>=3.7.4
python3 -m pip install 'wslink>=1.0.4'

# Java dependencies
# The latest release that had java 11 was Fedora 41
dnf install --releasever=41 -y --setopt=install_weak_deps=False \
    java-11-openjdk-devel xmlstarlet

# OpenTURNS has no aarch64 packages for Fedora 44, and nasm is an x86
# assembler.
if [ "$( uname -m )" = "x86_64" ]; then
    # Openturns dependencies
    # FIXME: using Fedora 44 repo as a hotfix since the Fedora 42 repo is not available anymore
    dnf config-manager addrepo \
        --from-repofile=https://download.opensuse.org/repositories/science:/openturns/Fedora_44/science:openturns.repo
    dnf install -y --setopt=install_weak_deps=False \
        openturns-libs openturns-devel

    # libjpeg-turbo SIMD dependencies
    dnf install -y --setopt=install_weak_deps=False \
        nasm
fi

# Emscripten SDK dependencies
dnf install -y --setopt=install_weak_deps=False \
    xz libatomic

dnf clean all
