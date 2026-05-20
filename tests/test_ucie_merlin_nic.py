"""
UCIe point-to-point test using merlin.test_nic as the traffic generator.

merlin.test_nic is a standard SST traffic-generator that implements the
SimpleNetwork consumer API. It sends num_messages to each peer and
finishes once all expected messages have been received, making it a
convenient drop-in replacement for ucieMultiEndpoint when the goal is
basic connectivity and throughput verification rather than UCIe-specific
multi-stack behaviour.

merlin.test_nic creates its networkIF SubComponent with num_vns=1, so
UCIeMultiInterface must be configured with a single stack and single VN
(num_vns_per_stack must sum to 1).

Stack configuration:
  Stack 0 — 1 VN, 32 credits/VN

External (flat) VN namespace:
  ext VN 0 → stack 0, inner VN 0

Topology:

  [nic0] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [nic1]

Run:  sst tests/test_ucie_merlin_nic.py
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
# Stack configuration — single stack, single VN required by merlin.test_nic
# ---------------------------------------------------------------------------
NUM_STACKS     = 1
VNS_PER_STACK  = "1"
CREDITS_PER_VN = "32"

# ---------------------------------------------------------------------------
# Traffic parameters (merlin.test_nic)
# ---------------------------------------------------------------------------
NUM_PEERS    = 2
NUM_MESSAGES = 10
MESSAGE_SIZE = "64B"   # bytes; must fit within FLIT payload (240B for format 5)

# ---------------------------------------------------------------------------
# Build both NICs symmetrically
# ---------------------------------------------------------------------------
ifaces = {}

for my_id in [0, 1]:
    nic = sst.Component(f"nic{my_id}", "merlin.test_nic")
    nic.addParams({
        "id":           my_id,
        "num_peers":    NUM_PEERS,
        "num_messages": NUM_MESSAGES,
        "message_size": MESSAGE_SIZE,
    })

    iface = nic.setSubComponent("networkIF", "prydwen.ucieMultiInterface")
    iface.addParams({
        "endpoint_id":       my_id,
        "link_latency":      UCIE_LATENCY,
        "num_stacks":        NUM_STACKS,
        "num_vns_per_stack": VNS_PER_STACK,
        "credits_per_vn":    CREDITS_PER_VN,
        "flit_format":       UCIE_FLIT_FORMAT,
        "num_lanes":         UCIE_LANES,
        "lane_speed_gts":    UCIE_LANE_SPEED,
        "verbose":           7,
    })

    ifaces[my_id] = iface

# ---------------------------------------------------------------------------
# Physical die-to-die link
# ---------------------------------------------------------------------------
link = sst.Link("ucie_d2d_merlin")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV", {"filepath": "stats.test_ucie_merlin_nic.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieMultiInterface")
