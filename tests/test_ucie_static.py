"""
UCIe static multi-protocol mode test (Multi_Protocol_Enable).

UCIe spec §3.1 static mode requirements:
  - Both stacks must carry the same protocol with identical capabilities
  - Strict slot alternation enforced: after stack X sends, next slot goes to stack (1-X)
  - NOP FLITs are inserted when the required stack has nothing to send
  - Each stack is hard-capped at 50% wire bandwidth

This test uses two symmetric stacks (1 VN each, 32 credits/VN) and a low
send interval so one stack frequently has nothing ready — exercising NOP
insertion. Watch nop_flits_sent in the statistics output.

Stack configuration:
  Stack 0 — 1 VN, 32 credits/VN
  Stack 1 — 1 VN, 32 credits/VN   (must mirror stack 0 for static mode)

External (flat) VN namespace:
  ext VN 0 → stack 0, inner VN 0
  ext VN 1 → stack 1, inner VN 0

Topology:

  [endpoint0] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [endpoint1]

Run:  sst tests/test_ucie_static.py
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
# Stack configuration — must be symmetric for static mode
# ---------------------------------------------------------------------------
NUM_STACKS      = 2
VNS_PER_STACK   = "1,1"    # identical capabilities on each stack
TOTAL_VNS       = 2
CREDITS_PER_VN  = "32,32"  # matching credit depth

MULTI_PROTOCOL_MODE = "static"

# ---------------------------------------------------------------------------
# Traffic parameters — asymmetric intervals to provoke NOP insertion
# ---------------------------------------------------------------------------
NUM_MESSAGES    = 10
MSG_SIZE        = 128   # bytes
SEND_INTERVAL   = "5ns"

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
    })

    ifaces[my_id] = iface

# ---------------------------------------------------------------------------
# Physical die-to-die link
# ---------------------------------------------------------------------------
link = sst.Link("ucie_d2d_static")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV", {"filepath": "stats.test_ucie_static.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieMultiInterface")
