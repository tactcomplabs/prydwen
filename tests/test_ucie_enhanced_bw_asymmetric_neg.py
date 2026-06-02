"""
UCIe enhanced multi-protocol mode — asymmetric BW-limit negotiation.

Each endpoint advertises OPPOSITE per-stack bandwidth limits:

  endpoint0: bw_limit_per_stack = "0,1"   (stack 0 unrestricted, stack 1 limited)
  endpoint1: bw_limit_per_stack = "1,0"   (stack 0 limited, stack 1 unrestricted)

UCIe spec §3.1 (Enhanced_Multi_Protocol_Enable): the effective per-stack BW
limit is the logical-OR of what both sides advertise.  The conservative side
always wins.  After negotiation both stacks end up limited:

  stack 0: local_ep0=0, remote_ep0=1  →  effective = 0 | 1 = 1  (50%-limited)
  stack 1: local_ep0=1, remote_ep0=0  →  effective = 1 | 0 = 1  (50%-limited)

Both endpoints receive each other's STACK_INIT, compute identical effective
values, and confirm them in STACK_AGREE.  Any mismatch would be caught by the
init-time fatal check in UCIeAdapterBase::init().

Expected statistic outcome: nop_flits_sent > 0 for both stacks on both sides.

External (flat) VN namespace:
  ext VN 0 → stack 0, inner VN 0   (CXL)
  ext VN 1 → stack 0, inner VN 1   (CXL)
  ext VN 2 → stack 1, inner VN 0   (PCIe)

Topology:

  [endpoint0] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [endpoint1]

Run:  sst tests/test_ucie_enhanced_bw_asymmetric_neg.py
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
# Stack configuration — two stacks, 2+1 VNs (same as multistack test)
# ---------------------------------------------------------------------------
NUM_STACKS      = 2
VNS_PER_STACK   = "2,1"   # stack 0: 2 VNs (CXL), stack 1: 1 VN (PCIe)
TOTAL_VNS       = 3
CREDITS_PER_VN  = "32,16"

MULTI_PROTOCOL_MODE = "enhanced"

# Asymmetric: each endpoint advertises limits for the opposite stack.
# After OR negotiation, both stacks become 50%-limited on every endpoint.
BW_LIMIT_EP0 = "0,1"   # ep0: stack 0 unrestricted, stack 1 limited
BW_LIMIT_EP1 = "1,0"   # ep1: stack 0 limited, stack 1 unrestricted

# ---------------------------------------------------------------------------
# Traffic parameters
# ---------------------------------------------------------------------------
NUM_MESSAGES  = 10
MSG_SIZE      = 128   # bytes
SEND_INTERVAL = "10ns"

# ---------------------------------------------------------------------------
# Build the two sides with different bw_limit_per_stack advertisements
# ---------------------------------------------------------------------------
bw_limits = {0: BW_LIMIT_EP0, 1: BW_LIMIT_EP1}
ifaces    = {}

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
        "bw_limit_per_stack":  bw_limits[my_id],  # different per endpoint
    })

    ifaces[my_id] = iface

# ---------------------------------------------------------------------------
# Physical die-to-die link
# ---------------------------------------------------------------------------
link = sst.Link("ucie_d2d_asymmetric_neg")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV",
    {"filepath": "stats.test_ucie_enhanced_bw_asymmetric_neg.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieInterfaceSN")
