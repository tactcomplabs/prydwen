# UCIe element library
# Copyright (C) 2025-2026 Tactical Computing Laboratories, LLC
# All Rights Reserved
# contact@tactcomplabs.com
# See LICENSE in the top level directory for licensing details

# prydwen/src/ucie/CMakeLists.txt
# triggered via prydwen/src/CMakeLists.txt

set(UcieSrcs
    sst_tclconfig.h
    ucieFlit.h
    ucieMultiInterface.h
    ucieMultiInterface.cc
    ucieMultiEndpoint.h
    ucieMultiEndpoint.cc
    uciePhysChannel.h
    uciePhysChannel.cc
)

add_library(ucie SHARED ${UcieSrcs})
target_include_directories(ucie PUBLIC
    ${SST_INSTALL_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)

install(TARGETS ucie DESTINATION ${CMAKE_CURRENT_SOURCE_DIR})
install(CODE "execute_process(COMMAND sst-register ucie ucie_LIBDIR=${CMAKE_CURRENT_SOURCE_DIR})")

# EOF
