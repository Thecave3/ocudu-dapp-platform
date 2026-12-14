# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

# Cold-path capture of the native CUDA control context the dApp receivers run in. Kept independent of the adapters'
# channel-processor dependency so static linkage has no reverse dependency on the adapter archive.
add_library(ocudu_native_control_context STATIC native_cuda_control_context.cpp)
if(CUDA_ACCEL_FOUND)
    target_compile_definitions(ocudu_native_control_context PRIVATE ENABLE_CUDA)
    target_link_libraries(ocudu_native_control_context PRIVATE CUDA::cuda_driver)
endif()
add_to_exported_libs(ocudu_native_control_context)

add_library(ocudu_phy_dapp_adapters STATIC
        dl_dapp_beamformer.cpp
        native_pusch_dapp_demodulator_target.cpp
        native_receiver_resident_adapter.cpp
        pusch_dapp_channel_estimator.cpp
        pusch_dapp_demodulator.cpp
        prach_dapp_detector.cpp
        pucch_dapp_detector.cpp
        pusch_resident_dapp.cpp
        resource_grid_tensor_adapter.cpp
        srs_dapp_channel_estimator.cpp
        upper_phy_dapp_data_router.cpp
        upper_phy_dapp_hook_provider.cpp
        upper_phy_dapp_process_target.cpp)
if(ENABLE_E3)
    target_sources(ocudu_phy_dapp_adapters PRIVATE upper_phy_dapp_portable_e3_target.cpp)
endif()
target_link_libraries(ocudu_phy_dapp_adapters PUBLIC
        OCUDU::DAppSDK
        ocudu_dapp_runtime
        ocudu_channel_processors
        ocudu_channel_modulation
        ocudu_signal_processors
        ocudu_phy_support)
target_link_libraries(ocudu_phy_dapp_adapters PRIVATE ocudu_native_control_context)
if(OCUDU_DAPP_PRACH_PROFILE)
    set_property(SOURCE prach_dapp_detector.cpp APPEND PROPERTY COMPILE_DEFINITIONS OCUDU_DAPP_PRACH_PROFILE)
endif()
if(CUDA_ACCEL_FOUND)
    target_sources(ocudu_phy_dapp_adapters PRIVATE
            class_c_cuda_export_pool.cpp
            prach_dapp_detector_cuda.cu
            pusch_dapp_inline_receiver.cpp
            pusch_resident_dapp_cuda.cu
            srs_channel_estimate_cuda.cu
            srs_dapp_channel_estimator_cuda.cu
            srs_channel_estimate_tensor_adapter.cpp)
    target_compile_definitions(ocudu_phy_dapp_adapters PRIVATE ENABLE_CUDA)
    target_include_directories(ocudu_phy_dapp_adapters PRIVATE ${CMAKE_SOURCE_DIR}/lib/phy/cuda/dapp)
    target_link_libraries(ocudu_phy_dapp_adapters PUBLIC CUDA::cudart CUDA::cuda_driver)
    target_link_libraries(ocudu_phy_dapp_adapters PRIVATE ocudu_phy_cuda)
    # Each CUDA translation unit is self-contained; keep the static archive
    # directly linkable from ordinary C++ targets without a device-link step.
    set_target_properties(ocudu_phy_dapp_adapters PROPERTIES CUDA_SEPARABLE_COMPILATION OFF)
endif()
