"""
UCIe PhysChannel multi-stack test — 2x1 mordred mesh, num_stacks=2.

Each link in the 2x1 mesh uses prydwen.uciePhysChannel with two protocol
stacks (stack 0 and stack 1, each with 1 VN).  This exercises the multi-stack
arbitration path in UCIeAdapterBase::trySend() for the PhysChannelAPI
concrete type, which is not covered by test_ucie_physch_basic.py or
test_ucie_physch_3x3.py (both use num_stacks=1).

NOTE: This test is expected to fail with the current mordred infrastructure.
mordred.mordredNicPC and mordred.rtrPortControlPC each request num_vns=1 when
loading a PhysChannel subcomponent.  UCIePhysChannel with num_stacks=2 and
num_vns_per_stack="1,1" sums to total_vns=2, which mismatches the parent's
num_vns=1 request and triggers a fatal error:

  "num_vns_per_stack sums to 2 but parent requested 1 VNs"

Testing multi-stack UCIePhysChannel requires either:
  (a) a custom PhysChannelAPI test endpoint that requests num_vns=2, or
  (b) a mordred component variant that supports multi-VN PhysChannel.

This test is included to document the gap and serve as a starting point
once such a component exists.

Topology:

  [testnic_ep_0]                              [testnic_ep_1]
       |                                           |
  mordredNicPC                               mordredNicPC
       |  port_iface                              |  port_iface
  UCIePhysChannel (stacks=2)              UCIePhysChannel (stacks=2)
       | "port"                                   | "port"
  [ep0_link]                               [ep1_link]
       | port4                                    | port4
  rtr_0_0 ---UCIePhysChannel---[rtr_link]---UCIePhysChannel--- rtr_1_0
  (id=0) port1 (rtrPortControlPC)        (rtrPortControlPC) port3 (id=1)

Run:  sst tests/test_ucie_physch_multistack.py
"""

import sst
from sst import UnitAlgebra

testname = "test_ucie_physch_multistack"

# ---------------------------------------------------------------------------
# Simulation parameters
# ---------------------------------------------------------------------------
clk          = UnitAlgebra("1GHz")
clk_pd       = clk.invert()
link_latency = UnitAlgebra(0.8) * clk_pd
flit_size    = UnitAlgebra("64b")   # 8-byte mordred flit

# UCIe physical-layer settings — two stacks, 1 VN per stack (total_vns=2).
# mordred requests num_vns=1, so this will trigger a fatal error; see docstring.
UCIeParams = {
    "link_latency"         : "2ns",
    "num_stacks"           : 2,
    "num_vns_per_stack"    : "1,1",   # total_vns=2; parent expects 1 → fatal
    "credits_per_vn"       : "32",
    "flit_format"          : 5,
    "num_modules"          : 1,
    "num_lanes"            : 16,
    "lane_speed_gts"       : 32,
    "multi_protocol_mode"  : "enhanced",
    "bw_limit_per_stack"   : "0,0",
    "verbose"              : 1,
}

PortControlPCParams = {
    "flit_size"       : flit_size,
    "input_buf_size"  : UnitAlgebra(16) * flit_size,
    "output_buf_size" : UnitAlgebra(1)  * flit_size,
    "verbose"         : 0,
}

FixedRtrParams = {
    "verbose"         : 0,
    "clock"           : clk,
    "num_vcs"         : 1,
    "num_vns"         : 1,
    "flit_size"       : flit_size,
    "input_buf_size"  : UnitAlgebra(16) * flit_size,
    "output_buf_size" : UnitAlgebra(1)  * flit_size,
    "num_ports"       : 5,
    "num_local_ports" : 1,
}

MordredNicPCParams = {
    "verbose"         : 0,
    "clock"           : clk,
    "input_buf_size"  : "1kiB",
    "output_buf_size" : "1kiB",
}

# ---------------------------------------------------------------------------
# Routers
# ---------------------------------------------------------------------------
rtr_0 = sst.Component("rtr_0_0", "mordred.mordred_router")
rtr_0.addParam("id", 0)
rtr_0.addParams(FixedRtrParams)
rtr_0_topo = rtr_0.setSubComponent("topology", "mordred.MeshTopology")
rtr_0_topo.addParams({"verbose": 0, "xDim": 2, "yDim": 1})

rtr_1 = sst.Component("rtr_1_0", "mordred.mordred_router")
rtr_1.addParam("id", 1)
rtr_1.addParams(FixedRtrParams)
rtr_1_topo = rtr_1.setSubComponent("topology", "mordred.MeshTopology")
rtr_1_topo.addParams({"verbose": 0, "xDim": 2, "yDim": 1})

