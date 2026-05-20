"""
UCIe enhanced multi-protocol mode test — asymmetric BW limits (1,0).

Enhanced_Multi_Protocol_Enable with bw_limit_per_stack = "1,0":
  Stack 0 (CXL,  2 VNs): 50%-limited — NOP FLITs inserted to prevent
                          consecutive sends from this stack.
  Stack 1 (PCIe, 1 VN):  unrestricted — may use up to 100% wire BW;
                          consecutive FLITs from this stack are permitted.

This is the mirror image of test_ucie_enhanced_bw_limit_01.py. The
effective limit is the logical-OR of local and remote advertisements;
both endpoints advertise the same limits here. Stack 1 drives data
freely while stack 0 is NOP-constrained.

Watch nop_flits_sent (should be non-zero for stack 0 slots only) and
verify that stack 1 can accumulate consecutive sends while stack 0 is
constrained.

External (flat) VN namespace:
  ext VN 0 → stack 0, inner VN 0   (CXL)
  ext VN 1 → stack 0, inner VN 1   (CXL)
  ext VN 2 → stack 1, inner VN 0   (PCIe)

Topology:

  [endpoint0] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [endpoint1]

Run:  sst tests/test_ucie_enhanced_bw_limit_10.py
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
CREDITS_PER_VN  = "32,16"  # per-stack receive-buffer credit depth

MULTI_PROTOCOL_MODE = "enhanced"
# Stack 0 limited to 50% (1), stack 1 unrestricted (0)
BW_LIMIT_PER_STACK  = "1,0"

# ---------------------------------------------------------------------------
# Traffic parameters
# ---------------------------------------------------------------------------
NUM_MESSAGES    = 10
MSG_SIZE        = 128   # bytes
SEND_INTERVAL   = "10ns"

# ---------------------------------------------------------------------------
# Build both sides symmetrically
# ---------------------------------------------------------------------------
ifaces = {}

for (my_id, remote_id) in [(0, 1), (1, 0)]:
    ep = sst.Component(f"endpoint{my_id}", "prydwen.ucieMultiEndpoint")
    ep.addParams({
        "id":           my_id,
        "remote_id":    remote_id,
        "num_total_vns":TOTAL_VNS,
        "num_messages": NUM_MESSAGES,
        "msg_size":     MSG_SIZE,
        "send_interval":SEND_INTERVAL,
    })

    iface = ep.setSubComponent("iface", "prydwen.ucieMultiInterface")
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
link = sst.Link("ucie_d2d_enhanced_10")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV", {"filepath": "stats.test_ucie_enhanced_bw_limit_10.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieMultiInterface")
