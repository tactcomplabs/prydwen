# Prydwen tests
# Copyright (C) 2025-2026 Tactical Computing Laboratories, LLC
# All Rights Reserved
# contact@tactcomplabs.com
# See LICENSE in the top level directory for licensing details

# prydwen/tests/CMakeLists.txt
# triggered via the top-level CMakeLists.txt in prydwen

set(UCIE_SST_TEST_SRCS
    test_ucie_static.py
    test_ucie_multistack.py
    test_ucie_enhanced_bw_limit_01.py
    test_ucie_enhanced_bw_limit_10.py
    test_ucie_enhanced_bw_limit_11.py
    test_ucie_enhanced_bw_asymmetric_neg.py
    test_ucie_large_message.py
    test_ucie_flit_format2.py
    test_ucie_loopback.py
    test_ucie_merlin_nic.py
    test_ucie_multimodule.py
    test_ucie_single_stack_basic.py
    test_ucie_physch_basic.py
    test_ucie_physch_3x3.py
    test_ucie_physch_multistack.py
)

set(passRegex "Simulation is complete")

foreach(testSrc ${UCIE_SST_TEST_SRCS})
    get_filename_component(testName ${testSrc} NAME_WE)
    add_test(NAME ${testName}
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
            COMMAND sst --add-lib-path=${CMAKE_BINARY_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/${testSrc})
    set_tests_properties(${testName}
            PROPERTIES
            TIMEOUT 30
            LABELS "all"
            PASS_REGULAR_EXPRESSION "${passRegex}")
endforeach(testSrc)

# EOF
