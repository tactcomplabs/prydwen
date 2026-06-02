"""
UCIe PhysChannel multi-stack test — 2x1 mordred mesh, num_stacks=2.

Each link in the 2x1 mesh uses prydwen.uciePhysChannel with two protocol
stacks (stack 0 and stack 1, each with 1 VN).  This exercises the multi-stack
arbitration path in UCIeAdapterBase::trySend() for the PhysChannelAPI
concrete type, which is not covered by test_ucie_physch_basic.py or
test_ucie_physch_3x3.py (both use num_stacks=1).

Uses mordred.mordredTestEP (num_vns=2) instead of merlin.test_nic.
merlin.test_nic and merlin.trafficgen both hardcode num_vns=1 when loading
their networkIF subcomponent (trafficgen's num_vns parameter is documented
but its value is ignored in the implementation).  With num_vns=1 the parent
requests total_vns=1, which mismatches num_vns_per_stack="1,1" (total=2).
mordredTestEP passes its num_vns parameter to the networkIF loader, so
setting num_vns=2 satisfies the uciePhysChannel constraint.

Implementation note — lifecycle forwarding:
  SST does not auto-propagate init()/setup()/complete()/finish() to
  SubComponents loaded with SHARE_NONE.  Any component that loads a
  SimpleNetwork subcomponent with SHARE_NONE must explicitly forward all
  four lifecycle calls to link_control in its own overrides.
  mordredTestEP does this; merlin.test_nic and merlin.trafficgen do too.
  A component that omits these overrides will silently fail to initialize
  the physical channel, causing the UCIe handshake to never run.

Topology:

  [mordredTestEP_0]                              [mordredTestEP_1]
       |  (num_vns=2)                                  |  (num_vns=2)
  mordredNicPC                               mordredNicPC
       |  port_iface                              |  port_iface
  UCIePhysChannel (stacks=2)              UCIePhysChannel (stacks=2)
       | "port"                                   | "port"
  [ep0_link]                               [ep1_link]
       | port4                                    | port4
  rtr_0_0 ---UCIePhysChannel---[rtr_link]---UCIePhysChannel--- rtr_1_0
  (id=0) port1 (rtrPortControlPC)        (rtrPortControlPC) port3 (id=1)
  (num_vns=2)                                              (num_vns=2)

Run:  sst tests/test_ucie_physch_multistack.py
"""

import sst
from sst import UnitAlgebra

testname = "test_ucie_physch_multistack"

sst.setProgramOption("stop-at", "10us")

# ---------------------------------------------------------------------------
# Simulation parameters
# ---------------------------------------------------------------------------
clk          = UnitAlgebra("1GHz")
clk_pd       = clk.invert()
link_latency = UnitAlgebra(0.8) * clk_pd
flit_size    = UnitAlgebra("64b")   # 8-byte mordred flit

# UCIe physical-layer settings — two stacks, 1 VN per stack (total_vns=2).
# Requires num_vns=2 in both the router and the endpoint (mordredTestEP).
UCIeParams = {
    "link_latency"         : "2ns",
    "num_stacks"           : 2,
    "num_vns_per_stack"    : "1,1",   # total_vns=2; matches num_vns=2 in router/endpoint
    "credits_per_vn"       : "32",
    "flit_format"          : 5,
    "num_modules"          : 1,
    "num_lanes"            : 16,
    "lane_speed_gts"       : 32,
    "multi_protocol_mode"  : "enhanced",
    "bw_limit_per_stack"   : "0,0",
    "verbose"              : 0,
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
    "num_vns"         : 2,   # must match total_vns from num_vns_per_stack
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

ep0 = sst.Component("ep_0", "mordred.mordredTestEP")
ep0.addParams({
    "id"           : 0,
    "num_peers"    : 2,
    "num_vns"      : 2,
    "num_messages" : 10,
    "message_size" : "32B",
    "clock"        : clk,
    "verbose"      : 0,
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

ep1 = sst.Component("ep_1", "mordred.mordredTestEP")
ep1.addParams({
    "id"           : 1,
    "num_peers"    : 2,
    "num_vns"      : 2,
    "num_messages" : 10,
    "message_size" : "32B",
    "clock"        : clk,
    "verbose"      : 0,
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
