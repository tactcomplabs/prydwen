#pragma once
#include "ucieAdapterBase.h"
#include <deque>
#include <vector>

namespace SST::Prydwen::UCIe {

// Per-(stack, inner-VN) state for reassembling a multi-fragment message.
struct ReassemblyState {
  uint32_t    msg_id{};          // sender-side message ID we're assembling
  uint32_t    frag_count{};      // total fragments expected
  uint32_t    m_count{};         // Mordred flits to synthesize (0 = direct)
  uint32_t    received_frags{};  // how many fragments have arrived so far
  SST::Event* head_event{};      // HEAD SST::Event* received on frag 0; owned until delivery
  bool        active{ false };   // true while an assembly is in progress
};

// ---------------------------------------------------------------------------
// UCIePhysChannel — multi-stack UCIe adapter-layer PhysChannel SubComponent.
//
// Inherits all wire-protocol machinery from UCIeAdapterBase<PhysChannelAPI>
// and supplies the five payload-specific hooks for raw SST::Event* objects.
// See ucieAdapterBase.h for the shared design.
//
// Fragmentation model
// -------------------
// A HEAD SST::Event* is carried on frag 0 of a P-fragment message; frags
// 1..P-1 are timing-only tokens.  The logical layer (notify_receive_ callback
// and recv_queues_) is not updated until ALL P fragments have arrived.
//
// Simulation assumption: real UCIe hardware can begin forwarding to the
// protocol layer as soon as the first flit lands (streaming).  This model
// uses bulk delivery instead — the logical layer sees all M Mordred flits
// appear simultaneously at time T = link_latency + P*ser_delay_ps.  The
// timing is correct; only the streaming behavior is absent.  This means the
// model is pessimistic for pipelined receivers that could overlap header
// decode with body reception.
//
// Credit / buffer sizing
// ----------------------
// Credits are returned one-per-fragment as each physical flit arrives, so
// num_credits >= 1 is sufficient to avoid deadlock even for multi-fragment
// packets.  However, for full pipeline throughput across a P-fragment packet,
// the sender must be able to keep all P slots in-flight simultaneously:
//
//   recommended num_credits >= ceil(max_packet_bytes / flit_payload_bytes)
//
// where max_packet_bytes is the largest logical packet the upper layer will
// ever send.  With fewer credits the sender stalls mid-packet waiting for
// each slot's credit to return before it can dispatch the next fragment,
// reducing effective throughput.
//
// Credit scope
// ------------
// This credit accounting is deliberately local to this adapter's own
// receive-slot occupancy, not to anything above it. A credit is returned
// the instant a physical fragment lands (see deliverData()), independent of
// whether the upper layer (the recv_queues_ consumer, e.g. a NoC router's
// input pipeline) has actually finished processing the reassembled message
// yet. This is not a simulation shortcut — it is how UCIe's own credit
// protocol is scoped in practice: the link/adapter layer only ever accounts
// for its own local buffer, and has no mechanism to express "my downstream
// consumer is still busy with what you last sent." Any transport riding on
// top of PhysChannelAPI that has its own bounded resource further
// downstream (e.g. a router's input-processing pipeline) needs its own,
// separate credit/flow-control loop to protect that resource — this
// adapter's credits cannot do it on their behalf. See mordred's
// RtrPortControlPC::pendingFlits_ for a concrete case where exactly this
// gap mattered (a too-small downstream credit budget deadlocked a torus
// even though this adapter's own credits were never exhausted).
//
// Port naming:
//   Set the port_name parameter to the parent component's declared port name
//   when loading this as a subcomponent (e.g. inside mordred.mordredNicPC).
//   The default "ucie_link" is used for standalone tests.
// ---------------------------------------------------------------------------
class UCIePhysChannel : public UCIeAdapterBase<SST::Prydwen::PhysChannelAPI> {
public:
  SST_ELI_REGISTER_SUBCOMPONENT(
    UCIePhysChannel,
    "prydwen",
    "uciePhysChannel",
    SST_ELI_ELEMENT_VERSION( 1, 0, 0 ),
    "Multi-stack UCIe adapter-layer PhysChannel interface",
    SST::Prydwen::PhysChannelAPI
  )

