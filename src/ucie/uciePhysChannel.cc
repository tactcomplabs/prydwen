#include "uciePhysChannel.h"
#include <cinttypes>
#include <cmath>
#include <sstream>

using namespace SST::UCIe;

// ---------------------------------------------------------------------------
// Helpers — parse comma-separated value strings
// (Identical to UCIeMultiInterface helpers)
// ---------------------------------------------------------------------------

std::vector<int> UCIePhysChannel::parseIntList(const std::string& s, int default_val) {
    std::vector<int> result;
    std::istringstream ss(s);
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        auto first = tok.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        tok = tok.substr(first, tok.find_last_not_of(" \t") - first + 1);
        try { result.push_back(std::stoi(tok)); }
        catch (...) { result.push_back(default_val); }
    }
    if (result.empty()) result.push_back(default_val);
    return result;
}

std::vector<uint32_t> UCIePhysChannel::parseUint32List(const std::string& s, uint32_t default_val) {
    auto iv = parseIntList(s, static_cast<int>(default_val));
    std::vector<uint32_t> rv;
    rv.reserve(iv.size());
    for (int v : iv) rv.push_back(static_cast<uint32_t>(v < 0 ? 0 : v));
    return rv;
}

// ---------------------------------------------------------------------------
// VN mapping: build flat external-VN ↔ (stack, inner_vn) tables
// ---------------------------------------------------------------------------

void UCIePhysChannel::buildVnMapping() {
    ext_vn_to_stack_.resize(num_vns_);
    ext_vn_to_inner_vn_.resize(num_vns_);
    inner_to_ext_vn_.resize(num_stacks_);

    uint32_t ext = 0;
    for (uint32_t sid = 0; sid < num_stacks_; sid++) {
        inner_to_ext_vn_[sid].resize(stacks_[sid].num_vns);
        for (uint32_t ivn = 0; ivn < stacks_[sid].num_vns; ivn++, ext++) {
            ext_vn_to_stack_[ext]    = sid;
            ext_vn_to_inner_vn_[ext] = ivn;
            inner_to_ext_vn_[sid][ivn] = static_cast<int>(ext);
        }
    }
}

