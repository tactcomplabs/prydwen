#pragma once
#include "sst_tclconfig.h"

namespace UCIe {

// Test endpoint that drives traffic across all VNs of a UCIeInterfaceSN.
// Load ucieInterfaceSN as the "iface" SubComponent in your SST Python script.
//
// The endpoint round-robins sends across VNs 0..num_total_vns-1 so every
// stack and inner VN gets exercised.  Sending and receiving run on independent
// SST clocks (send_interval and recv_interval) so that either rate can be
// swept without affecting the other.
//
// ── Receive drain model ───────────────────────────────────────────────────────
// recvClockTick() drains ALL messages queued in the adapter on every tick —
// it loops over every VN until requestToReceive() returns false.  This mirrors
// a fully-pipelined consumer: FLITs arrive back-to-back at link rate, the
// recv queue (depth = credits_per_vn, default 32) absorbs bursts between ticks,
// and the tick handler empties it in one shot.
//
// Consequence for recv_interval sizing:
//   The queue fills at rate:  1 FLIT per ser_delay_ns
//   Queue capacity:           credits_per_vn FLITs
//   Maximum safe recv_interval = credits_per_vn × ser_delay_ns
//
// Setting recv_interval > credits_per_vn × ser_delay_ns causes the queue to
// overflow; arriving FLITs are dropped and counted in the ucieInterfaceSN
// flits_dropped_overflow statistic.  Use expect_overflow_drops to assert
// whether drops are expected so that ctest can validate the result.
//
// Reference: docs/ucie_bw_reference.xlsx contains pre-computed min recv
// intervals and clock rates for every Modules × Lanes × Speed combination.
class UCIeTestEndpointSN : public SST::Component {
public:
  SST_ELI_REGISTER_COMPONENT(
    UCIeTestEndpointSN,
    "prydwen",
    "ucieTestEndpointSN",
    SST_ELI_ELEMENT_VERSION( 1, 0, 0 ),
    "Test endpoint component for the UCIe multi-stack SimpleNetwork interface",
    COMPONENT_CATEGORY_NETWORK
  )

  SST_ELI_DOCUMENT_PARAMS(
    { "id", "Endpoint ID (must match UCIeMultiInterface endpoint_id)", "0" },
    { "remote_id", "ID of the remote endpoint to send messages to", "1" },
    { "num_messages", "Total messages to send per VN before finishing", "10" },
    { "msg_size", "Message size in bytes", "64" },
    { "send_interval", "Simulation time between send clock ticks", "10ns" },
    { "recv_interval",
      "Simulation time between receive-drain clock ticks. "
      "Defaults to send_interval when omitted. "
      "Each tick drains ALL queued messages (drain-all model), so the binding constraint "
      "is the queue depth, not the per-FLIT serialization time: "
      "recv_interval must be < credits_per_vn * ser_delay_ns to avoid overflow drops. "
      "ser_delay_ns = ceil(flit_wire_bytes * 8 / link_bw_gbps). "
      "See docs/ucie_bw_reference.xlsx for pre-computed values.",
      "" },
    { "num_total_vns", "Total VN count across all stacks (must match UCIeMultiInterface)", "1" },
    { "expect_overflow_drops",
      "0 = assert no recv-queue overflow drops occurred (fatal in finish() if any); "
      "1 = assert at least one drop occurred (fatal in finish() if none); "
      "2 = no assertion (default, backwards-compatible).",
      "2" },
    { "primary",
      "1 = register as SST primary component (simulation ends when this endpoint is done); "
      "0 = non-primary: simulation ends when other primary components finish, "
      "this endpoint just reports stats in finish().",
      "1" },
    { "verbose", "Output verbosity level: 1=lifecycle, 2=per-message, 7=detailed debug", "5" },
  )

  SST_ELI_DOCUMENT_SUBCOMPONENT_SLOTS(
    { "iface", "SimpleNetwork interface (load ucie.UCIeMultiInterface)", "SST::Interfaces::SimpleNetwork" }
  )

  UCIeTestEndpointSN( SST::ComponentId_t id, SST::Params& params );
  ~UCIeTestEndpointSN() override = default;

  void init( unsigned int phase ) override;
  void setup() override;
  void finish() override;

private:
  bool clockTick( SST::Cycle_t cycle );
  bool recvClockTick( SST::Cycle_t cycle );
  bool onReceive( int vn );
  bool onSendReady( int vn );
  void checkDone();

  SST::Output                     out_;
  SST::Interfaces::SimpleNetwork* iface_;

  int64_t  my_id_;
  int64_t  remote_id_;
  uint32_t num_total_vns_;
  uint32_t num_messages_;  // messages per VN
  uint32_t msg_size_bytes_;
  uint32_t expect_overflow_drops_;  // 0=assert-none, 1=assert-some, 2=no-check
  bool     is_primary_;

  // Counters per external VN
  std::vector<uint32_t> msgs_sent_;
  std::vector<uint32_t> msgs_received_;

  uint32_t next_send_vn_;  // round-robin send VN
  bool     send_done_;
  bool     recv_done_;
};

}  // namespace UCIe
