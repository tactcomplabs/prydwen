"""
UCIe FLIT format 2 test (68B wire, 64B payload).

All other tests use FLIT format 5 (256B wire, 240B payload).  This test
uses format 2 (68B: 2B header + 64B payload + 2B CRC) to verify that the
FLIT format table (ucieFlit.h) is correctly wired into the serialization
delay and credit accounting for a smaller format.

Format 2 constraints (UCIe spec Table 3-7):
  - Lane speed must be ≤ 32 GT/s; faster speeds are "Not Supported"
  - Single stack only (multi-protocol requires formats 3-6)

With 16 lanes at 16 GT/s: BW = 256 Gb/s = 32 GB/s
ser_delay_ns_ = ceil(68B × 8 / 32000 Mb/s) = ceil(0.017 μs) = 1ns (rounds up to 1)

Stack configuration:
  Stack 0 — 1 VN, 32 credits/VN

External (flat) VN namespace:
  ext VN 0 → stack 0, inner VN 0

Topology:

  [endpoint0] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [endpoint1]

Run:  sst tests/test_ucie_flit_format2.py
"""

import sst

# ---------------------------------------------------------------------------
# Physical-layer parameters — format 2 requires speed ≤ 32 GT/s
# ---------------------------------------------------------------------------
UCIE_LANES       = 16     # standard package
UCIE_LANE_SPEED  = 16     # 16 GT/s (UCIe 1.0); format 2 is Not Supported at > 32 GT/s
UCIE_FLIT_FORMAT = 2      # Format 2: 68B wire / 64B payload (2B hdr + 64B PL + 2B CRC)
UCIE_LATENCY     = "2ns"

# ---------------------------------------------------------------------------
# Stack / traffic parameters — msg_size ≤ 64B (fits in one format-2 flit slot)
# ---------------------------------------------------------------------------
CREDITS_PER_VN = "32"
NUM_MESSAGES   = 10
MSG_SIZE       = 32    # bytes — fits within the 64B format-2 payload
SEND_INTERVAL  = "10ns"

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
        "num_stacks":        1,
        "num_vns_per_stack": "1",
        "credits_per_vn":    CREDITS_PER_VN,
        "flit_format":       UCIE_FLIT_FORMAT,
        "num_lanes":         UCIE_LANES,
        "lane_speed_gts":    UCIE_LANE_SPEED,
    })

    ifaces[my_id] = iface

# ---------------------------------------------------------------------------
# Physical die-to-die link
# ---------------------------------------------------------------------------
link = sst.Link("ucie_d2d_fmt2")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV",
    {"filepath": "stats.test_ucie_flit_format2.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieInterfaceSN")
