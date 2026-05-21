"""
UCIe PhysChannel 3x3 mesh test — 2 endpoints per router, 18 endpoints total.

Every link in the mesh uses ucie.UCIePhysChannel as the physical transport,
replacing mordred.genericPhysChannel.  This exercises the UCIe Init/Agree
handshake and credit flow control across a realistic multi-hop topology.

Topology overview (3x3, 2 local ports each):

     ep(0,2,0/1)   ep(1,2,0/1)   ep(2,2,0/1)
         |               |               |
     rtr_0_2 ------- rtr_1_2 ------- rtr_2_2
         |               |               |
     rtr_0_1 ------- rtr_1_1 ------- rtr_2_1
         |               |               |
     rtr_0_0 ------- rtr_1_0 ------- rtr_2_0
         |               |               |
     ep(0,0,0/1)   ep(1,0,0/1)   ep(2,0,0,0/1)

Router port assignment (mordred.MeshTopology convention):
  port0 = North  (y+1)
  port1 = East   (x+1)
  port2 = South  (y-1)
  port3 = West   (x-1)
  port4 = local endpoint 0
  port5 = local endpoint 1

Router IDs are row-major (y outer, x inner):
  rtr_id(x, y) = y * x_size + x

Endpoint IDs are column-major (x outer, y inner, then k):
  ep_id(x, y, k) = x * y_size * local_ports + y * local_ports + k

UCIePhysChannel endpoint_ids:
  NIC-side of ep link  : ep_id(x, y, k)
  Router local port    : 1000 + rtr_id * 10 + port_index
  Router inter-router port : 2000 + rtr_id * 10 + port_index

Run:  sst tests/test_ucie_physch_3x3.py
"""

import sst
from sst import UnitAlgebra

testname = "test_ucie_physch_3x3"

# ---------------------------------------------------------------------------
# Mesh parameters
# ---------------------------------------------------------------------------
X_SIZE     = 3
Y_SIZE     = 3
LOCAL_PORTS = 2   # endpoints per router → 3*3*2 = 18 total

NUM_EPS     = X_SIZE * Y_SIZE * LOCAL_PORTS   # 18
NUM_PORTS   = 4 + LOCAL_PORTS                 # 6

# ---------------------------------------------------------------------------
# Component parameters
# ---------------------------------------------------------------------------
clk          = UnitAlgebra("1GHz")
clk_pd       = clk.invert()
link_latency = UnitAlgebra(0.8) * clk_pd
flit_size    = UnitAlgebra("64b")   # 8-byte mordred flit

# All UCIePhysChannel instances use these physical-layer settings.
# Single stack / single VN — mordredNicPC and rtrPortControlPC both
# request num_vns=1, so num_vns_per_stack must sum to 1.
UCIeParams = {
    "link_latency"      : "2ns",
    "num_stacks"        : 1,
    "num_vns_per_stack" : "1",
    "credits_per_vn"    : "32",
    "flit_format"       : 5,        # 256B LatOpt, 240B payload
    "num_modules"       : 1,
    "num_lanes"         : 16,
    "lane_speed_gts"    : 32,       # 32 GT/s (UCIe 2.0)
    "verbose"           : 1,        # lifecycle messages only
}

PortControlPCParams = {
    "flit_size"       : flit_size,
    "input_buf_size"  : UnitAlgebra(16) * flit_size,
    "output_buf_size" : UnitAlgebra(1)  * flit_size,
    "verbose"         : 0,
}

RtrParams = {
    "verbose"         : 0,
    "clock"           : clk,
    "num_vcs"         : 1,
    "num_vns"         : 1,
    "flit_size"       : flit_size,
    "input_buf_size"  : UnitAlgebra(16) * flit_size,
    "output_buf_size" : UnitAlgebra(1)  * flit_size,
    "num_ports"       : NUM_PORTS,
    "num_local_ports" : LOCAL_PORTS,
}

NicPCParams = {
    "verbose"         : 0,
    "clock"           : clk,
    "input_buf_size"  : "1kiB",
    "output_buf_size" : "1kiB",
}

TestNicParams = {
    "num_messages"           : 10,
    "message_size"           : "32B",
    "send_untimed_broadcast" : "false",
    "num_peers"              : NUM_EPS,
}

# ---------------------------------------------------------------------------
# Link cache — reuse the same SST Link object when two routers share a port
# ---------------------------------------------------------------------------
_links = {}

def get_link(name):
    if name not in _links:
        _links[name] = sst.Link(name)
    return _links[name]

