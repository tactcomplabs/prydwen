#pragma once
#include "sst_tclconfig.h"
#include <deque>
#include <vector>
#include <string>
#include "ucieFlit.h"

namespace SST::UCIe {

// ---------------------------------------------------------------------------
// Per-stack internal state (one per protocol stack sharing the physical link).
// These are plain C++ structs managed directly by UCIeMultiInterface — they
// are not SST SubComponents so no ELI registration is required.
// ---------------------------------------------------------------------------
struct StackState {
    int      stack_id;
    uint32_t num_vns;
    uint32_t num_credits;  // receive-buffer credits per VN, advertised to remote

    // Per-VN send/receive queues and credit counters
    std::vector<std::deque<SST::Interfaces::SimpleNetwork::Request*>> send_queues;
    std::vector<std::deque<SST::Interfaces::SimpleNetwork::Request*>> recv_queues;
    std::vector<uint32_t> credits_available;  // send credits granted by remote
    std::vector<uint32_t> credits_to_return;  // received FLITs pending ACK

    uint32_t last_vn_sent;  // last inner VN that sent (round-robin within stack)

    // Bandwidth-limit negotiation (UCIe spec §3.1, Enhanced_Multi_Protocol_Enable).
    // local_bw_limit:     what this side advertises in its INIT FLIT.
    // remote_bw_limit:    what the remote side advertised in its INIT FLIT.
    // effective_bw_limit: final agreed value = local || remote (conservative wins).
    //   false → stack receiver accepts 100% BW; consecutive FLITs from this
    //           stack are permitted — no NOP insertion required.
    //   true  → stack receiver is limited to 50% BW; the transmitter must
    //           not send consecutive FLITs from this stack (NOP insertion
    //           enforced exactly as in Multi_Protocol_Enable static mode).
    bool local_bw_limit;
    bool remote_bw_limit;
    bool effective_bw_limit;

    // Handshake state
    bool remote_init_received; // true once remote's per-stack UCIeInitFlit arrives
    bool agree_received;       // true once remote's per-stack UCIeAgreeFlit arrives

    // enabled: false for stacks whose stack_id >= effective_num_stacks_ (i.e.,
    // the remote side does not support this stack). Disabled stacks are never
    // scheduled by trySend() and never expect INIT/AGREE FLITs.
    bool enabled;

    // Effective VN count after negotiation: min(local num_vns, remote num_vns).
    // Set when the per-stack UCIeInitFlit is received.
    uint32_t effective_num_vns;

    StackState(int sid, uint32_t nvns, uint32_t creds, bool bw_lim, bool ena = true)
        : stack_id(sid), num_vns(nvns), num_credits(creds)
        , send_queues(nvns), recv_queues(nvns)
        , credits_available(nvns, 0)
        , credits_to_return(nvns, 0)
        , last_vn_sent(0)
        , local_bw_limit(bw_lim)
        , remote_bw_limit(false)
        , effective_bw_limit(bw_lim)
        , remote_init_received(false)
        , agree_received(false)
        , enabled(ena)
        , effective_num_vns(nvns)
    {}
};

// ---------------------------------------------------------------------------
// UCIeMultiInterface — multi-stack UCIe adapter-layer SimpleNetwork SubComponent.
//
// UCIe spec §3.1: a single physical die-to-die link supports at most 2 protocol
// stacks. Stack 0 is always present; Stack 1 is optional and requires
// Multi_Protocol_Enable capability negotiation. The stack identity is encoded
// as a single bit (byte 0, bit[5]) in the FLIT header, so stack_id is strictly
// 0 or 1.
//
// Each stack carries one top-level protocol (PCIe, CXL, Streaming, or UCIe
// Management Transport). When CXL is negotiated, the Adapter's internal ARB/MUX
// handles sub-protocol muxing (CXL.io / CXL.cache / CXL.mem) within the stack —
// that is not a second stack.
//
// The caller (any SST component) uses a flat VN namespace:
//   external VN 0..K-1, where K = sum of all stacks' num_vns.
// The VN-to-stack mapping is built at construction from the num_vns_per_stack
// parameter (e.g., "2,1" → 3 total VNs across 2 stacks).
//
// Link initialization (init() phases):
//   Phase 0: both sides send a UCIeInitFlit (link-level) + one UCIeInitFlit
//            per stack, advertising physical params, VN counts, credits, and
//            per-stack bandwidth limits.
//   Phase 1: after receiving remote's phase-0 FLITs, each side sends a
//            UCIeAgreeFlit (link-level) + one UCIeAgreeFlit per effective
//            stack with the negotiated values.
//   Phase 2: after receiving remote's phase-1 FLITs, initialized_ is set to
//            true. Parent endpoints may perform their own initialization in
//            init() at phase >= 2 by checking isNetworkInitialized().
// ---------------------------------------------------------------------------
class UCIeMultiInterface : public SST::Interfaces::SimpleNetwork {
public:
    SST_ELI_REGISTER_SUBCOMPONENT(
        UCIeMultiInterface,
        "prydwen",
        "ucieMultiInterface",
        SST_ELI_ELEMENT_VERSION(1, 0, 0),
        "Multi-stack UCIe adapter-layer SimpleNetwork interface",
        SST::Interfaces::SimpleNetwork
    )

