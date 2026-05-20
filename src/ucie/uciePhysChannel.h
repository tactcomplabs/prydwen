#pragma once
#include "sst_tclconfig.h"
#include "PhysChannelAPI.h"
#include <deque>
#include <vector>
#include <string>
#include "ucieFlit.h"

namespace SST::UCIe {

// ---------------------------------------------------------------------------
// Per-stack internal state for UCIePhysChannel.
// Identical shape to StackState (ucieMultiInterface.h) except queues hold
// raw SST::Event* rather than SimpleNetwork::Request*.
// ---------------------------------------------------------------------------
struct StackStatePC {
    int      stack_id;
    uint32_t num_vns;
    uint32_t num_credits;  // receive-buffer credits per VN, advertised to remote

    // Per-VN send/receive queues and credit counters
    std::vector<std::deque<SST::Event*>> send_queues;
    std::vector<std::deque<SST::Event*>> recv_queues;
    std::vector<uint32_t> credits_available;  // send credits granted by remote
    std::vector<uint32_t> credits_to_return;  // received FLITs pending ACK

    uint32_t last_vn_sent;  // last inner VN that sent (round-robin within stack)

    // Bandwidth-limit negotiation (UCIe spec §3.1, Enhanced_Multi_Protocol_Enable).
    bool local_bw_limit;
    bool remote_bw_limit;
    bool effective_bw_limit;

    // Handshake state
    bool remote_init_received;
    bool agree_received;
    bool enabled;

    // Effective VN count after negotiation: min(local num_vns, remote num_vns).
    uint32_t effective_num_vns;

    StackStatePC(int sid, uint32_t nvns, uint32_t creds, bool bw_lim, bool ena = true)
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
// UCIePhysChannel — multi-stack UCIe adapter-layer PhysChannel SubComponent.
//
// Implements SST::Mordred::PhysChannelAPI, making it a drop-in physical-channel
// replacement for mordred.genericPhysChannel. It applies the full UCIe wire
// protocol — FLIT serialization, credit-based flow control, and the Init/Agree
// handshake — to raw SST::Event* objects rather than SimpleNetwork::Request*.
//
// Upper-layer consumers (mordred.mordredNicPC, mordred.rtrPortControlPC) use
// the PhysChannelAPI send()/recv() interface. Internally the component wraps
// each event in a UCIePhysDataFlit for wire transport, with credits and NOP
// FLITs following the same rules as UCIeMultiInterface.
//
// Credit model:
//   Each send() call occupies exactly ONE UCIe FLIT slot (one credit).
//   Callers must ensure each SST::Event fits within flit_payload_bytes of the
//   configured FLIT format.  spaceToSend(vn, num_bits) returns true when at
//   least one credit is available regardless of num_bits; it prints a warning
//   at verbosity ≥ 2 if num_bits would exceed the FLIT payload.
//
// Port naming:
//   By default the component uses port "ucie_link" for standalone tests where
//   two UCIePhysChannel instances are connected directly.  When loaded as a
//   subcomponent with SHARE_PORTS (e.g. inside mordred.mordredNicPC) set the
//   parameter port_name to the parent's declared port name (typically "port").
//
// Initialization:
//   Identical 3-phase Init/Agree handshake as UCIeMultiInterface; the parent
//   may check isNetworkInitialized() in its own init() at phase ≥ 2.
// ---------------------------------------------------------------------------
class UCIePhysChannel : public SST::Mordred::PhysChannelAPI {
public:
    SST_ELI_REGISTER_SUBCOMPONENT(
        UCIePhysChannel,
        "prydwen",
        "uciePhysChannel",
        SST_ELI_ELEMENT_VERSION(1, 0, 0),
        "Multi-stack UCIe adapter-layer PhysChannel interface",
        SST::Mordred::PhysChannelAPI
    )

    SST_ELI_DOCUMENT_PARAMS(
        {"endpoint_id",       "Numeric ID for this UCIe die endpoint", "0"},
        {"link_latency",      "Die-to-die propagation + adapter processing latency", "2ns"},
        {"port_name",         "Name of the SST::Link port to configure. "
                              "Default (\"ucie_link\") is for standalone use. "
                              "Set to \"port\" when loaded inside mordred.mordredNicPC "
                              "or mordred.rtrPortControlPC with SHARE_PORTS.", "ucie_link"},
        {"num_stacks",        "Number of protocol stacks on this link: 1 or 2 (UCIe spec §3.1 max)", "1"},
        {"num_vns_per_stack", "Comma-separated VN count per stack, e.g. \"2,1\" for two stacks", "1"},
        {"credits_per_vn",    "Comma-separated receive-buffer credits per VN per stack, e.g. \"32,16\"", "32"},
        {"flit_format",       "UCIe FLIT format 1-6 (see FlitFormat table in ucieFlit.h)", "5"},
        {"num_modules",         "Bonded UCIe modules on this link: 1, 2, or 4. "
                                "Both endpoints must match; BW scales linearly.", "1"},
        {"num_lanes",           "UCIe lane count per module: 8 (std), 16 (std), 32 (std 3.0+/adv), 64 (adv)", "16"},
        {"lane_speed_gts",      "UCIe lane speed in GT/s: 4|8|12|16 (UCIe 1.0), 24|32 (UCIe 2.0), 48|64 (UCIe 3.0)", "32"},
        {"multi_protocol_mode", "Stack multiplexing mode when num_stacks=2 (UCIe spec §3.1): "
                                "\"static\" (strict 50%% alternation) or "
                                "\"enhanced\" (per-stack BW negotiated via INIT/AGREE).", "enhanced"},
        {"bw_limit_per_stack",  "Comma-separated per-stack BW limit bits (enhanced mode only). "
                                "0 = unrestricted; 1 = 50%%-limited (NOP insertion enforced). "
                                "Effective limit = local OR remote (conservative wins).", "0"},
        {"verbose",             "Output verbosity level: 1=lifecycle, 2=per-message, 7=detailed debug", "5"},
    )

