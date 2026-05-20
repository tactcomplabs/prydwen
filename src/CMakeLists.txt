# Prydwen element library
# Copyright (C) 2025-2026 Tactical Computing Laboratories, LLC
# All Rights Reserved
# contact@tactcomplabs.com
# See LICENSE in the top level directory for licensing details

# prydwen/src/CMakeLists.txt
# triggered via the top-level CMakeLists.txt in prydwen

set(PrydwenSrcs
    sst_tclconfig.h
    PhysChannelAPI.h
    GenericPhysChannel.h
    GenericPhysChannel.cc
    ucie/sst_tclconfig.h
    ucie/ucieFlit.h
    ucie/ucieMultiInterface.h
    ucie/ucieMultiInterface.cc
    ucie/ucieMultiEndpoint.h
    ucie/ucieMultiEndpoint.cc
    ucie/uciePhysChannel.h
    ucie/uciePhysChannel.cc
)

add_library(prydwen SHARED ${PrydwenSrcs})
target_include_directories(prydwen PUBLIC
    ${SST_INSTALL_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/ucie
)

install(TARGETS prydwen DESTINATION ${CMAKE_CURRENT_SOURCE_DIR})
install(CODE "execute_process(COMMAND sst-register prydwen prydwen_LIBDIR=${CMAKE_CURRENT_SOURCE_DIR})")

# EOF
