# SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.


set_directory_properties(PROPERTIES LABELS "phy")

add_executable(pss_processor_test ssb/pss_processor_test.cpp)
target_link_libraries(pss_processor_test ocudu_ssb_generators ocuduvec ocudulog GTest::gtest ocudu_gtest_main)
gtest_discover_tests(pss_processor_test)

add_executable(sss_processor_test ssb/sss_processor_test.cpp)
target_link_libraries(sss_processor_test ocudu_ssb_generators ocuduvec ocudulog GTest::gtest ocudu_gtest_main)
gtest_discover_tests(sss_processor_test)

add_executable(prs_generator_validator_test prs/prs_generator_validator_test.cpp)
target_link_libraries(prs_generator_validator_test ocudu_prs_generator ocudu_ran ocuduvec ocudu_sequence_generators ocudu_channel_precoder ocudulog GTest::gtest GTest::gtest_main)
add_test(prs_generator_validator_test prs_generator_validator_test)

if (TARGET ocudu_doa_estimator)
    add_executable(doa_estimator_test srs/doa_estimator_test.cpp)
    target_link_libraries(doa_estimator_test ocudu_doa_estimator ocudu_support ocudulog GTest::gtest ocudu_gtest_main)
    gtest_discover_tests(doa_estimator_test)

    add_executable(srs_estimator_test srs/srs_estimator_test.cpp srs/srs_estimator_validator_test.cpp)
    target_link_libraries(srs_estimator_test
            ocudu_srs_estimator
            ocudu_doa_estimator
            ocudu_phy_support
            ocudu_sequence_generators
            ocudu_dft
            ocudulog
            GTest::gtest
            ocudu_gtest_main)
    gtest_discover_tests(srs_estimator_test)
endif (TARGET ocudu_doa_estimator)

add_executable(srs_raw_copy_test srs/srs_raw_copy_test.cpp)
target_link_libraries(srs_raw_copy_test ocudu_srs_estimator ocudu_phy_support ocudu_seams ocudulog GTest::gtest
        GTest::gtest_main)
if(CUDA_ACCEL_FOUND)
    target_include_directories(srs_raw_copy_test PRIVATE ${PROJECT_SOURCE_DIR}/lib/phy/upper)
    target_link_libraries(srs_raw_copy_test ocudu_upper_phy CUDA::cudart)
    target_compile_definitions(srs_raw_copy_test PRIVATE ENABLE_CUDA)
    # Serialise GPU tests: the CUDA runtime rejects allocations while several exclusive device contexts are active.
    gtest_discover_tests(srs_raw_copy_test PROPERTIES RESOURCE_LOCK ocudu_cuda_device)
else()
    gtest_discover_tests(srs_raw_copy_test)
endif()

if(CUDA_ACCEL_FOUND)
    add_executable(srs_estimator_cuda_test srs/srs_estimator_cuda_test.cpp)
    target_include_directories(srs_estimator_cuda_test PRIVATE ${PROJECT_SOURCE_DIR}/lib/phy/upper ${CUDA_ACCEL_INCLUDE_DIRS})
    target_link_libraries(srs_estimator_cuda_test
            ocudu_srs_estimator
            ocudu_upper_phy
            ocudu_phy_support
            ocudu_sequence_generators
            ocudu_dft
            ocudulog
            CUDA::cudart
            CUDA::cuda_driver
            GTest::gtest
            GTest::gtest_main)
    # The direction-of-arrival cases need the Eigen DOA estimator; without Eigen the build has only its placeholder.
    if (TARGET ocudu_doa_estimator)
        target_compile_definitions(srs_estimator_cuda_test PRIVATE OCUDU_SRS_TEST_HAS_DOA)
    endif ()
    # Serialise GPU tests: the CUDA runtime rejects allocations with cudaErrorDevicesUnavailable while several
    # exclusive device contexts are active, which surfaces as intermittent failures rather than real defects.
    gtest_discover_tests(srs_estimator_cuda_test PROPERTIES RESOURCE_LOCK ocudu_cuda_device)
endif()

if(CUDA_ACCEL_FOUND)
    add_executable(dmrs_pdsch_processor_cuda_test pdsch/dmrs_pdsch_processor_cuda_test.cpp)
    target_include_directories(dmrs_pdsch_processor_cuda_test PRIVATE ${PROJECT_SOURCE_DIR}/lib/phy/upper)
    target_link_libraries(dmrs_pdsch_processor_cuda_test
            ocudu_dmrs_pdsch
            ocudu_upper_phy
            ocudu_phy_support
            ocudu_sequence_generators
            ocudu_channel_precoder
            ocudu_ran
            ocudulog
            CUDA::cudart
            GTest::gtest
            GTest::gtest_main)
    add_test(dmrs_pdsch_processor_cuda_test dmrs_pdsch_processor_cuda_test)
    set_tests_properties(dmrs_pdsch_processor_cuda_test PROPERTIES RESOURCE_LOCK ocudu_cuda_device)
endif()
