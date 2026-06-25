#pragma once
#include "ucieAdapterBase.h"
#include <deque>
#include <vector>

namespace SST::Prydwen::UCIe {

// ---------------------------------------------------------------------------
// UCIeInterfaceSN — multi-stack UCIe adapter-layer SimpleNetwork SubComponent.
//
// Inherits all wire-protocol machinery from UCIeAdapterBase<SimpleNetwork>
// and supplies the five payload-specific hooks for SST::Interfaces::SimpleNetwork
// Request* objects. See ucieAdapterBase.h for the shared design.
//
// The caller uses a flat VN namespace: external VN 0..K-1, where K = sum of
// all stacks' num_vns.  The VN-to-stack mapping is built at construction
// from the num_vns_per_stack parameter (e.g. "2,1" → 3 total VNs).
//
// Self-addressed sends (req->dest == endpoint_id_) loop back locally without
// consuming a wire slot; all other sends go over the UCIe link.
// ---------------------------------------------------------------------------
class UCIeInterfaceSN : public UCIeAdapterBase<SST::Interfaces::SimpleNetwork> {
public:
  SST_ELI_REGISTER_SUBCOMPONENT(
    UCIeInterfaceSN,
    "prydwen",
    "ucieInterfaceSN",
    SST_ELI_ELEMENT_VERSION( 1, 0, 0 ),
    "Multi-stack UCIe adapter-layer SimpleNetwork interface",
    SST::Interfaces::SimpleNetwork
  )

  SST_ELI_DOCUMENT_PARAMS(
    { "endpoint_id", "Numeric ID for this UCIe die endpoint", "0" },
    { "link_latency", "Die-to-die propagation + adapter processing latency", "2ns" },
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

  SST_ELI_DOCUMENT_PORTS( { "ucie_link", "Physical UCIe die-to-die link — connect to remote UCIeInterfaceSN", {} } )

  SST_ELI_DOCUMENT_STATISTICS(
    { "flits_sent", "Data FLITs sent (wire FLITs, not messages)", "count", 1 },
    { "flits_received", "Data FLITs received", "count", 1 },
    { "bytes_sent", "Payload bytes sent (excludes FLIT overhead)", "bytes", 1 },
    { "bytes_received", "Payload bytes received", "bytes", 1 },
    { "credit_stalls", "Times a VN send stalled waiting for credits", "count", 1 },
    { "nop_flits_sent", "NOP FLITs inserted to satisfy per-stack BW limits", "count", 1 },
    { "flits_dropped_overflow", "Data FLITs dropped because the recv queue was full (slow consumer)", "count", 1 },
  )

  UCIeInterfaceSN( SST::ComponentId_t id, SST::Params& params, int num_vns );
  ~UCIeInterfaceSN() override = default;

  uint64_t getDroppedFlitCount() const { return dropped_flit_count_; }

  // SST::Interfaces::SimpleNetwork
  bool     send( Request* req, int vn ) override;
  Request* recv( int vn ) override;
  bool     requestToReceive( int vn ) override;
  bool     spaceToSend( int vn, int num_bits ) override;
  void     sendUntimedData( Request* req ) override;
  Request* recvUntimedData() override;
  nid_t    getEndpointID() const override { return static_cast<nid_t>( endpoint_id_ ); }

private:
  // Typed payload queues — parallel to stacks_[sid], sized in the constructor
  std::vector<std::vector<std::deque<Request*>>> send_queues_;  // [sid][ivn]
  std::vector<std::vector<std::deque<Request*>>> recv_queues_;  // [sid][ivn]
  std::deque<Request*>                           untimed_recv_queue_;

  SST::Statistics::Statistic<uint64_t>* stat_flits_dropped_overflow_ = nullptr;
  uint64_t                              dropped_flit_count_          = 0;

  // UCIeAdapterBase hooks
  bool          hasPayload( uint32_t sid, uint32_t ivn ) const override;
  void          frontFlitCost( uint32_t sid, uint32_t ivn, uint32_t& out_flits, uint64_t& out_bytes ) const override;
  UCIeFlitBase* dequeueAndWrap( uint32_t sid, uint32_t ivn ) override;
  void          deliverData( UCIeFlitBase* flit, uint32_t sid ) override;
  void          deliverUntimedData( UCIeFlitBase* flit ) override;
};

}  // namespace SST::Prydwen::UCIe
