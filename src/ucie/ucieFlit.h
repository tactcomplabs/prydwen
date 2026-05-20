#pragma once
#include "sst_tclconfig.h"
#include <cstdint>

namespace SST::UCIe {

// UCIe FLIT format table (UCIe 2.0/3.0 spec, Table 3-1).
// total_bytes: bytes on wire including all header and CRC.
// payload_bytes: usable data bytes available to the protocol layer.
// Credit accounting uses payload_bytes; serialization uses total_bytes.
struct FlitFormat {
    uint32_t total_bytes;
    uint32_t payload_bytes;
    bool     has_crc;
    bool     has_retry;
    const char* name;
};

// Index 0 is a sentinel; valid formats are 1-6.
// Values verified against UCIe 2.0 spec (Table 3-1) and UCIe 3.0 spec (identical table).
//
// Format 1 (Raw):                     256B Protocol Layer data, zero overhead
// Format 2 (68B):                     2B header + 64B payload + 2B CRC = 68B wire
// Format 3 (256B End Header):         2B hdr + 240B payload + 10B reserved + 4B CRC = 256B
// Format 4 (256B Start Header):       2B hdr + 240B payload + 10B reserved + 4B CRC = 256B
// Format 5 (LatOpt, no optional):     2B hdr + 240B payload + 10B opt(unused) + 4B CRC = 256B
//                                     CRC is split: bytes 126-127 and 254-255
// Format 6 (LatOpt, with optional):   2B hdr + 250B payload + 4B CRC = 256B
//                                     Protocol layer fills the 10B optional field
constexpr FlitFormat FLIT_FORMATS[] = {
    {   0,   0, false, false, "invalid"                   }, // 0 - sentinel, unused
    { 256, 256, false, false, "256B-raw"                  }, // 1 - Raw: all 256B are PL data
    {  68,  64,  true, false, "68B-crc"                   }, // 2 - 2B hdr + 64B PL + 2B CRC
    { 256, 240,  true,  true, "256B-end-header"           }, // 3 - 16B overhead (hdr+rsvd+CRC)
    { 256, 240,  true,  true, "256B-start-header"         }, // 4 - 16B overhead (hdr+rsvd+CRC)
    { 256, 240,  true,  true, "256B-latopt-no-optional"   }, // 5 - 16B overhead, 10B opt unused
    { 256, 250,  true,  true, "256B-latopt-with-optional" }, // 6 -  6B overhead, PL fills opt
};
constexpr int FLIT_FORMAT_MIN = 1;
constexpr int FLIT_FORMAT_MAX = 6;
constexpr int FLIT_FORMAT_DEFAULT = 5;

// ---------------------------------------------------------------------------
// UCIe FLIT class hierarchy.
//
// UCIeFlitBase is the common routing base; it is never sent directly. The
// five concrete derived classes carry only the fields each type needs:
//
//   UCIeDataFlit      — SimpleNetwork path; owns a Request*
//   UCIePhysDataFlit  — PhysChannelAPI path; owns a raw SST::Event*
//   UCIeCreditFlit  — main simulation path; no Request* (smaller than Data)
//   UCIeNopFlit     — main simulation path; minimal (just stack_id)
//   UCIeInitFlit    — untimed init phase only; link-level or per-stack advertisement
//   UCIeAgreeFlit   — untimed init phase only; agreed negotiated values
//
// Serialization pattern: each derived class serialize_order() chains to
// UCIeFlitBase::serialize_order() so base fields (type, src, dest) are
// serialized exactly once. Both the base and each derived class carry
// ImplementSerializable so SST's factory can reconstruct the correct type.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// UCIeFlitBase — routing base, never instantiated directly
// ---------------------------------------------------------------------------
class UCIeFlitBase : public SST::Event {
public:
    using Request = SST::Interfaces::SimpleNetwork::Request;
    using nid_t   = SST::Interfaces::SimpleNetwork::nid_t;

    enum class Type : uint8_t {
        DATA,   // Carries a Request* across the FDI boundary
        CREDIT, // Standalone credit return for one (stack, VN)
        NOP,    // Fills a wire slot during 50%-BW-limit enforcement;
                // discarded silently by the receiver (UCIe spec §3.1)
        INIT,   // Untimed phase 0: advertise local link/stack configuration
        AGREE,  // Untimed phase 1: confirm negotiated effective configuration
    };

    Type    type;
    int64_t src;
    int64_t dest;

    UCIeFlitBase() : SST::Event(), type(Type::DATA), src(0), dest(0) {}
    UCIeFlitBase(Type t, int64_t s, int64_t d)
        : SST::Event(), type(t), src(s), dest(d) {}

    void serialize_order(SST::Core::Serialization::serializer& ser) override {
        Event::serialize_order(ser);
        SST_SER(type);
        SST_SER(src);
        SST_SER(dest);
    }