    SST_ELI_DOCUMENT_PARAMS(
        {"endpoint_id",       "Numeric ID for this UCIe die endpoint", "0"},
        {"link_latency",      "Die-to-die propagation + adapter processing latency", "2ns"},
        {"num_stacks",        "Number of protocol stacks on this link: 1 or 2 (UCIe spec §3.1 max)", "1"},
        {"num_vns_per_stack", "Comma-separated VN count per stack, e.g. \"2,1\" for two stacks", "1"},
        {"credits_per_vn",    "Comma-separated receive-buffer credits per VN per stack, e.g. \"32,16\"", "32"},
        {"flit_format",       "UCIe FLIT format 1-6 (see FlitFormat table in ucieFlit.h)", "5"},
        {"num_modules",         "Bonded UCIe modules on this link: 1, 2, or 4. "
                                "Both endpoints must match; BW scales linearly. See README §Timing model.", "1"},
        {"num_lanes",           "UCIe lane count per module: 8 (std), 16 (std), 32 (std 3.0+/adv), 64 (adv)", "16"},
        {"lane_speed_gts",      "UCIe lane speed in GT/s: 4|8|12|16 (UCIe 1.0), 24|32 (UCIe 2.0), 48|64 (UCIe 3.0)", "32"},
        {"multi_protocol_mode", "Stack multiplexing mode when num_stacks=2 (UCIe spec §3.1): "
                                "\"static\" (strict 50%% alternation, same protocol per stack) or "
                                "\"enhanced\" (per-stack BW negotiated via INIT/AGREE; see README "
                                "§Stack multiplexing modes).", "enhanced"},
        {"bw_limit_per_stack",  "Comma-separated per-stack BW limit bits (enhanced mode only). "
                                "0 = unrestricted; 1 = 50%%-limited (NOP insertion enforced). "
                                "Effective limit = local OR remote (conservative wins). "
                                "See README §Stack multiplexing modes.", "0"},
        {"verbose",             "Output verbosity level: 1=lifecycle, 2=per-message, 7=detailed debug", "5"},
    )

    SST_ELI_DOCUMENT_PORTS(
        {"ucie_link", "Physical UCIe die-to-die link — connect to remote UCIeMultiInterface", {}}
    )

    SST_ELI_DOCUMENT_STATISTICS(
        {"flits_sent",     "Data FLITs sent (wire FLITs, not messages)",       "count", 1},
        {"flits_received", "Data FLITs received",                               "count", 1},
        {"bytes_sent",     "Payload bytes sent (excludes FLIT overhead)",       "bytes", 1},
        {"bytes_received", "Payload bytes received",                            "bytes", 1},
        {"credit_stalls",  "Times a VN send stalled waiting for credits",       "count", 1},
        {"nop_flits_sent", "NOP FLITs inserted to satisfy per-stack BW limits "
                           "(any stack whose effective_bw_limit=1)",            "count", 1},
    )

    UCIeMultiInterface(SST::ComponentId_t id, SST::Params& params, int num_vns);
    ~UCIeMultiInterface() override = default;

    // SST::Interfaces::SimpleNetwork
    bool     send(Request* req, int vn) override;
    Request* recv(int vn) override;
    bool     requestToReceive(int vn) override;
    void     setNotifyOnReceive(HandlerBase* functor) override;
    void     setNotifyOnSend(HandlerBase* functor) override;
    bool     isNetworkInitialized() const override { return initialized_; }
    nid_t    getEndpointID() const override { return endpoint_id_; }
    const SST::UnitAlgebra& getLinkBW() const override { return link_bw_; }

    void     sendUntimedData(Request* req) override;
    Request* recvUntimedData() override;
    bool     spaceToSend(int vn, int num_bits) override;

    // SST lifecycle
    void init(unsigned int phase) override;
    void complete(unsigned int phase) override;
    void setup() override;
    void finish() override;

private:
    // Parse comma-separated integer list (e.g., "2,1,2") → vector
    static std::vector<int>      parseIntList(const std::string& s, int default_val);
    static std::vector<uint32_t> parseUint32List(const std::string& s, uint32_t default_val);

    // Build the flat-VN-to-(stack,inner_vn) mapping tables
    void buildVnMapping();

