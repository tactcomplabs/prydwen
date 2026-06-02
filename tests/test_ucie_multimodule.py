"""
UCIe multi-module bonding test (num_modules=2, ucieInterfaceSN).

UCIe allows 1, 2, or 4 modules to be bonded on a single physical link.
Bonding scales bandwidth linearly: with num_modules=2 and 16 lanes at
64 GT/s per module, the aggregate bandwidth is 2 × 1024 GB/s = 2.048 TB/s
and the serialization delay halves (256B wire flit at 2048 Gb/s ≈ 1ns).

This test verifies that UCIeAdapterBase correctly computes link_bw_ and
ser_delay_ns_ for a bonded configuration, and that the Init/Agree handshake
succeeds when both sides advertise the same num_modules.  A mismatch would
be caught by the fatal check in UCIeAdapterBase::init().

Stack configuration:
  Stack 0 — 1 VN, 32 credits/VN

External (flat) VN namespace:
  ext VN 0 → stack 0, inner VN 0

Topology:

  [endpoint0] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [endpoint1]

Run:  sst tests/test_ucie_multimodule.py
"""

import sst

# ---------------------------------------------------------------------------
# Physical-layer parameters — 2 bonded modules
# ---------------------------------------------------------------------------
UCIE_MODULES     = 2       # bonded modules; BW = 2 × (16 lanes × 64 GT/s)
UCIE_LANES       = 16      # standard package, 16-lane bundle per module
UCIE_LANE_SPEED  = 64      # 64 GT/s (UCIe 3.0)
UCIE_FLIT_FORMAT = 5       # Format 5: 256B wire / 240B payload (LatOpt no optional)
UCIE_LATENCY     = "2ns"   # die-to-die propagation + adapter latency

# ---------------------------------------------------------------------------
# Stack / traffic parameters
# ---------------------------------------------------------------------------
NUM_STACKS     = 1
VNS_PER_STACK  = "1"
CREDITS_PER_VN = "32"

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
        "num_total_vns": 1,
        "num_messages":  NUM_MESSAGES,
        "msg_size":      MSG_SIZE,
        "send_interval": SEND_INTERVAL,
    })

    iface = ep.setSubComponent("iface", "prydwen.ucieInterfaceSN")
    iface.addParams({
        "endpoint_id":       my_id,
        "link_latency":      UCIE_LATENCY,
        "num_stacks":        NUM_STACKS,
        "num_vns_per_stack": VNS_PER_STACK,
        "credits_per_vn":    CREDITS_PER_VN,
        "flit_format":       UCIE_FLIT_FORMAT,
        "num_modules":       UCIE_MODULES,
        "num_lanes":         UCIE_LANES,
        "lane_speed_gts":    UCIE_LANE_SPEED,
    })

    ifaces[my_id] = iface

# ---------------------------------------------------------------------------
# Physical die-to-die link
# ---------------------------------------------------------------------------
link = sst.Link("ucie_d2d_multimodule")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV",
    {"filepath": "stats.test_ucie_multimodule.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieInterfaceSN")