    ImplementSerializable(UCIe::UCIeFlitBase)
};

// ---------------------------------------------------------------------------
// UCIeDataFlit — main simulation path; owns a Request*
// ---------------------------------------------------------------------------
class UCIeDataFlit : public UCIeFlitBase {
public:
    int      vn;        // inner VN within the stack
    uint8_t  stack_id;
    Request* req;       // owned; transferred to receiver's recv_queue on arrival

    UCIeDataFlit()
        : UCIeFlitBase(Type::DATA, 0, 0), vn(0), stack_id(0), req(nullptr) {}
    UCIeDataFlit(int64_t src, int64_t dest, int vn, uint8_t sid)
        : UCIeFlitBase(Type::DATA, src, dest), vn(vn), stack_id(sid), req(nullptr) {}
    ~UCIeDataFlit() override { delete req; }

    void serialize_order(SST::Core::Serialization::serializer& ser) override {
        UCIeFlitBase::serialize_order(ser);
        SST_SER(vn);
        SST_SER(stack_id);
        SST_SER(req);
    }

    ImplementSerializable(UCIe::UCIeDataFlit)
};

// ---------------------------------------------------------------------------
// UCIePhysDataFlit — PhysChannelAPI simulation path; owns a raw SST::Event*
//
// Used by UCIePhysChannel (PhysChannelAPI implementation). The payload is
// a caller-native event (e.g. MordredFlit) transferred across the UCIe wire
// without any SimpleNetwork::Request wrapping. Each send() call occupies
// exactly one UCIe FLIT slot — callers must ensure events fit within
// flit_payload_bytes.
// ---------------------------------------------------------------------------
class UCIePhysDataFlit : public UCIeFlitBase {
public:
    SST::Event* payload; // owned; transferred to receiver's recv_queue on arrival
    int         vn;      // inner VN within the stack
    uint8_t     stack_id;

    UCIePhysDataFlit()
        : UCIeFlitBase(Type::DATA, 0, 0), payload(nullptr), vn(0), stack_id(0) {}
    UCIePhysDataFlit(int64_t src, int64_t dest, int vn_, uint8_t sid)
        : UCIeFlitBase(Type::DATA, src, dest), payload(nullptr), vn(vn_), stack_id(sid) {}
    ~UCIePhysDataFlit() override { delete payload; }

    void serialize_order(SST::Core::Serialization::serializer& ser) override {
        UCIeFlitBase::serialize_order(ser);
        SST_SER(vn);
        SST_SER(stack_id);
        SST_SER(payload);
    }

    ImplementSerializable(UCIe::UCIePhysDataFlit)
};

// ---------------------------------------------------------------------------
// UCIeCreditFlit — main simulation path; no Request* field
// ---------------------------------------------------------------------------
class UCIeCreditFlit : public UCIeFlitBase {
public:
    uint32_t credits_returned;  // number of credits being returned
    int      vn;                // inner VN the credits apply to
    uint8_t  stack_id;

    UCIeCreditFlit()
        : UCIeFlitBase(Type::CREDIT, 0, 0), credits_returned(0), vn(0), stack_id(0) {}
    UCIeCreditFlit(int64_t src, int64_t dest, uint32_t cr, int vn, uint8_t sid)
        : UCIeFlitBase(Type::CREDIT, src, dest)
        , credits_returned(cr), vn(vn), stack_id(sid) {}

    void serialize_order(SST::Core::Serialization::serializer& ser) override {
        UCIeFlitBase::serialize_order(ser);
        SST_SER(credits_returned);
        SST_SER(vn);
        SST_SER(stack_id);
    }

    ImplementSerializable(UCIe::UCIeCreditFlit)
};

// ---------------------------------------------------------------------------
// UCIeNopFlit — main simulation path; minimal wire-slot filler
// ---------------------------------------------------------------------------
class UCIeNopFlit : public UCIeFlitBase {
public:
    uint8_t stack_id;

    UCIeNopFlit()
        : UCIeFlitBase(Type::NOP, 0, 0), stack_id(0) {}
    UCIeNopFlit(int64_t src, int64_t dest, uint8_t sid)
        : UCIeFlitBase(Type::NOP, src, dest), stack_id(sid) {}

    void serialize_order(SST::Core::Serialization::serializer& ser) override {
        UCIeFlitBase::serialize_order(ser);
        SST_SER(stack_id);
    }

    ImplementSerializable(UCIe::UCIeNopFlit)
};

// ---------------------------------------------------------------------------
// UCIeInitFlit — untimed init phase 0 advertisement.
//
// is_global == true  → link-level INIT: carries physical-layer parameters
//                      that must match on both sides.
// is_global == false → per-stack INIT: carries VN count, credits, and
//                      bandwidth limit for one stack.
//
// Unused fields in each case are zero-initialized.
// ---------------------------------------------------------------------------
class UCIeInitFlit : public UCIeFlitBase {
public:
    bool is_global;

