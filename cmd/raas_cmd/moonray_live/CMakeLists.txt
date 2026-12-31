# Copyright (c) 2026, Gaffer[X] contributors
# SPDX-License-Identifier: Apache-2.0

set(target moonray_live)

add_executable(${target})

target_sources(${target}
    PRIVATE
        moonray_live.cc
)

target_link_libraries(${target}
    PRIVATE
        ${PROJECT_NAME}::application
        ${PROJECT_NAME}::common_mcrt_util
        ${PROJECT_NAME}::rendering_rndr
        ${PROJECT_NAME}::rendering_pbr
        ${PROJECT_NAME}::rendering_shading
        McrtDenoise::denoiser
        SceneRdl2::render_util
        SceneRdl2::scene_rdl2
        OpenImageIO::OpenImageIO
        ${MKL_target}
)

# Set standard compile/link options
Moonray_cxx_compile_definitions(${target})
Moonray_cxx_compile_features(${target})
Moonray_cxx_compile_options(${target})
Moonray_link_options(${target})

install(TARGETS ${target}
    RUNTIME DESTINATION bin)
