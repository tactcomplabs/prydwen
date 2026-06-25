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

# ---------------------------------------------------------------------------
# UCIe bandwidth sweep: receiver-clock vs. link-speed correctness tests
#
# For each combination of (num_modules, num_lanes, lane_speed_gts) we register:
#   _fast : recv_interval = ser_delay_ns       -- receiver keeps up, 0 drops expected
#   _slow : recv_interval = 4 * ser_delay_ns   -- receiver falls behind, drops expected
#
# ser_delay_ns = ceil(256*8 / (num_modules*num_lanes*lane_speed_gts))
#   (Format 5: 256B wire FLIT)
#
# The fast case uses PASS_REGULAR_EXPRESSION "Simulation is complete": any
# unexpected drops cause the endpoint to fatal() and SST never prints that line.
# The slow case uses PASS_REGULAR_EXPRESSION "SWEEP_PASS": the endpoint prints
# that token when drops are confirmed.
#
# Dimensions:
#   SWEEP_MODULES : 1 2 4
#   SWEEP_LANES   : 8 16 32 64
#   SWEEP_SPEEDS  : 4 8 12 16 24 32 48 64
#   => 3 * 4 * 8 = 96 combos * 2 (fast/slow) = 192 ctest entries
#
# Run all sweep tests: ctest -R ucie_bw_sweep -j8
# ---------------------------------------------------------------------------

set(SWEEP_MODULES "1;2;4")
set(SWEEP_LANES   "8;16;32;64")
set(SWEEP_SPEEDS  "4;8;12;16;24;32;48;64")
set(FLIT_BITS     2048)   # Format 5: 256 bytes * 8 bits

set(SWEEP_DRIVER ${CMAKE_CURRENT_SOURCE_DIR}/test_ucie_recv_clock_sweep_driver.py)

foreach(mods IN LISTS SWEEP_MODULES)
  foreach(lanes IN LISTS SWEEP_LANES)
    foreach(speed IN LISTS SWEEP_SPEEDS)

      # ser_delay_ns = ceil(2048 / (mods * lanes * speed))
      math(EXPR bw_gbps "${mods} * ${lanes} * ${speed}")
      math(EXPR ser_delay_ns "(${FLIT_BITS} + ${bw_gbps} - 1) / ${bw_gbps}")
      # Overflow threshold: recv must drain faster than credits_per_vn messages accumulate.
      # Queue holds 32 entries; overflow when recv_interval > 32 * ser_delay.
      # slow_ns = 4 * 32 * ser_delay guarantees the queue fills 4x over between ticks.
      math(EXPR slow_ns "${ser_delay_ns} * 128")

      set(testBase "ucie_bw_sweep_m${mods}_l${lanes}_s${speed}")

      # --- fast case: recv_interval = ser_delay_ns, expect no drops ---
      add_test(NAME "${testBase}_fast"
               WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
               COMMAND sst --add-lib-path=${CMAKE_BINARY_DIR}/src
                       ${SWEEP_DRIVER}
                       -- ${mods} ${lanes} ${speed} ${ser_delay_ns} 0)
      set_tests_properties("${testBase}_fast"
               PROPERTIES
               TIMEOUT 120
               LABELS "all;bw_sweep"
               PASS_REGULAR_EXPRESSION "Simulation is complete")

      # --- slow case: recv_interval = 4 * ser_delay_ns, expect drops ---
      add_test(NAME "${testBase}_slow"
               WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
               COMMAND sst --add-lib-path=${CMAKE_BINARY_DIR}/src
                       ${SWEEP_DRIVER}
                       -- ${mods} ${lanes} ${speed} ${slow_ns} 1)
      set_tests_properties("${testBase}_slow"
               PROPERTIES
               TIMEOUT 120
               LABELS "all;bw_sweep"
               PASS_REGULAR_EXPRESSION "SWEEP_PASS")

    endforeach()
  endforeach()
endforeach()

# EOF
