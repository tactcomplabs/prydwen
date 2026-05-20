"""
UCIe multi-stack point-to-point test.

UCIe spec §3.1: a physical link supports at most 2 protocol stacks.
  Stack 0 — 2 VNs  (e.g., CXL carrying CXL.io/CXL.cache/CXL.mem via internal ARB/MUX)
  Stack 1 — 1 VN   (e.g., PCIe or Streaming)

External (flat) VN namespace seen by the endpoint:
  ext VN 0 → stack 0, inner VN 0
  ext VN 1 → stack 0, inner VN 1
  ext VN 2 → stack 1, inner VN 0

Topology:

  [endpoint0] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [endpoint1]

Run:  sst tests/test_ucie_multistack.py
"""

import sst

# ---------------------------------------------------------------------------
# Physical-layer parameters (shared by both stacks on this link)
# ---------------------------------------------------------------------------
UCIE_LANES       = 16      # standard package, 16-lane bundle
UCIE_LANE_SPEED  = 64      # 64 GT/s (UCIe 3.0)
UCIE_FLIT_FORMAT = 5       # Format 5: 256B wire / 240B payload (LatOpt no optional)
UCIE_LATENCY     = "2ns"   # die-to-die propagation + adapter latency

# ---------------------------------------------------------------------------
# Stack configuration (UCIe spec §3.1: max 2 stacks per physical link)
#
#   Stack 0: CXL — 2 VNs (VN0 + VN1), 32 credits/VN
#   Stack 1: PCIe — 1 VN (VN0),        16 credits/VN
# ---------------------------------------------------------------------------
NUM_STACKS      = 2
VNS_PER_STACK   = "2,1"    # stack 0: 2 VNs, stack 1: 1 VN
TOTAL_VNS       = 3         # must equal sum(VNS_PER_STACK)
CREDITS_PER_VN  = "32,16"  # per-stack receive-buffer credit depth

# multi_protocol_mode selects the UCIe §3.1 stack-multiplexing mode:
#
#   "enhanced" — Enhanced_Multi_Protocol_Enable (default):
#       Round-robin arbitration. Each stack can use up to 100% of wire
#       bandwidth when it is the only active one; 50/50 when both are active.
#       No NOP FLITs inserted. Stacks may carry different protocols.
#
#   "static" — Multi_Protocol_Enable:
#       Strict slot alternation enforced. After stack X sends, the next wire
#       slot MUST go to stack (1-X). If (1-X) has nothing ready, a NOP FLIT
#       is inserted to fill the slot. Each stack is capped at 50% bandwidth.
#       Both stacks must carry the same protocol with identical capabilities.
#
MULTI_PROTOCOL_MODE = "enhanced"   # change to "static" to test NOP insertion

# ---------------------------------------------------------------------------
# Traffic parameters
# ---------------------------------------------------------------------------
NUM_MESSAGES    = 10    # messages per VN per side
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
    })

    ifaces[my_id] = iface

# ---------------------------------------------------------------------------
# Physical die-to-die link — one link carries both stacks
# ---------------------------------------------------------------------------
link = sst.Link("ucie_d2d_multi")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV", {"filepath": "stats.test_ucie_multistack.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieMultiInterface")
