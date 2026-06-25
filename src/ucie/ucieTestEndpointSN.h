#pragma once
#include "sst_tclconfig.h"

namespace UCIe {

// Test endpoint that drives traffic across all VNs of a UCIeMultiInterface.
// Load ucieInterfaceSN as the "iface" SubComponent in your SST Python script.
//
// The endpoint round-robins sends across VNs 0..num_total_vns-1 so every
// stack and inner VN gets exercised. The simulation ends once both sides have
// sent and received all messages.
//
// recv_interval (optional) runs the receive-drain clock independently from the
// send clock.  When set slower than the link serialization delay, the adapter
// recv queue fills and flits are dropped (counted by the flits_dropped_overflow
// stat on the ucieInterfaceSN subcomponent).  Use expect_overflow_drops to
// assert whether drops are expected so that ctest can validate the result.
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
      "Setting this slower than the link serialization delay causes recv-queue overflow drops.",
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