int UCIePhysChannel::toExtVn(uint32_t sid, uint32_t ivn) const {
    return inner_to_ext_vn_[sid][ivn];
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

UCIePhysChannel::UCIePhysChannel(ComponentId_t id, Params& params, int num_vns)
    : SST::Mordred::PhysChannelAPI(id, params, num_vns)
    , out_(getName() + ": ", 5, 0, Output::STDOUT)
    , remote_id_(-1)
    , num_vns_(static_cast<uint32_t>(num_vns))
    , num_lanes_(0)
    , lane_speed_gts_(0)
    , next_send_time_ns_(0)
    , next_credit_send_time_ns_(0)
    , round_robin_idx_(0)
    , last_sent_stack_(-1)
    , remote_num_stacks_(0)
    , effective_num_stacks_(0)
    , link_init_received_(false)
    , link_agreed_(false)
    , initialized_(false)
    , notify_receive_(nullptr)
    , notify_send_(nullptr)
{
    uint32_t verbose = params.find<uint32_t>("verbose", 5);
    out_ = SST::Output(getName() + ": ", verbose, 0, Output::STDOUT);

    endpoint_id_ = params.find<int64_t>("endpoint_id", 0);
    num_stacks_  = params.find<uint32_t>("num_stacks", 1);

    if (num_stacks_ < 1 || num_stacks_ > 2) {
        out_.fatal(CALL_INFO, -1,
            "num_stacks=%" PRIu32 " is invalid. UCIe supports 1 or 2 stacks per physical link "
            "(UCIe spec §3.1: Multi_Protocol_Enable enables exactly two stacks).\n",
            num_stacks_);
    }

    effective_num_stacks_ = num_stacks_;

    // Multi-protocol stack multiplexing mode
    auto mpm = params.find<std::string>("multi_protocol_mode", "enhanced");
    bool is_static_mode = false;
    if (mpm == "static") {
        if (num_stacks_ != 2) {
            out_.fatal(CALL_INFO, -1,
                "multi_protocol_mode=\"static\" requires num_stacks=2 "
                "(Multi_Protocol_Enable is only defined for two stacks, UCIe spec §3.1)\n");
        }
        is_static_mode = true;
    } else if (mpm == "enhanced" || mpm == "Enhanced") {
        is_static_mode = false;
    } else {
        out_.fatal(CALL_INFO, -1,
            "multi_protocol_mode=\"%s\" is not valid. "
            "Use \"static\" (Multi_Protocol_Enable) or \"enhanced\" (Enhanced_Multi_Protocol_Enable)\n",
            mpm.c_str());
    }

    // Parse per-stack VN counts, credits, and bandwidth limits
    auto vns_str      = params.find<std::string>("num_vns_per_stack",  "1");
    auto credits_str  = params.find<std::string>("credits_per_vn",     "32");
    auto bw_limit_str = params.find<std::string>("bw_limit_per_stack", "0");

    auto vns_list      = parseUint32List(vns_str,     1);
    auto credits_list  = parseUint32List(credits_str, 32);
    auto bw_limit_list = parseIntList(bw_limit_str,   0);

    vns_list.resize(num_stacks_,      vns_list.empty()      ? 1u  : vns_list.back());
    credits_list.resize(num_stacks_,  credits_list.empty()  ? 32u : credits_list.back());
    bw_limit_list.resize(num_stacks_, bw_limit_list.empty() ? 0   : bw_limit_list.back());

    // Verify total VN count matches what the parent passed at construction
    uint32_t total_vns = 0;
    for (uint32_t v : vns_list) total_vns += v;
    if (total_vns != num_vns_) {
        out_.fatal(CALL_INFO, -1,
            "UCIePhysChannel: num_vns_per_stack sums to %" PRIu32
            " but parent requested %" PRIu32 " VNs. "
            "Set num_vns_per_stack to a comma-separated list that sums to the "
            "num_vns passed when loading this SubComponent.\n",
            total_vns, num_vns_);
    }

    stacks_.reserve(num_stacks_);
    for (uint32_t sid = 0; sid < num_stacks_; sid++) {
        bool bw_lim = is_static_mode ? true : (bw_limit_list[sid] != 0);
        stacks_.emplace_back(static_cast<int>(sid), vns_list[sid],
                             credits_list[sid], bw_lim, /*enabled=*/true);
    }
    buildVnMapping();

    // Physical-layer parameters
    num_modules_ = params.find<uint32_t>("num_modules", 1);
    static constexpr uint32_t VALID_MODULE_COUNTS[] = {1, 2, 4};
    bool modules_ok = false;
    for (auto v : VALID_MODULE_COUNTS) modules_ok |= (num_modules_ == v);
    if (!modules_ok) {
        out_.fatal(CALL_INFO, -1,
            "num_modules=%" PRIu32 " is not valid. UCIe spec allows 1, 2, or 4 bonded modules.\n",
            num_modules_);
    }

    num_lanes_      = params.find<uint32_t>("num_lanes",      16);
    lane_speed_gts_ = params.find<uint32_t>("lane_speed_gts", 32);

    static constexpr uint32_t VALID_LANE_COUNTS[] = {8, 16, 32, 64};
    bool lanes_ok = false;
    for (auto v : VALID_LANE_COUNTS) lanes_ok |= (num_lanes_ == v);
    if (!lanes_ok) {
        out_.fatal(CALL_INFO, -1,
            "num_lanes=%" PRIu32 " is not valid. Valid: 8, 16, 32, 64\n", num_lanes_);
    }

    static constexpr uint32_t VALID_LANE_SPEEDS[] = {4, 8, 12, 16, 24, 32, 48, 64};
    bool speed_ok = false;
    for (auto v : VALID_LANE_SPEEDS) speed_ok |= (lane_speed_gts_ == v);
    if (!speed_ok) {
        out_.fatal(CALL_INFO, -1,
            "lane_speed_gts=%" PRIu32 " GT/s is not valid. "
            "Valid (GT/s): 4,8,12,16 (UCIe 1.0)  24,32 (UCIe 2.0)  48,64 (UCIe 3.0)\n",
            lane_speed_gts_);
    }

    flit_format_ = params.find<int>("flit_format", FLIT_FORMAT_DEFAULT);
    if (flit_format_ < FLIT_FORMAT_MIN || flit_format_ > FLIT_FORMAT_MAX) {
        out_.fatal(CALL_INFO, -1,
            "flit_format=%" PRId32 " out of range [%" PRId32 ",%" PRId32 "]\n",
            flit_format_, FLIT_FORMAT_MIN, FLIT_FORMAT_MAX);
    }
    flit_total_bytes_   = FLIT_FORMATS[flit_format_].total_bytes;
    flit_payload_bytes_ = FLIT_FORMATS[flit_format_].payload_bytes;

    // Same UCIe spec cross-parameter checks as UCIeMultiInterface
    if (flit_format_ == 2 && lane_speed_gts_ > 32) {
        out_.fatal(CALL_INFO, -1,
            "flit_format=2 (68B) is incompatible with lane_speed_gts=%" PRIu32 " GT/s. "
            "UCIe spec Table 3-7: 68B flit format is Not Supported at speeds > 32 GT/s.\n",
            lane_speed_gts_);
    }
    if (flit_format_ == 1 && num_stacks_ > 1) {
        out_.fatal(CALL_INFO, -1,
            "flit_format=1 (Raw) is incompatible with num_stacks=%" PRIu32 ". "
            "UCIe spec §3.1: Raw Format and Multi_Protocol_Enable are mutually exclusive.\n",
            num_stacks_);
    }

    // Link bandwidth
    double bw_gbps = num_modules_ * num_lanes_ * lane_speed_gts_;
    link_bw_ = UnitAlgebra(std::to_string(static_cast<uint64_t>(bw_gbps)) + "GB/s");

    ser_delay_ns_        = static_cast<SimTime_t>(std::ceil(flit_total_bytes_ * 8.0 / bw_gbps));
    credit_ser_delay_ns_ = static_cast<SimTime_t>(std::ceil(8.0 * 8.0 / bw_gbps));

    tc_ns_ = getTimeConverter("1ns");

    auto latency  = params.find<std::string>("link_latency", "2ns");
    auto port_name = params.find<std::string>("port_name", "ucie_link");
    link_ = configureLink(port_name, latency,
                new Event::Handler2<UCIePhysChannel, &UCIePhysChannel::handleIncoming>(this));
    if (!link_)
        out_.fatal(CALL_INFO, -1,
            "UCIePhysChannel requires a connected '%s' port "
            "(use port_name param to override the default 'ucie_link').\n",
            port_name.c_str());

    stat_flits_sent_     = registerStatistic<uint64_t>("flits_sent");
    stat_flits_received_ = registerStatistic<uint64_t>("flits_received");
    stat_bytes_sent_     = registerStatistic<uint64_t>("bytes_sent");
    stat_bytes_received_ = registerStatistic<uint64_t>("bytes_received");
    stat_credit_stalls_  = registerStatistic<uint64_t>("credit_stalls");
    stat_nop_flits_sent_ = registerStatistic<uint64_t>("nop_flits_sent");

    out_.verbose(CALL_INFO, 1, 0,
        "UCIePhysChannel: id=%" PRId64 " stacks=%" PRIu32 " mode=%s "
        "total_vns=%" PRIu32 " format=%" PRId32 "(%s) "
        "modules=%" PRIu32 " lanes=%" PRIu32 " speed=%" PRIu32 "GT/s "
        "bw=%s ser=%" PRIu64 "ns port=%s\n",
        endpoint_id_, num_stacks_,
        is_static_mode ? "static(Multi_Protocol_Enable)"
                       : "enhanced(Enhanced_Multi_Protocol_Enable)",
        num_vns_,
        flit_format_, FLIT_FORMATS[flit_format_].name,
        num_modules_, num_lanes_, lane_speed_gts_,
        link_bw_.toStringBestSI().c_str(),
        static_cast<uint64_t>(ser_delay_ns_),
        port_name.c_str());
    for (uint32_t sid = 0; sid < num_stacks_; sid++) {
        out_.verbose(CALL_INFO, 1, 0,
            "  stack[%" PRIu32 "]: num_vns=%" PRIu32
            " credits/vn=%" PRIu32 " local_bw_limit=%" PRId32 "\n",
            sid, stacks_[sid].num_vns, stacks_[sid].num_credits,
            stacks_[sid].local_bw_limit ? 1 : 0);
    }
}

// ---------------------------------------------------------------------------
// SST lifecycle
// ---------------------------------------------------------------------------

void UCIePhysChannel::init(unsigned int phase) {
    out_.verbose(CALL_INFO, 7, 0,
        "init phase=%u initialized=%s link_init_rx=%s link_agreed=%s "
        "untimed_queue=%zu\n",
        phase, initialized_ ? "yes" : "no",
        link_init_received_ ? "yes" : "no",
        link_agreed_ ? "yes" : "no",
        untimed_recv_queue_.size());

    // Drain FLITs sent by the remote in the previous phase.
    SST::Event* ev;
    while ((ev = link_->recvUntimedData()) != nullptr) {
        auto* base = dynamic_cast<UCIeFlitBase*>(ev);
        if (!base) { delete ev; continue; }

        switch (base->type) {

        case UCIeFlitBase::Type::INIT: {
            auto* f = static_cast<UCIeInitFlit*>(base);
            remote_id_ = f->src;

            if (f->is_global) {
                if (link_init_received_) break;

                remote_num_stacks_    = f->num_stacks;
                effective_num_stacks_ = std::min(num_stacks_, remote_num_stacks_);

                if (f->flit_format != flit_format_) {
                    out_.fatal(CALL_INFO, -1,
                        "UCIe link config mismatch: local flit_format=%" PRId32
                        " remote flit_format=%" PRId32 ". "
                        "Both endpoints must use the same FLIT format.\n",
                        flit_format_, f->flit_format);
                }
                if (f->num_lanes != num_lanes_) {
                    out_.fatal(CALL_INFO, -1,
                        "UCIe link config mismatch: local num_lanes=%" PRIu32
                        " remote num_lanes=%" PRIu32 ".\n",
                        num_lanes_, f->num_lanes);
                }
                if (f->lane_speed_gts != lane_speed_gts_) {
                    out_.fatal(CALL_INFO, -1,
                        "UCIe link config mismatch: local lane_speed=%" PRIu32
                        " remote lane_speed=%" PRIu32 " GT/s.\n",
                        lane_speed_gts_, f->lane_speed_gts);
                }
                if (f->num_modules != num_modules_) {
                    out_.fatal(CALL_INFO, -1,
                        "UCIe link config mismatch: local num_modules=%" PRIu32
                        " remote num_modules=%" PRIu32 ".\n",
                        num_modules_, f->num_modules);
                }

                for (uint32_t sid = effective_num_stacks_; sid < num_stacks_; sid++) {
                    stacks_[sid].enabled = false;
                    out_.verbose(CALL_INFO, 1, 0,
                        "UCIePhysChannel: stack %" PRIu32 " disabled "
                        "(local=%" PRIu32 " remote=%" PRIu32 " effective=%" PRIu32 ")\n",
                        sid, num_stacks_, remote_num_stacks_, effective_num_stacks_);
                }

                link_init_received_ = true;
                out_.verbose(CALL_INFO, 1, 0,
                    "UCIe link-level INIT received: remote_id=%" PRId64
                    " remote_stacks=%" PRIu32 " effective_stacks=%" PRIu32 "\n",
                    remote_id_, remote_num_stacks_, effective_num_stacks_);

            } else {
                uint32_t sid = f->stack_id;
                if (sid >= num_stacks_) {
                    out_.fatal(CALL_INFO, 1,
                        "per-stack INIT for unknown stack %" PRIu32
                        " (have %" PRIu32 ")\n", sid, num_stacks_);
                }
                if (link_init_received_ && sid >= effective_num_stacks_) break;

                if (!stacks_[sid].remote_init_received) {
                    uint32_t eff_nvns = std::min(stacks_[sid].num_vns, f->num_vns);
                    stacks_[sid].effective_num_vns = eff_nvns;
                    for (uint32_t ivn = 0; ivn < eff_nvns; ivn++)
                        stacks_[sid].credits_available[ivn] = f->credits_per_vn;

                    stacks_[sid].remote_bw_limit   = (f->bw_limit != 0);
                    stacks_[sid].effective_bw_limit =
                        stacks_[sid].local_bw_limit || stacks_[sid].remote_bw_limit;

                    stacks_[sid].remote_init_received = true;
                    out_.verbose(CALL_INFO, 1, 0,
                        "UCIe stack INIT received: stack=%" PRIu32
                        " remote_vns=%" PRIu32 " credits/vn=%" PRIu32
                        " effective_bw_limit=%" PRId32 "\n",
                        sid, f->num_vns, f->credits_per_vn,
                        stacks_[sid].effective_bw_limit ? 1 : 0);
                }
            }
            break;
        }

        case UCIeFlitBase::Type::AGREE: {
            auto* f = static_cast<UCIeAgreeFlit*>(base);

            if (f->is_global) {
                if (link_agreed_) break;

                uint32_t remote_eff = f->effective_num_stacks;
                if (remote_eff != effective_num_stacks_) {
                    out_.fatal(CALL_INFO, 1,
                        "link-level num_stacks agreement mismatch: "
                        "local_effective=%" PRIu32 " remote_agreed=%" PRIu32 "\n",
                        effective_num_stacks_, remote_eff);
                    effective_num_stacks_ = std::min(effective_num_stacks_, remote_eff);
                }
                link_agreed_ = true;
                out_.verbose(CALL_INFO, 1, 0,
                    "UCIe link-level AGREE received: effective_num_stacks=%" PRIu32 "\n",
                    effective_num_stacks_);
                checkInitComplete();

            } else {
                uint32_t sid = f->stack_id;
                if (sid >= num_stacks_) {
                    out_.fatal(CALL_INFO, 1,
                        "per-stack AGREE for unknown stack %" PRIu32 "\n", sid);
                }
                if (sid >= effective_num_stacks_) break;

                if (!stacks_[sid].agree_received) {
                    bool remote_bwl = (f->effective_bw_limit != 0);
                    if (remote_bwl != stacks_[sid].effective_bw_limit) {
                        out_.fatal(CALL_INFO, 1,
                            "stack %" PRIu32 " bw_limit agreement mismatch: "
                            "local_effective=%" PRId32 " remote_agreed=%" PRId32 "\n",
                            sid,
                            stacks_[sid].effective_bw_limit ? 1 : 0,
                            remote_bwl ? 1 : 0);
                    }
                    stacks_[sid].agree_received = true;
                    out_.verbose(CALL_INFO, 1, 0,
                        "UCIe stack AGREE received: stack=%" PRIu32
                        " effective_bw_limit=%" PRId32
                        " effective_num_vns=%" PRIu32 "\n",
                        sid, stacks_[sid].effective_bw_limit ? 1 : 0,
                        f->effective_num_vns);
                    checkInitComplete();
                }
            }
            break;
        }

        case UCIeFlitBase::Type::DATA: {
            // Untimed DATA FLIT — PhysChannel path uses UCIePhysDataFlit
            auto* f = dynamic_cast<UCIePhysDataFlit*>(base);
            if (f && f->payload) {
                out_.verbose(CALL_INFO, 7, 0,
                    "init: untimed PhysData FLIT received from %" PRId64
                    "; untimed_queue now %zu\n",
                    f->src, untimed_recv_queue_.size() + 1);
                untimed_recv_queue_.push_back(f->payload);
                f->payload = nullptr;
            }
            break;
        }

        default:
            break;
        }

        delete ev;
    }

    if (phase == 0) {
        out_.verbose(CALL_INFO, 7, 0,
            "init phase 0: sending link-level INIT "
            "(stacks=%" PRIu32 " format=%d lanes=%" PRIu32
            " speed=%" PRIu32 " modules=%" PRIu32 ")\n",
            num_stacks_, flit_format_, num_lanes_, lane_speed_gts_, num_modules_);
        auto* link_flit = new UCIeInitFlit(endpoint_id_, -1,
                                            num_stacks_, flit_format_,
                                            num_lanes_, lane_speed_gts_, num_modules_);
        link_->sendUntimedData(link_flit);

        for (uint32_t sid = 0; sid < num_stacks_; sid++) {
            out_.verbose(CALL_INFO, 7, 0,
                "init phase 0: sending stack %" PRIu32 " INIT "
                "(vns=%" PRIu32 " credits=%" PRIu32 " bw_limit=%d)\n",
                sid, stacks_[sid].num_vns, stacks_[sid].num_credits,
                stacks_[sid].local_bw_limit ? 1 : 0);
            auto* stack_flit = new UCIeInitFlit(endpoint_id_, -1,
                                                 static_cast<uint8_t>(sid),
                                                 stacks_[sid].num_vns,
                                                 stacks_[sid].num_credits,
                                                 stacks_[sid].local_bw_limit ? 1u : 0u);
            link_->sendUntimedData(stack_flit);
        }
    }

    if (phase == 1) {
        out_.verbose(CALL_INFO, 7, 0,
            "init phase 1: link_init_received=%s; %s AGREE FLITs\n",
            link_init_received_ ? "yes" : "no",
            link_init_received_ ? "sending" : "skipping");
        if (link_init_received_) {
            auto* link_agree = new UCIeAgreeFlit(endpoint_id_, -1, effective_num_stacks_);
            link_->sendUntimedData(link_agree);

            for (uint32_t sid = 0; sid < effective_num_stacks_; sid++) {
                auto* stack_agree = new UCIeAgreeFlit(endpoint_id_, -1,
                                                       static_cast<uint8_t>(sid),
                                                       stacks_[sid].effective_bw_limit ? 1u : 0u,
                                                       stacks_[sid].effective_num_vns,
                                                       stacks_[sid].num_credits);
                link_->sendUntimedData(stack_agree);
            }
        }
    }
    out_.flush();
}

// ---------------------------------------------------------------------------
// checkInitComplete — set initialized_ when all AGREE FLITs received
// ---------------------------------------------------------------------------

void UCIePhysChannel::checkInitComplete() {
    if (!link_agreed_) return;
    for (uint32_t sid = 0; sid < effective_num_stacks_; sid++) {
        if (!stacks_[sid].agree_received) return;
    }
    if (!initialized_) {
        initialized_ = true;
        out_.verbose(CALL_INFO, 1, 0,
            "UCIePhysChannel: link fully initialized: effective_stacks=%" PRIu32 "\n",
            effective_num_stacks_);
        out_.flush();
    }
}

void UCIePhysChannel::complete(unsigned int phase) {
    out_.verbose(CALL_INFO, 7, 0,
        "complete phase=%u untimed_queue=%zu\n", phase, untimed_recv_queue_.size());
    SST::Event* ev;
    while ((ev = link_->recvUntimedData()) != nullptr) {
        auto* base = dynamic_cast<UCIeFlitBase*>(ev);
        if (base && base->type == UCIeFlitBase::Type::DATA) {
            auto* f = dynamic_cast<UCIePhysDataFlit*>(base);
            if (f && f->payload) {
                out_.verbose(CALL_INFO, 7, 0,
                    "complete: untimed PhysData FLIT from %" PRId64 "\n", f->src);
                untimed_recv_queue_.push_back(f->payload);
                f->payload = nullptr;
            }
        }
        delete ev;
    }
    out_.flush();
}

void UCIePhysChannel::setup() {
    out_.verbose(CALL_INFO, 7, 0,
        "setup(): initialized=%s untimed_queue=%zu\n",
        initialized_ ? "yes" : "no", untimed_recv_queue_.size());
    out_.flush();
    if (!initialized_) {
        out_.fatal(CALL_INFO, -1,
            "UCIePhysChannel setup(): link initialization did not complete — "
            "AGREE FLITs were not received before setup(). "
            "Ensure both endpoints have connected port and completed init() phases 0 and 1.\n");
    }
    out_.verbose(CALL_INFO, 7, 0, "setup() complete\n");
    out_.flush();
}

void UCIePhysChannel::finish() {
    out_.verbose(CALL_INFO, 1, 0,
        "UCIePhysChannel finish: flits_sent=%" PRIu64
        " flits_received=%" PRIu64
        " bytes_sent=%" PRIu64
        " bytes_received=%" PRIu64 "\n",
        stat_flits_sent_->getCollectionCount(),
        stat_flits_received_->getCollectionCount(),
        stat_bytes_sent_->getCollectionCount(),
        stat_bytes_received_->getCollectionCount());
}

// ---------------------------------------------------------------------------
// PhysChannelAPI interface
// ---------------------------------------------------------------------------

bool UCIePhysChannel::send(SST::Event* payload, int ext_vn) {
    if (ext_vn < 0 || static_cast<uint32_t>(ext_vn) >= num_vns_)
        out_.fatal(CALL_INFO, -1,
            "send: ext_vn=%d out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_);

    auto     uevn = static_cast<uint32_t>(ext_vn);
    uint32_t sid  = ext_vn_to_stack_[uevn];
    uint32_t ivn  = ext_vn_to_inner_vn_[uevn];

    // Each send() occupies exactly one UCIe FLIT credit slot.
    if (stacks_[sid].credits_available[ivn] < 1)
        return false;

    stacks_[sid].send_queues[ivn].push_back(payload);
    trySend();
    return true;
}

SST::Event* UCIePhysChannel::recv(int ext_vn) {
    if (ext_vn < 0 || static_cast<uint32_t>(ext_vn) >= num_vns_)
        out_.fatal(CALL_INFO, -1,
            "recv: ext_vn=%d out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_);
    auto     uevn = static_cast<uint32_t>(ext_vn);
    uint32_t sid  = ext_vn_to_stack_[uevn];
    uint32_t ivn  = ext_vn_to_inner_vn_[uevn];
    auto& q = stacks_[sid].recv_queues[ivn];
    if (q.empty()) return nullptr;
    auto* ev = q.front();
    q.pop_front();
    return ev;
}

bool UCIePhysChannel::requestToReceive(int ext_vn) {
    if (ext_vn < 0 || static_cast<uint32_t>(ext_vn) >= num_vns_)
        out_.fatal(CALL_INFO, -1,
            "requestToReceive: ext_vn=%d out of range [0, %" PRIu32 ")\n",
            ext_vn, num_vns_);
    auto     uevn = static_cast<uint32_t>(ext_vn);
    uint32_t sid  = ext_vn_to_stack_[uevn];
    uint32_t ivn  = ext_vn_to_inner_vn_[uevn];
    return !stacks_[sid].recv_queues[ivn].empty();
}

void UCIePhysChannel::setNotifyOnReceive(HandlerBase* h) { notify_receive_ = h; }
void UCIePhysChannel::setNotifyOnSend(HandlerBase* h)    { notify_send_    = h; }

void UCIePhysChannel::sendUntimedData(SST::Event* payload) {
    out_.verbose(CALL_INFO, 7, 0, "sendUntimedData\n");
    out_.flush();
    auto* f = new UCIePhysDataFlit(endpoint_id_, 0, 0, 0);
    f->payload = payload;
    link_->sendUntimedData(f);
}

SST::Event* UCIePhysChannel::recvUntimedData() {
    if (untimed_recv_queue_.empty()) return nullptr;
    auto* ev = untimed_recv_queue_.front();
    untimed_recv_queue_.pop_front();
    out_.verbose(CALL_INFO, 7, 0,
        "recvUntimedData: queue_remaining=%zu\n", untimed_recv_queue_.size());
    out_.flush();
    return ev;
}

bool UCIePhysChannel::spaceToSend(int ext_vn, int num_bits) {
    if (ext_vn < 0 || static_cast<uint32_t>(ext_vn) >= num_vns_)
        out_.fatal(CALL_INFO, -1,
            "spaceToSend: ext_vn=%d out of range [0, %" PRIu32 ")\n",
            ext_vn, num_vns_);
    if (num_bits < 0)
        out_.fatal(CALL_INFO, -1, "spaceToSend: num_bits < 0\n");
    if (num_bits == 0)
        return true;

    // Warn if the caller's event is larger than one UCIe FLIT payload slot.
    // Each send() always consumes exactly one credit regardless of event size;
    // callers must ensure events fit within flit_payload_bytes_.
    if (num_bits > static_cast<int>(flit_payload_bytes_ * 8)) {
        out_.verbose(CALL_INFO, 2, 0,
            "spaceToSend: num_bits=%d exceeds UCIe FLIT payload=%" PRIu32 "B "
            "(format %d). Each send() occupies exactly one FLIT slot.\n",
            num_bits, flit_payload_bytes_, flit_format_);
    }

    auto     uevn = static_cast<uint32_t>(ext_vn);
    uint32_t sid  = ext_vn_to_stack_[uevn];
    uint32_t ivn  = ext_vn_to_inner_vn_[uevn];
    // One credit per event.
    return stacks_[sid].credits_available[ivn] >= 1;
}

// ---------------------------------------------------------------------------
// Arbitration helpers
// ---------------------------------------------------------------------------

bool UCIePhysChannel::tryFlitFromStack(uint32_t sid) {
    if (!stacks_[sid].enabled) return false;

    auto& st = stacks_[sid];

    for (uint32_t vi = 0; vi < st.num_vns; vi++) {
        uint32_t ivn = (st.last_vn_sent + vi) % st.num_vns;

        if (st.send_queues[ivn].empty()) continue;

        // Each event occupies exactly one UCIe FLIT credit slot.
        if (st.credits_available[ivn] < 1) {
            stat_credit_stalls_->addData(1);
            continue;
        }

        auto* payload = st.send_queues[ivn].front();
        st.send_queues[ivn].pop_front();
        st.credits_available[ivn] -= 1;
        st.last_vn_sent = (ivn + 1) % st.num_vns;

        auto now_ns       = getCurrentSimTimeNano();
        auto departure_ns = std::max(now_ns, next_send_time_ns_);

        auto* f = new UCIePhysDataFlit(endpoint_id_, remote_id_,
                                        static_cast<int>(ivn),
                                        static_cast<uint8_t>(sid));
        f->payload = payload;
        link_->send(departure_ns - now_ns, tc_ns_, f);
        next_send_time_ns_ = departure_ns + ser_delay_ns_;

        stat_flits_sent_->addData(1);
        // Record payload slot consumed (flit_payload_bytes_) as the byte cost.
        stat_bytes_sent_->addData(flit_payload_bytes_);

        round_robin_idx_ = (sid + 1) % num_stacks_;
        last_sent_stack_ = static_cast<int>(sid);

        if (notify_send_) {
            bool keep = (*notify_send_)(toExtVn(sid, ivn));
            if (!keep) notify_send_ = nullptr;
        }
        return true;
    }
    return false;
}

bool UCIePhysChannel::hasWork(uint32_t sid) const {
    if (!stacks_[sid].enabled) return false;
    for (const auto& q : stacks_[sid].send_queues)
        if (!q.empty()) return true;
    return false;
}

void UCIePhysChannel::sendNop(uint32_t sid) {
    auto now_ns       = getCurrentSimTimeNano();
    auto departure_ns = std::max(now_ns, next_send_time_ns_);
    auto* f = new UCIeNopFlit(endpoint_id_, remote_id_, static_cast<uint8_t>(sid));
    link_->send(departure_ns - now_ns, tc_ns_, f);
    next_send_time_ns_ = departure_ns + ser_delay_ns_;
    last_sent_stack_   = static_cast<int>(sid);
    stat_nop_flits_sent_->addData(1);
}

// ---------------------------------------------------------------------------
// Multi-stack arbitration dispatcher
// ---------------------------------------------------------------------------

void UCIePhysChannel::trySend() {
    if (num_stacks_ == 1) {
        tryFlitFromStack(0);
        return;
    }

    bool last_was_limited = (last_sent_stack_ >= 0) &&
                             stacks_[static_cast<uint32_t>(last_sent_stack_)].effective_bw_limit;

    if (last_was_limited) {
        uint32_t required = 1u - static_cast<uint32_t>(last_sent_stack_);
        auto     other    = static_cast<uint32_t>(last_sent_stack_);

        if (tryFlitFromStack(required)) return;

        if (hasWork(other)) {
            sendNop(required);
            tryFlitFromStack(other);
        }
    } else {
        for (uint32_t si = 0; si < num_stacks_; si++) {
            uint32_t sid = (round_robin_idx_ + si) % num_stacks_;
            if (tryFlitFromStack(sid)) return;
        }
    }
}

// ---------------------------------------------------------------------------
// Incoming FLIT handler — routes timed DATA/CREDIT/NOP FLITs by stack
// ---------------------------------------------------------------------------

void UCIePhysChannel::handleIncoming(SST::Event* ev) {
    auto* base = dynamic_cast<UCIeFlitBase*>(ev);
    if (!base) { delete ev; return; }

    switch (base->type) {

    case UCIeFlitBase::Type::NOP:
        // UCIe spec §3.1: NOP FLITs must not be forwarded to the Protocol Layer.
        break;

    case UCIeFlitBase::Type::CREDIT: {
        auto* f = static_cast<UCIeCreditFlit*>(base);
        uint32_t sid = f->stack_id;
        int      ivn = f->vn;
        if (sid < num_stacks_ && stacks_[sid].enabled &&
            ivn >= 0 && static_cast<uint32_t>(ivn) < stacks_[sid].num_vns) {
            stacks_[sid].credits_available[static_cast<uint32_t>(ivn)] += f->credits_returned;
            trySend();
        } else {
            out_.fatal(CALL_INFO, 1,
                "Received CREDIT flit with invalid stack=%" PRIu32 " vn=%" PRId32 "\n",
                sid, ivn);
        }
        break;
    }

    case UCIeFlitBase::Type::DATA: {
        // PhysChannel DATA FLITs are always UCIePhysDataFlit.
        auto* f = dynamic_cast<UCIePhysDataFlit*>(base);
        if (!f) {
            out_.fatal(CALL_INFO, 1,
                "Received DATA FLIT that is not a UCIePhysDataFlit — "
                "both ends of the link must use ucie.UCIePhysChannel\n");
            delete ev;
            return;
        }

        uint32_t sid = f->stack_id;
        int      ivn = f->vn;

        if (sid >= num_stacks_ || !stacks_[sid].enabled ||
            ivn < 0 || static_cast<uint32_t>(ivn) >= stacks_[sid].num_vns) {
            out_.fatal(CALL_INFO, 1,
                "Received PhysData FLIT with invalid stack=%" PRIu32 " vn=%" PRId32 "\n",
                sid, ivn);
            delete ev;
            return;
        }

        auto uivn = static_cast<uint32_t>(ivn);

        stat_flits_received_->addData(1);
        stat_bytes_received_->addData(flit_payload_bytes_);

        stacks_[sid].recv_queues[uivn].push_back(f->payload);
        f->payload = nullptr;
        stacks_[sid].credits_to_return[uivn]++;

        if (stacks_[sid].recv_queues[uivn].size() > stacks_[sid].num_credits) {
            out_.fatal(CALL_INFO, -1,
                "recv_queue overflow: stack=%" PRIu32 " inner_vn=%" PRIu32
                " depth=%zu > num_credits=%" PRIu32 ". "
                "The consumer is not draining events at link rate. "
                "Increase num_credits or slow the link.\n",
                sid, uivn,
                stacks_[sid].recv_queues[uivn].size(),
                stacks_[sid].num_credits);
        }

        auto ext_vn = toExtVn(sid, uivn);
        if (notify_receive_) {
            bool keep = (*notify_receive_)(ext_vn);
            if (!keep) notify_receive_ = nullptr;
        }
        returnCredits(sid, uivn);
        break;
    }

    default:
        out_.fatal(CALL_INFO, 1,
            "Received unexpected FLIT type %" PRId32 " in handleIncoming\n",
            static_cast<int>(base->type));
        break;
    }

    delete ev;
}

// ---------------------------------------------------------------------------
// Credit return
// ---------------------------------------------------------------------------

void UCIePhysChannel::returnCredits(uint32_t sid, uint32_t ivn) {
    if (stacks_[sid].credits_to_return[ivn] == 0) return;

    auto* f = new UCIeCreditFlit(endpoint_id_, remote_id_,
                                  stacks_[sid].credits_to_return[ivn],
                                  static_cast<int>(ivn),
                                  static_cast<uint8_t>(sid));
    stacks_[sid].credits_to_return[ivn] = 0;

    auto now_ns       = getCurrentSimTimeNano();
    auto departure_ns = std::max(now_ns, next_credit_send_time_ns_);
    link_->send(departure_ns - now_ns, tc_ns_, f);
    next_credit_send_time_ns_ = departure_ns + credit_ser_delay_ns_;
}
