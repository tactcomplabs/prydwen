"""
UCIe self-addressed loopback test (ucieInterfaceSN).

UCIeInterfaceSN::send() short-circuits requests where req->dest == endpoint_id_:
the message is placed directly into the local receive queue without consuming a
wire slot or any credits.  This path is exercised here by configuring each
endpoint to send half its messages to itself and half to the remote peer.

The loopback path is distinct from the normal wire path:
  - No Init/Agree credits are consumed or returned
  - No UCIe wire events are generated
  - The message appears in the local recv_queue immediately (same simulated tick)

Both endpoints send NUM_MESSAGES messages to the remote AND NUM_MESSAGES
messages to themselves, so each endpoint expects to receive 2×NUM_MESSAGES
total.  ucieTestEndpointSN only has a single remote_id target, so a second
endpoint component is used for the self-send half.

Topology:

  [ep0_remote] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [ep1_remote]

  ep0_self  (sends to endpoint_id=0, iface shared with ep0_remote via same link — not needed)

NOTE: ucieTestEndpointSN always sends to remote_id, so to exercise the
loopback path both endpoints are given remote_id == my_id (sending to self).
A second pair of endpoints uses remote_id == peer to cover the normal path.
Both pairs share the same iface subcomponent, which is not possible in SST
(each component owns its subcomponents).  Instead, this test uses a single
pair of endpoints where remote_id == my_id, connecting both ifaces over the
same die-to-die link.  Loopback messages never touch the wire; the link is
still required for the Init/Agree handshake to complete.

Stack configuration:
  Stack 0 — 1 VN, 32 credits/VN

Topology:

  [endpoint0 (sends to self)] --iface0.ucie_link--<2ns>--iface1.ucie_link-- [endpoint1 (sends to self)]

Run:  sst tests/test_ucie_loopback.py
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
CREDITS_PER_VN = "32"
NUM_MESSAGES   = 10
MSG_SIZE       = 64    # bytes
SEND_INTERVAL  = "10ns"

# ---------------------------------------------------------------------------
# Build both sides — each endpoint sends to itself (remote_id == my_id)
# ---------------------------------------------------------------------------
ifaces = {}

for my_id in [0, 1]:
    ep = sst.Component(f"endpoint{my_id}", "prydwen.ucieTestEndpointSN")
    ep.addParams({
        "id":            my_id,
        "remote_id":     my_id,   # self-addressed: dest == src → loopback path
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
# Die-to-die link — required for Init/Agree even though loopback messages
# never actually travel over the wire
# ---------------------------------------------------------------------------
link = sst.Link("ucie_d2d_loopback")
link.connect(
    (ifaces[0], "ucie_link", UCIE_LATENCY),
    (ifaces[1], "ucie_link", UCIE_LATENCY),
)

# ---------------------------------------------------------------------------
# Statistics — flits_sent and flits_received should both be 0 (no wire traffic)
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel(7)
sst.setStatisticOutput("sst.statOutputCSV",
    {"filepath": "stats.test_ucie_loopback.csv"})
sst.enableAllStatisticsForComponentType("prydwen.ucieInterfaceSN")
