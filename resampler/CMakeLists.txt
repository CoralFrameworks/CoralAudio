cmake_minimum_required(VERSION 3.19)
set(TARGET resampler)
set(PUBLIC_HDR_DIR ${CORAL_AUDIO_PUBLIC_HDR_DIR})

set(PUBLIC_HDRS
    ${PUBLIC_HDR_DIR}/coral/resampler/HyperbolicCosineWindow.h
    ${PUBLIC_HDR_DIR}/coral/resampler/IntegerRatio.h
    ${PUBLIC_HDR_DIR}/coral/resampler/KaiserWindow.h
    ${PUBLIC_HDR_DIR}/coral/resampler/LinearResampler.h
    ${PUBLIC_HDR_DIR}/coral/resampler/MultiChannelResampler.h
    ${PUBLIC_HDR_DIR}/coral/resampler/PolyphaseResampler.h
    ${PUBLIC_HDR_DIR}/coral/resampler/PolyphaseResamplerMono.h
    ${PUBLIC_HDR_DIR}/coral/resampler/PolyphaseResamplerStereo.h
    ${PUBLIC_HDR_DIR}/coral/resampler/ResamplerDefinitions.h
    ${PUBLIC_HDR_DIR}/coral/resampler/SincResampler.h
    ${PUBLIC_HDR_DIR}/coral/resampler/SincResamplerStereo.h
)

set(SRCS
    src/IntegerRatio.cpp
    src/LinearResampler.cpp
    src/MultiChannelResampler.cpp
    src/PolyphaseResampler.cpp
    src/PolyphaseResamplerMono.cpp
    src/PolyphaseResamplerStereo.cpp
    src/SincResampler.cpp
    src/SincResamplerStereo.cpp
)

# ==================================================================================================
# Includes & target definition
# ==================================================================================================
# specify where our headers are
include_directories(${PUBLIC_HDR_DIR})

# we're building a library
add_library(${TARGET} OBJECT ${PUBLIC_HDRS} ${SRCS})

# specify where the public headers of this library are
target_include_directories(${TARGET} PUBLIC ${PUBLIC_HDR_DIR})

# ==================================================================================================
# Dependencies
# ==================================================================================================

# ==================================================================================================
# Installation
# ==================================================================================================

# The resampler is merged into `coral-audio`; its headers are internal.
