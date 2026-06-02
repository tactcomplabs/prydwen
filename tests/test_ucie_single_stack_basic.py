"""
UCIe single-stack basic smoke test (ucieInterfaceSN + ucieTestEndpointSN).

The simplest possible UCIeInterfaceSN configuration: 1 stack, 1 VN, using
the native ucieTestEndpointSN driver (not merlin.test_nic).  This is the
canonical entry point for verifying a fresh build — it exercises only the
minimal Init/Agree handshake, credit flow, and message delivery paths.

test_ucie_merlin_nic.py covers single-stack InterfaceSN using merlin.test_nic;
this test adds coverage of the same configuration using the native endpoint,
which gives more direct control over VN counts and message sizes.

Stack configuration:
  Stack 0 — 1 VN, 32 credits/VN

External (flat) VN namespace:
  ext VN 0 → stack 0, inner VN 0

Topology:

  [endpoint0] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [endpoint1]

Run:  sst tests/test_ucie_single_stack_basic.py
"""

import sst

# ---------------------------------------------------------------------------
# Physical-layer parameters
# ---------------------------------------------------------------------------
UCIE_LANES       = 16      # standard package, 16-lane bundle
UCIE_LANE_SPEED  = 32      # 32 GT/s (UCIe 2.0)
UCIE_FLIT_FORMAT = 5       # Format 5: 256B wire / 240B payload (LatOpt no optional)
UCIE_LATENCY     = "2ns"   # die-to-die propagation + adapter latency

# ---------------------------------------------------------------------------
# Stack / traffic parameters
# ---------------------------------------------------------------------------
NUM_STACKS     = 1
VNS_PER_STACK  = "1"
CREDITS_PER_VN = "32"

NUM_MESSAGES  = 10
MSG_SIZE      = 64    # bytes — well within a single flit payload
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
        "num_lanes":         UCIE_LANES,
        "lane_speed_gts":    UCIE_LANE_SPEED,
    })

    ifaces[my_id] = iface

# ---------------------------------------------------------------------------
# Physical die-to-die link
# ---------------------------------------------------------------------------
link = sst.Link("ucie_d2d_basic")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV",
    {"filepath": "stats.test_ucie_single_stack_basic.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieInterfaceSN")
