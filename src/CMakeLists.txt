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
)

add_library(prydwen SHARED ${PrydwenSrcs})
target_include_directories(prydwen PUBLIC ${SST_INSTALL_DIR}/include)

install(TARGETS prydwen DESTINATION ${CMAKE_CURRENT_SOURCE_DIR})
install(CODE "execute_process(COMMAND sst-register prydwen prydwen_LIBDIR=${CMAKE_CURRENT_SOURCE_DIR})")

add_subdirectory(ucie)

# EOF