    SST_ELI_DOCUMENT_PORTS(
        {"ucie_link", "Physical UCIe die-to-die link — used in standalone mode. "
                      "Set port_name=\"port\" when loaded inside mordredNicPC/rtrPortControlPC.", {}}
    )

    SST_ELI_DOCUMENT_STATISTICS(
        {"flits_sent",     "Data FLITs sent (wire FLITs, not messages)",       "count", 1},
        {"flits_received", "Data FLITs received",                               "count", 1},
        {"bytes_sent",     "FLIT payload slots used for sent data",             "bytes", 1},
        {"bytes_received", "FLIT payload slots used for received data",         "bytes", 1},
        {"credit_stalls",  "Times a VN send stalled waiting for credits",       "count", 1},
        {"nop_flits_sent", "NOP FLITs inserted to satisfy per-stack BW limits", "count", 1},
    )

    UCIePhysChannel(SST::ComponentId_t id, SST::Params& params, int num_vns);
    ~UCIePhysChannel() override = default;

    // SST::Mordred::PhysChannelAPI
    bool        send(SST::Event* payload, int vn) override;
    SST::Event* recv(int vn) override;
    void        sendUntimedData(SST::Event* payload) override;
    SST::Event* recvUntimedData() override;
    bool        spaceToSend(int vn, int num_bits) override;
    bool        requestToReceive(int vn) override;
    void        setNotifyOnReceive(HandlerBase* handler) override;
    void        setNotifyOnSend(HandlerBase* handler) override;
    bool        isNetworkInitialized() const override { return initialized_; }
    const SST::UnitAlgebra& getLinkBW() const override { return link_bw_; }

    // SST lifecycle
    void init(unsigned int phase) override;
    void complete(unsigned int phase) override;
    void setup() override;
    void finish() override;

private:
    // Parse comma-separated value strings
    static std::vector<int>      parseIntList(const std::string& s, int default_val);
    static std::vector<uint32_t> parseUint32List(const std::string& s, uint32_t default_val);

    // Build flat-VN-to-(stack, inner_vn) mapping tables
    void buildVnMapping();

    // Top-level send dispatcher: at most one DATA (or NOP) FLIT per call
    void trySend();

    // Try to send one DATA FLIT from stack sid; returns true if dispatched
    bool tryFlitFromStack(uint32_t sid);

    // True if stack sid has at least one event queued
    bool hasWork(uint32_t sid) const;

    // Insert a NOP FLIT for BW-limit alternation
    void sendNop(uint32_t sid);

    // Return accumulated receive credits for (stack, inner VN)
    void returnCredits(uint32_t sid, uint32_t ivn);

    // Incoming FLIT handler (timed simulation events)
    void handleIncoming(SST::Event* ev);

    // Reverse mapping: (stack_id, inner_vn) → external VN index
    int toExtVn(uint32_t sid, uint32_t ivn) const;

    // Set initialized_ once all AGREE FLITs have been received
    void checkInitComplete();

    SST::Output         out_;
    SST::Link*          link_;
    SST::UnitAlgebra    link_bw_;
    SST::TimeConverter  tc_ns_;

    int64_t  endpoint_id_;
    int64_t  remote_id_;
    uint32_t num_stacks_;
    uint32_t num_vns_;

    // Physical-layer parameters
    int      flit_format_;
    uint32_t flit_total_bytes_;
    uint32_t flit_payload_bytes_;
    uint32_t num_modules_;
    uint32_t num_lanes_;
    uint32_t lane_speed_gts_;

    // Shared serialization pipeline
    SST::SimTime_t ser_delay_ns_;
    SST::SimTime_t credit_ser_delay_ns_;
    SST::SimTime_t next_send_time_ns_;
    SST::SimTime_t next_credit_send_time_ns_;

    // Flat VN mapping (indexed by external VN)
    std::vector<uint32_t> ext_vn_to_stack_;
    std::vector<uint32_t> ext_vn_to_inner_vn_;
    std::vector<std::vector<int>> inner_to_ext_vn_;

    // Per-stack state
    std::vector<StackStatePC> stacks_;

    // Arbitration state
    uint32_t round_robin_idx_;
    int      last_sent_stack_;

    // Link initialization state
    uint32_t remote_num_stacks_;
    uint32_t effective_num_stacks_;
    bool     link_init_received_;
    bool     link_agreed_;

    // Untimed receive queue (init/complete phase)
    std::deque<SST::Event*> untimed_recv_queue_;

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

} // namespace SST::UCIe
