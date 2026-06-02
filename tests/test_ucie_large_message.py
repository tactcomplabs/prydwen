"""
UCIe large-message multi-credit test (ucieInterfaceSN).

UCIeInterfaceSN maps a SimpleNetwork::Request to however many UCIe flit
payload slots its size requires: flit_cost = ceil(size_bytes / flit_payload_bytes).
With format 5 (240B payload) and msg_size=480B, each message costs 2 credits.
With credits_per_vn=4, at most 2 such messages can be in-flight simultaneously
before spaceToSend() returns false and the credit-stall counter increments.

This exercises code paths in:
  - spaceToSend()     — checks credits_available[ivn] >= flit_cost (not just >= 1)
  - frontFlitCost()   — computes ceil(size_in_bits/8 / flit_payload_bytes)
  - credit_stalls     — incremented when credits_available < flit_cost

Stack configuration:
  Stack 0 — 1 VN, 4 credits/VN

External (flat) VN namespace:
  ext VN 0 → stack 0, inner VN 0

Topology:

  [endpoint0] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [endpoint1]

Run:  sst tests/test_ucie_large_message.py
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
# Stack configuration — tight credit depth to provoke stalls
# ---------------------------------------------------------------------------
NUM_STACKS     = 1
VNS_PER_STACK  = "1"
# 4 credits, 2 per 480B message → max 2 in-flight before spaceToSend stalls
CREDITS_PER_VN = "4"

# ---------------------------------------------------------------------------
# Traffic parameters — 480B messages cost 2 UCIe flit slots each (240B payload)
# ---------------------------------------------------------------------------
NUM_MESSAGES  = 20
MSG_SIZE      = 480    # bytes; = 2 * flit_payload_bytes → flit_cost = 2 credits
SEND_INTERVAL = "5ns"  # faster than the link serialization to provoke stalls

# ---------------------------------------------------------------------------
# Build both sides symmetrically
# ---------------------------------------------------------------------------
ifaces = {}

for (my_id, remote_id) in [(0, 1), (1, 0)]:
    ep = sst.Component(f"endpoint{my_id}", "prydwen.ucieTestEndpointSN")
    ep.addParams({
        "id":            my_id,
        "remote_id":     remote_id,
        "num_total_vns": 1,
        "num_messages":  NUM_MESSAGES,
        "msg_size":      MSG_SIZE,
        "send_interval": SEND_INTERVAL,
        "verbose":       2,
    })

    iface = ep.setSubComponent("iface", "prydwen.ucieInterfaceSN")
    iface.addParams({
        "endpoint_id":       my_id,
        "link_latency":      UCIE_LATENCY,
        "num_stacks":        NUM_STACKS,
        "num_vns_per_stack": VNS_PER_STACK,
        "credits_per_vn":    CREDITS_PER_VN,
        "flit_format":       UCIE_FLIT_FORMAT,
        "num_lanes":         UCIE_LANES,
        "lane_speed_gts":    UCIE_LANE_SPEED,
        "verbose":           2,
    })

    ifaces[my_id] = iface

# ---------------------------------------------------------------------------
# Physical die-to-die link
# ---------------------------------------------------------------------------
link = sst.Link("ucie_d2d_large_msg")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics — watch credit_stalls; should be > 0 given tight credits_per_vn
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV",
    {"filepath": "stats.test_ucie_large_message.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieInterfaceSN")