    // Link-level fields (is_global == true)
    uint32_t num_stacks;      // how many protocol stacks this side has
    int      flit_format;     // UCIe FLIT format (1-6); must match remote
    uint32_t num_lanes;       // lane count per module; must match remote
    uint32_t lane_speed_gts;  // lane speed GT/s; must match remote
    uint32_t num_modules;     // number of UCIe modules bonded together; must match remote

    // Per-stack fields (is_global == false)
    uint8_t  stack_id;
    uint32_t num_vns;
    uint32_t credits_per_vn;
    uint8_t  bw_limit;   // 0 = receiver accepts 100% BW; 1 = limited to 50%

    // Link-level constructor
    UCIeInitFlit(int64_t src, int64_t dest,
                 uint32_t ns, int ff, uint32_t nl, uint32_t ls, uint32_t nm)
        : UCIeFlitBase(Type::INIT, src, dest)
        , is_global(true)
        , num_stacks(ns), flit_format(ff), num_lanes(nl), lane_speed_gts(ls), num_modules(nm)
        , stack_id(0), num_vns(0), credits_per_vn(0), bw_limit(0) {}

    // Per-stack constructor
    UCIeInitFlit(int64_t src, int64_t dest,
                 uint8_t sid, uint32_t nvns, uint32_t creds, uint8_t bwl)
        : UCIeFlitBase(Type::INIT, src, dest)
        , is_global(false)
        , num_stacks(0), flit_format(0), num_lanes(0), lane_speed_gts(0), num_modules(0)
        , stack_id(sid), num_vns(nvns), credits_per_vn(creds), bw_limit(bwl) {}

    // Default constructor (for deserialization)
    UCIeInitFlit()
        : UCIeFlitBase(Type::INIT, 0, 0)
        , is_global(false)
        , num_stacks(0), flit_format(0), num_lanes(0), lane_speed_gts(0), num_modules(0)
        , stack_id(0), num_vns(0), credits_per_vn(0), bw_limit(0) {}

    void serialize_order(SST::Core::Serialization::serializer& ser) override {
        UCIeFlitBase::serialize_order(ser);
        SST_SER(is_global);
        SST_SER(num_stacks);
        SST_SER(flit_format);
        SST_SER(num_lanes);
        SST_SER(lane_speed_gts);
        SST_SER(num_modules);
        SST_SER(stack_id);
        SST_SER(num_vns);
        SST_SER(credits_per_vn);
        SST_SER(bw_limit);
    }

    ImplementSerializable(UCIe::UCIeInitFlit)
};

// ---------------------------------------------------------------------------
// UCIeAgreeFlit — untimed init phase 1 confirmation of negotiated values.
//
// is_global == true  → link-level AGREE: carries effective_num_stacks.
// is_global == false → per-stack AGREE: carries agreed bw_limit, VN count,
//                      and credits for one stack.
// ---------------------------------------------------------------------------
class UCIeAgreeFlit : public UCIeFlitBase {
public:
    bool is_global;

    // Link-level (is_global == true)
    uint32_t effective_num_stacks;

    // Per-stack (is_global == false)
    uint8_t  stack_id;
    uint8_t  effective_bw_limit;       // 0=100%, 1=50%
    uint32_t effective_num_vns;
    uint32_t effective_credits_per_vn;

    // Link-level constructor
    UCIeAgreeFlit(int64_t src, int64_t dest, uint32_t ens)
        : UCIeFlitBase(Type::AGREE, src, dest)
        , is_global(true)
        , effective_num_stacks(ens)
        , stack_id(0), effective_bw_limit(0)
        , effective_num_vns(0), effective_credits_per_vn(0) {}

    // Per-stack constructor
    UCIeAgreeFlit(int64_t src, int64_t dest,
                  uint8_t sid, uint8_t bwl, uint32_t nvns, uint32_t creds)
        : UCIeFlitBase(Type::AGREE, src, dest)
        , is_global(false)
        , effective_num_stacks(0)
        , stack_id(sid), effective_bw_limit(bwl)
        , effective_num_vns(nvns), effective_credits_per_vn(creds) {}

    // Default constructor (for deserialization)
    UCIeAgreeFlit()
        : UCIeFlitBase(Type::AGREE, 0, 0)
        , is_global(false)
        , effective_num_stacks(0)
        , stack_id(0), effective_bw_limit(0)
        , effective_num_vns(0), effective_credits_per_vn(0) {}

    void serialize_order(SST::Core::Serialization::serializer& ser) override {
        UCIeFlitBase::serialize_order(ser);
        SST_SER(is_global);
        SST_SER(effective_num_stacks);
        SST_SER(stack_id);
        SST_SER(effective_bw_limit);
        SST_SER(effective_num_vns);
        SST_SER(effective_credits_per_vn);
    }

    ImplementSerializable(UCIe::UCIeAgreeFlit)
};

} // namespace UCIe