  SST_ELI_DOCUMENT_PARAMS(
    { "endpoint_id", "Numeric ID for this UCIe die endpoint", "0" },
    { "link_latency", "Die-to-die propagation + adapter processing latency", "2ns" },
    { "port_name",
      "Name of the SST::Link port to configure. "
      "Default (\"ucie_link\") is for standalone use. "
      "Set to \"port\" when loaded inside mordred.mordredNicPC "
      "or mordred.rtrPortControlPC with SHARE_PORTS.",
      "ucie_link" },
    { "num_stacks", "Number of protocol stacks on this link: 1 or 2 (UCIe spec §3.1 max)", "1" },
    { "num_vns_per_stack", "Comma-separated VN count per stack, e.g. \"2,1\" for two stacks", "1" },
    { "credits_per_vn", "Comma-separated receive-buffer credits per VN per stack, e.g. \"32,16\"", "32" },
    { "flit_format", "UCIe FLIT format 1-6 (see FlitFormat table in ucieFlit.h)", "5" },
    { "num_modules",
      "Bonded UCIe modules on this link: 1, 2, or 4. "
      "Both endpoints must match; BW scales linearly.",
      "1" },
    { "num_lanes", "UCIe lane count per module: 8 (std), 16 (std), 32 (std 3.0+/adv), 64 (adv)", "16" },
    { "lane_speed_gts", "UCIe lane speed in GT/s: 4|8|12|16 (UCIe 1.0), 24|32 (UCIe 2.0), 48|64 (UCIe 3.0)", "32" },
    { "multi_protocol_mode",
      "Stack multiplexing mode when num_stacks=2 (UCIe spec §3.1): "
      "\"static\" (strict 50%% alternation) or "
      "\"enhanced\" (per-stack BW negotiated via INIT/AGREE).",
      "enhanced" },
    { "bw_limit_per_stack",
      "Comma-separated per-stack BW limit bits (enhanced mode only). "
      "0 = unrestricted; 1 = 50%%-limited (NOP insertion enforced). "
      "Effective limit = local OR remote (conservative wins).",
      "0" },
    { "verbose", "Output verbosity level: 1=lifecycle, 2=per-message, 7=detailed debug", "5" },
  )

  SST_ELI_DOCUMENT_PORTS(
    { "ucie_link",
      "Physical UCIe die-to-die link — used in standalone mode. "
      "Set port_name=\"port\" when loaded inside mordredNicPC/rtrPortControlPC.",
      {} }
  )

  SST_ELI_DOCUMENT_STATISTICS(
    { "flits_sent", "Data FLITs sent (wire FLITs, not messages)", "count", 1 },
    { "flits_received", "Data FLITs received", "count", 1 },
    { "bytes_sent", "FLIT payload slots used for sent data", "bytes", 1 },
    { "bytes_received", "FLIT payload slots used for received data", "bytes", 1 },
    { "credit_stalls", "Times a VN send stalled waiting for credits", "count", 1 },
    { "nop_flits_sent", "NOP FLITs inserted to satisfy per-stack BW limits", "count", 1 },
    { "messages_dropped_overflow",
      "Reassembled messages dropped because the recv queue was full (slow consumer). "
      "Note: this counts logical messages (post-reassembly), not wire FLITs. "
      "Credits are still returned on drop so the sender pipeline keeps flowing.",
      "count", 1 },
  )

  UCIePhysChannel( SST::ComponentId_t id, SST::Params& params, int num_vns );
  ~UCIePhysChannel() override = default;

  uint64_t getDroppedMessageCount() const { return dropped_message_count_; }

  // SST::Prydwen::PhysChannelAPI
  bool        send( const PhysChannelFlitDescriptor& desc, int ext_vn ) override;
  SST::Event* recv( int ext_vn ) override;
  bool        requestToReceive( int ext_vn ) override;
  bool        spaceToSend( int ext_vn, int num_bits ) override;
  void        sendUntimedData( SST::Event* payload ) override;
  SST::Event* recvUntimedData() override;
  uint32_t    getFlitPayloadBytes() const override;

  void setNetworkFlitSize( uint32_t bits ) override { network_flit_size_ = bits; }
  void setFlitFactory( FlitFactory factory ) override { flit_factory_ = std::move( factory ); }

private:
  // Send queues hold pre-built UCIePhysFragFlit objects (one per UCIe physical flit).
  // dequeueAndWrap() pops and returns them directly without further wrapping.
  std::vector<std::vector<std::deque<UCIePhysFragFlit*>>> send_queues_;  // [sid][ivn]
  std::vector<std::vector<std::deque<SST::Event*>>>       recv_queues_;  // [sid][ivn]
  std::deque<SST::Event*>                                 untimed_recv_queue_;

  // Per-VN reassembly state for incoming fragment streams
  std::vector<std::vector<ReassemblyState>> reassembly_;  // [sid][ivn]

  SST::Statistics::Statistic<uint64_t>* stat_messages_dropped_overflow_ = nullptr;
  uint64_t                              dropped_message_count_           = 0;

  // Fragmentation parameters (set during transportSetup via PhysChannelAPI hooks)
  uint32_t    network_flit_size_{ 0 };  // logical Mordred flit width in bits
  uint32_t    next_msg_id_{ 0 };        // monotonic send-side message counter
  FlitFactory flit_factory_;            // factory to synthesize M Mordred flits on receive

  // UCIeAdapterBase hooks
  bool          hasPayload( uint32_t sid, uint32_t ivn ) const override;
  void          frontFlitCost( uint32_t sid, uint32_t ivn, uint32_t& out_flits, uint64_t& out_bytes ) const override;
  UCIeFlitBase* dequeueAndWrap( uint32_t sid, uint32_t ivn ) override;
  void          deliverData( UCIeFlitBase* flit, uint32_t sid ) override;
  void          deliverUntimedData( UCIeFlitBase* flit ) override;
};

}  // namespace SST::Prydwen::UCIe
