"""
UCIe enhanced multi-protocol mode test — both stacks BW-limited (1,1).

Enhanced_Multi_Protocol_Enable with bw_limit_per_stack = "1,1":
  Stack 0 (CXL,  2 VNs): 50%-limited — NOP FLITs inserted after every send
                          from this stack; the next wire slot must go to stack 1.
  Stack 1 (PCIe, 1 VN):  50%-limited — same constraint; next slot must go
                          to stack 0.

Both endpoints advertise identical limits so there is no negotiation
asymmetry: effective_bw_limit = 1 for both stacks on both sides.

The arbitration path tested here differs from test_ucie_static.py (which
uses Multi_Protocol_Enable / strict-static mode) and from the asymmetric
test (which tests the INIT/AGREE negotiation path).  This test exercises
the enhanced-mode NOP-insertion branch in UCIeAdapterBase::trySend() when
last_was_limited is true for BOTH stacks, verifying that the arbiter
correctly alternates stacks and inserts NOPs on both sides.

Expected statistic outcome: nop_flits_sent > 0 on both endpoints.

External (flat) VN namespace:
  ext VN 0 → stack 0, inner VN 0   (CXL)
  ext VN 1 → stack 0, inner VN 1   (CXL)
  ext VN 2 → stack 1, inner VN 0   (PCIe)

Topology:

  [endpoint0] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [endpoint1]

Run:  sst tests/test_ucie_enhanced_bw_limit_11.py
"""

import sst

# ---------------------------------------------------------------------------
# Physical-layer parameters
# ---------------------------------------------------------------------------
UCIE_LANES       = 16      # standard package, 16-lane bundle
UCIE_LANE_SPEED  = 64      # 64 GT/s (UCIe 3.0)
UCIE_FLIT_FORMAT = 5       # Format 5: 256B wire / 240B payload (LatOpt no optional)
UCIE_LATENCY     = "2ns"   # die-to-die propagation + adapter latency

# ---------------------------------------------------------------------------
# Stack configuration
# ---------------------------------------------------------------------------
NUM_STACKS      = 2
VNS_PER_STACK   = "2,1"    # stack 0: 2 VNs (CXL), stack 1: 1 VN (PCIe)
TOTAL_VNS       = 3
CREDITS_PER_VN  = "32,16"

MULTI_PROTOCOL_MODE = "enhanced"
# Both stacks limited — NOP insertion enforced for every send on both stacks.
BW_LIMIT_PER_STACK  = "1,1"

# ---------------------------------------------------------------------------
# Traffic parameters
# ---------------------------------------------------------------------------
NUM_MESSAGES  = 10
MSG_SIZE      = 128   # bytes
SEND_INTERVAL = "10ns"

# ---------------------------------------------------------------------------
# Build both sides symmetrically
# ---------------------------------------------------------------------------
ifaces = {}

for (my_id, remote_id) in [(0, 1), (1, 0)]:
    ep = sst.Component(f"endpoint{my_id}", "prydwen.ucieTestEndpointSN")
    ep.addParams({
        "id":            my_id,
        "remote_id":     remote_id,
        "num_total_vns": TOTAL_VNS,
        "num_messages":  NUM_MESSAGES,
        "msg_size":      MSG_SIZE,
        "send_interval": SEND_INTERVAL,
    })

    iface = ep.setSubComponent("iface", "prydwen.ucieInterfaceSN")
    iface.addParams({
        "endpoint_id":         my_id,
        "link_latency":        UCIE_LATENCY,
        "num_stacks":          NUM_STACKS,
        "num_vns_per_stack":   VNS_PER_STACK,
        "credits_per_vn":      CREDITS_PER_VN,
        "flit_format":         UCIE_FLIT_FORMAT,
        "num_lanes":           UCIE_LANES,
        "lane_speed_gts":      UCIE_LANE_SPEED,
        "multi_protocol_mode": MULTI_PROTOCOL_MODE,
        "bw_limit_per_stack":  BW_LIMIT_PER_STACK,
    })

    ifaces[my_id] = iface

# ---------------------------------------------------------------------------
# Physical die-to-die link
# ---------------------------------------------------------------------------
link = sst.Link("ucie_d2d_enhanced_11")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics — nop_flits_sent should be > 0 for both stacks on both endpoints
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV",
    {"filepath": "stats.test_ucie_enhanced_bw_limit_11.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieInterfaceSN")