# ---------------------------------------------------------------------------
# Router-to-router link with multi-stack UCIePhysChannel
# ---------------------------------------------------------------------------
pc_rtr0_east = rtr_0.setSubComponent("portcontrol", "mordred.rtrPortControlPC", 1)
pc_rtr0_east.addParams(PortControlPCParams)
ucie_rtr0_east = pc_rtr0_east.setSubComponent("port_iface", "prydwen.uciePhysChannel", 0)
ucie_rtr0_east.addParams(UCIeParams)
ucie_rtr0_east.addParams({"port_name": "port1", "endpoint_id": 10})

pc_rtr1_west = rtr_1.setSubComponent("portcontrol", "mordred.rtrPortControlPC", 3)
pc_rtr1_west.addParams(PortControlPCParams)
ucie_rtr1_west = pc_rtr1_west.setSubComponent("port_iface", "prydwen.uciePhysChannel", 0)
ucie_rtr1_west.addParams(UCIeParams)
ucie_rtr1_west.addParams({"port_name": "port3", "endpoint_id": 11})

rtr_link = sst.Link("link_rtr0_rtr1")
rtr_0.addLink(rtr_link, "port1", link_latency)
rtr_1.addLink(rtr_link, "port3", link_latency)

# ---------------------------------------------------------------------------
# Endpoint 0
# ---------------------------------------------------------------------------
pc_rtr0_local = rtr_0.setSubComponent("portcontrol", "mordred.rtrPortControlPC", 4)
pc_rtr0_local.addParams(PortControlPCParams)
ucie_rtr0_local = pc_rtr0_local.setSubComponent("port_iface", "prydwen.uciePhysChannel", 0)
ucie_rtr0_local.addParams(UCIeParams)
ucie_rtr0_local.addParams({"port_name": "port4", "endpoint_id": 20})

ep0 = sst.Component("testnic_ep_0", "merlin.test_nic")
ep0.addParams({
    "id"           : 0,
    "num_peers"    : 2,
    "num_messages" : 10,
    "message_size" : "32B",
    "send_untimed_broadcast" : "false",
})
ep0_iface = ep0.setSubComponent("networkIF", "mordred.mordredNicPC")
ep0_iface.addParams(MordredNicPCParams)
ucie_ep0 = ep0_iface.setSubComponent("port_iface", "prydwen.uciePhysChannel", 0)
ucie_ep0.addParams(UCIeParams)
ucie_ep0.addParams({"port_name": "port", "endpoint_id": 0})

ep0_link = sst.Link("link_ep0_rtr0")
rtr_0.addLink(ep0_link, "port4", link_latency)
ep0_iface.addLink(ep0_link, "port", link_latency)

# ---------------------------------------------------------------------------
# Endpoint 1
# ---------------------------------------------------------------------------
pc_rtr1_local = rtr_1.setSubComponent("portcontrol", "mordred.rtrPortControlPC", 4)
pc_rtr1_local.addParams(PortControlPCParams)
ucie_rtr1_local = pc_rtr1_local.setSubComponent("port_iface", "prydwen.uciePhysChannel", 0)
ucie_rtr1_local.addParams(UCIeParams)
ucie_rtr1_local.addParams({"port_name": "port4", "endpoint_id": 21})

ep1 = sst.Component("testnic_ep_1", "merlin.test_nic")
ep1.addParams({
    "id"           : 1,
    "num_peers"    : 2,
    "num_messages" : 10,
    "message_size" : "32B",
    "send_untimed_broadcast" : "false",
})
ep1_iface = ep1.setSubComponent("networkIF", "mordred.mordredNicPC")
ep1_iface.addParams(MordredNicPCParams)
ucie_ep1 = ep1_iface.setSubComponent("port_iface", "prydwen.uciePhysChannel", 0)
ucie_ep1.addParams(UCIeParams)
ucie_ep1.addParams({"port_name": "port", "endpoint_id": 1})

ep1_link = sst.Link("link_ep1_rtr1")
rtr_1.addLink(ep1_link, "port4", link_latency)
ep1_iface.addLink(ep1_link, "port", link_latency)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV", {
    "filepath"  : f"./stats.{testname}.csv",
    "separator" : ", ",
})
sst.enableAllStatisticsForComponentType("prydwen.uciePhysChannel")

# EOF
