"""
UCIe receiver-clock sweep driver (ucieInterfaceSN + ucieTestEndpointSN).

Parameterized SST simulation script for validating that recv-queue overflow
drops occur when and only when the receiver's drain clock is too slow to keep
up with the link bandwidth.

Usage (invoked by ctest via the CMakeLists.txt sweep loop):
  sst --add-lib-path=<BUILD>/src test_ucie_recv_clock_sweep_driver.py \\
      -- <num_modules> <num_lanes> <lane_speed_gts> <recv_interval_ns> <expect_drops>

Arguments (positional, after '--'):
  num_modules       : 1, 2, or 4 bonded UCIe modules
  num_lanes         : 8, 16, 32, or 64 lanes per module
  lane_speed_gts    : GT/s (4|8|12|16|24|32|48|64)
  recv_interval_ns  : Receiver drain clock period in nanoseconds (integer or float)
  expect_drops      : 0 = assert no drops (SWEEP_FAIL if any occur)
                      1 = assert drops occur (SWEEP_FAIL if none; SWEEP_PASS if drops seen)

Physical model:
  BW [Gbps]        = num_modules * num_lanes * lane_speed_gts
  ser_delay [ns]   = ceil(flit_bytes * 8 / BW)  -- format 5: flit_bytes=256
  Receiver keeps up when recv_interval_ns <= ser_delay_ns.

Topology:
  [sender_ep] --sender_iface.ucie_link--<latency>--receiver_iface.ucie_link-- [receiver_ep]

  sender_ep  : primary=1, num_messages=200, send_interval=1ns, recv_interval=1ns
  receiver_ep: primary=0, num_messages=200, send_interval=1ns, recv_interval=<swept>
               (non-primary — simulation ends when sender_ep finishes)

Because receiver_ep is non-primary, the simulation ends once sender_ep has sent and
received all 200 of its messages.  During that window the sender saturates the link;
if recv_interval_ns > ser_delay_ns the receiver's queue fills and flits are dropped.
receiver_ep.finish() validates the drop expectation and prints SWEEP_PASS / SWEEP_FAIL.
"""

import math
import sys
import sst

# ---------------------------------------------------------------------------
# Parse arguments
# ---------------------------------------------------------------------------
if len( sys.argv ) < 6:
    print(
        "Usage: sst test_ucie_recv_clock_sweep_driver.py -- "
        "<num_modules> <num_lanes> <lane_speed_gts> <recv_interval_ns> <expect_drops>",
        file=sys.stderr,
    )
    sys.exit( 1 )

NUM_MODULES      = int( sys.argv[1] )
NUM_LANES        = int( sys.argv[2] )
LANE_SPEED_GTS   = int( sys.argv[3] )
RECV_INTERVAL_NS = float( sys.argv[4] )
EXPECT_DROPS     = int( sys.argv[5] )   # 0 or 1

# ---------------------------------------------------------------------------
# Derived bandwidth parameters
# ---------------------------------------------------------------------------
FLIT_FORMAT      = 5      # Format 5: 256B wire / 240B payload
FLIT_TOTAL_BYTES = 256
CREDITS_PER_VN   = 32

BW_GBPS          = NUM_MODULES * NUM_LANES * LANE_SPEED_GTS   # Gbps = bits/ns
SER_DELAY_NS     = math.ceil( FLIT_TOTAL_BYTES * 8.0 / BW_GBPS )
UCIE_LATENCY     = "2ns"

# Sender saturates the link: send once per tick, credits provide backpressure.
# A 1ns send tick is faster than any serialization delay, so the credit pool
# is the effective throttle.
SEND_INTERVAL    = "1ns"
RECV_INTERVAL    = f"{RECV_INTERVAL_NS}ns"

NUM_MESSAGES     = 200    # enough to fill the 32-credit recv queue several times over
MSG_SIZE         = 240    # bytes — fits in a single Format-5 payload slot (240B)

print(
    f"[sweep] modules={NUM_MODULES} lanes={NUM_LANES} speed={LANE_SPEED_GTS}GT/s "
    f"bw={BW_GBPS}Gbps ser_delay={SER_DELAY_NS}ns "
    f"recv_interval={RECV_INTERVAL_NS}ns expect_drops={EXPECT_DROPS}"
)

# ---------------------------------------------------------------------------
# Sender endpoint (primary component — simulation ends when it finishes)
# ---------------------------------------------------------------------------
sender_ep = sst.Component( "sender_ep", "prydwen.ucieTestEndpointSN" )
sender_ep.addParams( {
    "id":                    0,
    "remote_id":             1,
    "num_total_vns":         1,
    "num_messages":          NUM_MESSAGES,
    "msg_size":              MSG_SIZE,
    "send_interval":         SEND_INTERVAL,
    "recv_interval":         SEND_INTERVAL,   # fast: sender drains quickly
    "primary":               1,
    "expect_overflow_drops": 2,               # no assertion on sender side
    "verbose":               1,
} )

sender_iface = sender_ep.setSubComponent( "iface", "prydwen.ucieInterfaceSN" )
sender_iface.addParams( {
    "endpoint_id":       0,
    "link_latency":      UCIE_LATENCY,
    "num_stacks":        1,
    "num_vns_per_stack": "1",
    "credits_per_vn":    str( CREDITS_PER_VN ),
    "flit_format":       FLIT_FORMAT,
    "num_modules":       NUM_MODULES,
    "num_lanes":         NUM_LANES,
    "lane_speed_gts":    LANE_SPEED_GTS,
    "verbose":           1,
} )

# ---------------------------------------------------------------------------
# Receiver endpoint (non-primary — validates drop expectation in finish())
# ---------------------------------------------------------------------------
receiver_ep = sst.Component( "receiver_ep", "prydwen.ucieTestEndpointSN" )
receiver_ep.addParams( {
    "id":                    1,
    "remote_id":             0,
    "num_total_vns":         1,
    "num_messages":          NUM_MESSAGES,
    "msg_size":              MSG_SIZE,
    "send_interval":         SEND_INTERVAL,   # receiver sends fast so sender can finish
    "recv_interval":         RECV_INTERVAL,   # <<< the swept parameter
    "primary":               0,               # non-primary: sim ends when sender finishes
    "expect_overflow_drops": EXPECT_DROPS,
    "verbose":               1,
} )

receiver_iface = receiver_ep.setSubComponent( "iface", "prydwen.ucieInterfaceSN" )
receiver_iface.addParams( {
    "endpoint_id":       1,
    "link_latency":      UCIE_LATENCY,
    "num_stacks":        1,
    "num_vns_per_stack": "1",
    "credits_per_vn":    str( CREDITS_PER_VN ),
    "flit_format":       FLIT_FORMAT,
    "num_modules":       NUM_MODULES,
    "num_lanes":         NUM_LANES,
    "lane_speed_gts":    LANE_SPEED_GTS,
    "verbose":           1,
} )

# ---------------------------------------------------------------------------
# Physical die-to-die link
# ---------------------------------------------------------------------------
link = sst.Link( "ucie_d2d_sweep" )
link.connect(
    ( sender_iface, "ucie_link", UCIE_LATENCY ),
    ( receiver_iface, "ucie_link", UCIE_LATENCY ),
)

# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------
sst.setStatisticLoadLevel( 7 )
sst.setStatisticOutput(
    "sst.statOutputCSV",
    { "filepath": f"stats.sweep_m{NUM_MODULES}_l{NUM_LANES}_s{LANE_SPEED_GTS}_r{RECV_INTERVAL_NS}.csv" },
)
sst.enableAllStatisticsForComponentType( "prydwen.ucieInterfaceSN" )