# ---------------------------------------------------------------------------
# Helper: attach a rtrPortControlPC + UCIePhysChannel to one router port
# ---------------------------------------------------------------------------
def attach_rtr_port(rtr, rtr_id, port_idx, port_name, link, ucie_ep_id):
    """Wire one router port with rtrPortControlPC + UCIePhysChannel.

    rtr       : SST Component (the router)
    rtr_id    : integer router id (for link naming)
    port_idx  : integer slot index == port number
    port_name : string like "port1" used for both slot and addLink
    link      : SST Link object for this connection
    ucie_ep_id: integer endpoint_id for UCIePhysChannel on this side
    """
    pc = rtr.setSubComponent("portcontrol", "mordred.rtrPortControlPC", port_idx)
    pc.addParams(PortControlPCParams)
    ucie = pc.setSubComponent("port_iface", "prydwen.uciePhysChannel", 0)
    ucie.addParams(UCIeParams)
    ucie.addParams({"port_name": port_name, "endpoint_id": ucie_ep_id})
    rtr.addLink(link, port_name, link_latency)

# ---------------------------------------------------------------------------
# Create all 9 routers and wire them up
# ---------------------------------------------------------------------------
routers = {}   # (x, y) -> sst.Component

rtr_id = 0
for y in range(Y_SIZE):
    for x in range(X_SIZE):
        rtr = sst.Component("rtr_%d_%d" % (x, y), "mordred.mordred_router")
        rtr.addParam("id", rtr_id)
        rtr.addParams(RtrParams)

        topo = rtr.setSubComponent("topology", "mordred.MeshTopology")
        topo.addParams({"verbose": 0, "xDim": X_SIZE, "yDim": Y_SIZE})

        routers[(x, y)] = (rtr, rtr_id)
        rtr_id += 1

# ---------------------------------------------------------------------------
# Inter-router links
#   North (port0) of (x,y) <-> South (port2) of (x,y+1)
#   East  (port1) of (x,y) <-> West  (port3) of (x+1,y)
# ---------------------------------------------------------------------------
for y in range(Y_SIZE):
    for x in range(X_SIZE):
        rtr, rid = routers[(x, y)]

        # North link: connect port0 of (x,y) to port2 of (x,y+1)
        if y < Y_SIZE - 1:
            peer_rtr, peer_rid = routers[(x, y + 1)]
            lnk = get_link("link_rtr_%d_%d__rtr_%d_%d" % (x, y, x, y + 1))
            attach_rtr_port(rtr,      rid,      0, "port0", lnk, 2000 + rid      * 10 + 0)
            attach_rtr_port(peer_rtr, peer_rid, 2, "port2", lnk, 2000 + peer_rid * 10 + 2)

        # East link: connect port1 of (x,y) to port3 of (x+1,y)
        if x < X_SIZE - 1:
            peer_rtr, peer_rid = routers[(x + 1, y)]
            lnk = get_link("link_rtr_%d_%d__rtr_%d_%d" % (x, y, x + 1, y))
            attach_rtr_port(rtr,      rid,      1, "port1", lnk, 2000 + rid      * 10 + 1)
            attach_rtr_port(peer_rtr, peer_rid, 3, "port3", lnk, 2000 + peer_rid * 10 + 3)

# ---------------------------------------------------------------------------
# Endpoint creation and local port wiring
#   2 endpoints per router on port4 and port5
# ---------------------------------------------------------------------------
for y in range(Y_SIZE):
    for x in range(X_SIZE):
        rtr, rid = routers[(x, y)]

        for k in range(LOCAL_PORTS):
            port_idx  = 4 + k
            port_name = "port%d" % port_idx
            ep_id     = x * Y_SIZE * LOCAL_PORTS + y * LOCAL_PORTS + k

            # Router-side: rtrPortControlPC + UCIePhysChannel
            ep_lnk = get_link("link_rtr_%d_%d__ep_%d_%d_%d" % (x, y, x, y, k))
            pc = rtr.setSubComponent("portcontrol", "mordred.rtrPortControlPC", port_idx)
            pc.addParams(PortControlPCParams)
            ucie_rtr = pc.setSubComponent("port_iface", "prydwen.uciePhysChannel", 0)
            ucie_rtr.addParams(UCIeParams)
            ucie_rtr.addParams({
                "port_name"   : port_name,
                "endpoint_id" : 1000 + rid * 10 + port_idx,
            })
            rtr.addLink(ep_lnk, port_name, link_latency)

            # Endpoint: merlin.test_nic -> mordredNicPC -> UCIePhysChannel
            ep = sst.Component("ep_%d_%d_%d" % (x, y, k), "merlin.test_nic")
            ep.addParams(TestNicParams)
            ep.addParam("id", ep_id)

            ep_iface = ep.setSubComponent("networkIF", "mordred.mordredNicPC")
            ep_iface.addParams(NicPCParams)

            ucie_ep = ep_iface.setSubComponent("port_iface", "prydwen.uciePhysChannel", 0)
            ucie_ep.addParams(UCIeParams)
            ucie_ep.addParams({
                "port_name"   : "port",
                "endpoint_id" : ep_id,
            })

            ep_iface.addLink(ep_lnk, "port", link_latency)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV", {
    "filepath"  : "./stats.%s.csv" % testname,
    "separator" : ", ",
})
sst.enableAllStatisticsForComponentType("prydwen.uciePhysChannel")

# EOF