    // Top-level send scheduler. Dispatches at most one DATA (or NOP) FLIT per
    // call. Arbitration is per-stack effective_bw_limit: stacks with limit=true
    // enforce no-consecutive-FLIT / NOP-insertion; stacks with limit=false
    // participate in pure round-robin with no alternation constraint.
    void trySend();

    // Try to dequeue and send one DATA FLIT from stack sid (credit-gated,
    // serialization-staggered). Returns true if a FLIT was dispatched.
    bool tryFlitFromStack(uint32_t sid);

    // True if stack sid has at least one message in any send queue,
    // regardless of credit availability.
    bool hasWork(uint32_t sid) const;

    // Insert a NOP FLIT on behalf of stack sid to fill the wire slot and
    // satisfy the BW-limit alternation requirement. Advances next_send_time_ns_
    // and last_sent_stack_ without consuming any credit or forwarding data.
    void sendNop(uint32_t sid);

    // Return accumulated receive credits for (stack sid, inner VN ivn) to remote
    void returnCredits(uint32_t sid, uint32_t ivn);

    // Incoming FLIT handler (timed simulation events)
    void handleIncoming(SST::Event* ev);

    // Reverse mapping: (stack_id, inner_vn) → external VN index
    int toExtVn(uint32_t sid, uint32_t ivn) const;

    // Check whether all effective stacks have completed the AGREE handshake
    // and set initialized_ = true if so.
    void checkInitComplete();

    SST::Output         out_;
    SST::Link*          link_;
    SST::UnitAlgebra    link_bw_;
    SST::TimeConverter  tc_ns_;

    nid_t    endpoint_id_;
    nid_t    remote_id_;
    uint32_t num_stacks_;     // locally configured number of stacks
    uint32_t num_vns_;        // total external VNs (= sum of all stacks' num_vns)

    // Physical-layer parameters stored for link-level INIT advertisement
    int      flit_format_;
    uint32_t flit_total_bytes_;
    uint32_t flit_payload_bytes_;
    uint32_t num_modules_;
    uint32_t num_lanes_;
    uint32_t lane_speed_gts_;

    // Shared serialization pipeline: one wire, all stacks compete for it
    SST::SimTime_t ser_delay_ns_;
    SST::SimTime_t credit_ser_delay_ns_;
    SST::SimTime_t next_send_time_ns_;
    SST::SimTime_t next_credit_send_time_ns_;

    // Flat VN mapping tables (indexed by external VN)
    std::vector<uint32_t> ext_vn_to_stack_;     // ext_vn → stack_id
    std::vector<uint32_t> ext_vn_to_inner_vn_;  // ext_vn → inner VN within that stack
    // Reverse mapping: [stack_id][inner_vn] → external VN
    std::vector<std::vector<int>> inner_to_ext_vn_;

    // Per-stack state
    std::vector<StackState> stacks_;

    // Arbitration state
    // round_robin_idx_: next stack to try first in round-robin; advanced after
    //   each successful DATA FLIT send so no stack is unfairly starved.
    // last_sent_stack_: which stack occupied the most recent wire slot (-1 if
    //   none yet). Used to enforce the no-consecutive-FLITs rule for any stack
    //   whose effective_bw_limit is true.
    uint32_t round_robin_idx_;
    int      last_sent_stack_;  // -1 sentinel: no FLIT sent yet

    // Link initialization state
    // remote_num_stacks_:    num_stacks advertised by remote in link-level INIT
    // effective_num_stacks_: min(num_stacks_, remote_num_stacks_) after negotiation
    // link_init_received_:   true after remote's link-level UCIeInitFlit processed
    // link_agreed_:          true after remote's link-level UCIeAgreeFlit processed
    uint32_t remote_num_stacks_;
    uint32_t effective_num_stacks_;
    bool     link_init_received_;
    bool     link_agreed_;

    // Untimed receive queue (init/complete phase)
    std::deque<Request*> untimed_recv_queue_;

    // initialized_ is set to true inside the init() recv loop as soon as
    // link_agreed_ is true and all effective stacks have agree_received.
    // This allows parent endpoints to check isNetworkInitialized() in their
    // own init() at phase >= 2.
    bool initialized_;

    HandlerBase* notify_receive_;
    HandlerBase* notify_send_;

    SST::Statistics::Statistic<uint64_t>* stat_flits_sent_;
    SST::Statistics::Statistic<uint64_t>* stat_flits_received_;
    SST::Statistics::Statistic<uint64_t>* stat_bytes_sent_;
    SST::Statistics::Statistic<uint64_t>* stat_bytes_received_;
    SST::Statistics::Statistic<uint64_t>* stat_credit_stalls_;
    SST::Statistics::Statistic<uint64_t>* stat_nop_flits_sent_;
};

} // namespace UCIe
