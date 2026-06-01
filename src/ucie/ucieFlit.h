#pragma once
#include "sst_tclconfig.h"
#include <cstdint>
#include <vector>

namespace SST::Prydwen::UCIe {

// UCIe FLIT format table (UCIe 2.0/3.0 spec, Table 3-1).
// total_bytes: bytes on wire including all header and CRC.
// payload_bytes: usable data bytes available to the protocol layer.
// Credit accounting uses payload_bytes; serialization uses total_bytes.
struct FlitFormat {
  uint32_t    total_bytes;
  uint32_t    payload_bytes;
  bool        has_crc;
  bool        has_retry;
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
  {  0,   0, false, false,                   "invalid"}, // 0 - sentinel, unused
  {256, 256, false, false,                  "256B-raw"}, // 1 - Raw: all 256B are PL data
  { 68,  64,  true, false,                   "68B-crc"}, // 2 - 2B hdr + 64B PL + 2B CRC
  {256, 240,  true,  true,           "256B-end-header"}, // 3 - 16B overhead (hdr+rsvd+CRC)
  {256, 240,  true,  true,         "256B-start-header"}, // 4 - 16B overhead (hdr+rsvd+CRC)
  {256, 240,  true,  true,   "256B-latopt-no-optional"}, // 5 - 16B overhead, 10B opt unused
  {256, 250,  true,  true, "256B-latopt-with-optional"}, // 6 -  6B overhead, PL fills opt
};
constexpr int FLIT_FORMAT_MIN     = 1;
constexpr int FLIT_FORMAT_MAX     = 6;
constexpr int FLIT_FORMAT_DEFAULT = 5;

// ---------------------------------------------------------------------------
// UCIe FLIT class hierarchy.
//
// UCIeFlitBase — common base; never sent directly. Carries only the type
//   discriminator; src/dest are intentionally absent because prydwen is a
//   point-to-point physical link and the endpoints are topologically fixed.
//
// UCIeWireFlit — intermediate base for all timed-path flits; adds stack_id,
//   which is shared by DATA, CREDIT, and NOP. Never sent directly.
//
// Timed-path (DATA / CREDIT / NOP) — derive from UCIeWireFlit:
//   UCIeDataFlit      — SimpleNetwork path; owns a Request*
//   UCIePhysDataFlit  — PhysChannelAPI path; owns a raw SST::Event*
//   UCIeCreditFlit    — credit return; no payload
//   UCIeNopFlit       — wire-slot filler for BW-limit enforcement; no payload
//
// Untimed-path (init / agree) — derive directly from UCIeFlitBase:
//   UCIeLinkInitFlit   — phase 0, link-level: physical params + sender_id
//   UCIeStackInitFlit  — phase 0, per-stack:  VN count, credits, bw_limit
//   UCIeLinkAgreeFlit  — phase 1, link-level: effective_num_stacks
//   UCIeStackAgreeFlit — phase 1, per-stack:  negotiated bw_limit, VN count, credits
//
// Serialization: each derived class serialize_order() chains to its parent
// so base fields are serialized exactly once. Both non-leaf bases and each
// concrete type carry ImplementSerializable so SST's factory can reconstruct
// the correct dynamic type.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// UCIeFlitBase — common base, never instantiated directly
// ---------------------------------------------------------------------------
class UCIeFlitBase : public SST::Event {
public:
  using Request = SST::Interfaces::SimpleNetwork::Request;
  using nid_t   = SST::Interfaces::SimpleNetwork::nid_t;

  enum class Type : uint8_t {
    DATA,        // Carries a payload across the FDI boundary
    CREDIT,      // Standalone credit return for one (stack, VN)
    NOP,         // Fills a wire slot during 50%-BW-limit enforcement;
                 // discarded silently by the receiver (UCIe spec §3.1)
    LINK_INIT,   // Untimed phase 0: link-level physical param advertisement
    STACK_INIT,  // Untimed phase 0: per-stack VN/credit/BW advertisement
    LINK_AGREE,  // Untimed phase 1: link-level effective_num_stacks confirmation
    STACK_AGREE, // Untimed phase 1: per-stack negotiated value confirmation
  };

  Type type;

  UCIeFlitBase() : SST::Event(), type( Type::DATA ) {}

  explicit UCIeFlitBase( Type t ) : SST::Event(), type( t ) {}

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    Event::serialize_order( ser );
    SST_SER( type );
  }

  ImplementSerializable( UCIe::UCIeFlitBase )
};

// ---------------------------------------------------------------------------
// UCIeWireFlit — timed-path intermediate base, never instantiated directly
// ---------------------------------------------------------------------------
class UCIeWireFlit : public UCIeFlitBase {
public:
  uint8_t stack_id;

  UCIeWireFlit() : UCIeFlitBase( Type::DATA ), stack_id( 0 ) {}

  UCIeWireFlit( Type t, uint8_t sid ) : UCIeFlitBase( t ), stack_id( sid ) {}

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    UCIeFlitBase::serialize_order( ser );
    SST_SER( stack_id );
  }

  ImplementSerializable( UCIe::UCIeWireFlit )
};

// ---------------------------------------------------------------------------
// UCIeDataFlit — SimpleNetwork path; owns a Request*
// ---------------------------------------------------------------------------
class UCIeDataFlit : public UCIeWireFlit {
public:
  int      vn;   // inner VN within the stack
  Request* req;  // owned; transferred to receiver's recv_queue on arrival

  UCIeDataFlit() : UCIeWireFlit( Type::DATA, 0 ), vn( 0 ), req( nullptr ) {}

  UCIeDataFlit( int vn_, uint8_t sid ) : UCIeWireFlit( Type::DATA, sid ), vn( vn_ ), req( nullptr ) {}

  ~UCIeDataFlit() override { delete req; }

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    UCIeWireFlit::serialize_order( ser );
    SST_SER( vn );
    SST_SER( req );
  }

  ImplementSerializable( UCIe::UCIeDataFlit )
};

// ---------------------------------------------------------------------------
// UCIePhysDataFlit — PhysChannelAPI path; owns a raw SST::Event*
//
// Used by UCIePhysChannel (PhysChannelAPI implementation). The payload is
// a caller-native event (e.g. MordredFlit) transferred across the UCIe wire
// without any SimpleNetwork::Request wrapping. Each send() call occupies
// exactly one UCIe FLIT slot — callers must ensure events fit within
// flit_payload_bytes.
// ---------------------------------------------------------------------------
class UCIePhysDataFlit : public UCIeWireFlit {
public:
  SST::Event* payload;  // owned; transferred to receiver's recv_queue on arrival
  int         vn;       // inner VN within the stack

  UCIePhysDataFlit() : UCIeWireFlit( Type::DATA, 0 ), payload( nullptr ), vn( 0 ) {}

  UCIePhysDataFlit( int vn_, uint8_t sid ) : UCIeWireFlit( Type::DATA, sid ), payload( nullptr ), vn( vn_ ) {}

  ~UCIePhysDataFlit() override { delete payload; }

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    UCIeWireFlit::serialize_order( ser );
    SST_SER( vn );
    SST_SER( payload );
  }

  ImplementSerializable( UCIe::UCIePhysDataFlit )
};

// ---------------------------------------------------------------------------
// UCIePhysFragFlit — one physical-layer fragment of a logical SST::Event*.
//
// UCIePhysChannel computes p_count = ceil(packet_size_bits/8 / flit_payload_bytes)
// and creates P UCIePhysFragFlit objects per HEAD event.  The HEAD SST::Event*
// is attached to frag 0 (event_payload); frags 1..P-1 are timing-only tokens
// whose event_payload is null.  The receiver stores the event from frag 0 and
// delivers it (via FlitFactory if m_count > 0) once all P frags have arrived.
//
// For small packets (p_count == 1) the path reduces to a single-fragment
// pass-through.  m_count == 0 signals a credit or other event that should be
// delivered directly without factory synthesis.
// ---------------------------------------------------------------------------
class UCIePhysFragFlit : public UCIeWireFlit {
public:
  int         vn{};              // inner VN within the stack
  uint32_t    msg_id{};          // monotonically-increasing sender-side message ID
  uint32_t    frag_idx{};        // 0-based index of this fragment within the message
  uint32_t    frag_count{1};     // total number of fragments that make up this message
  uint32_t    m_count{};         // Mordred flit count to synthesize (0 = direct deliver)
  uint64_t    packet_id{};       // Mordred packet_id (passed through to factory)
  SST::Event* event_payload{};   // owned by frag 0 only; null on frags 1..P-1

  UCIePhysFragFlit() : UCIeWireFlit( Type::DATA, 0 ) {}

  UCIePhysFragFlit( int vn_, uint8_t sid ) : UCIeWireFlit( Type::DATA, sid ), vn( vn_ ) {}

  ~UCIePhysFragFlit() override { delete event_payload; }

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    UCIeWireFlit::serialize_order( ser );
    SST_SER( vn );
    SST_SER( msg_id );
    SST_SER( frag_idx );
    SST_SER( frag_count );
    SST_SER( m_count );
    SST_SER( packet_id );
    SST_SER( event_payload );
  }

  ImplementSerializable( UCIe::UCIePhysFragFlit )
};

// ---------------------------------------------------------------------------
// UCIeCreditFlit — credit return; no payload
// ---------------------------------------------------------------------------
class UCIeCreditFlit : public UCIeWireFlit {
public:
  uint32_t credits_returned;  // number of credits being returned
  int      vn;                // inner VN the credits apply to

  UCIeCreditFlit() : UCIeWireFlit( Type::CREDIT, 0 ), credits_returned( 0 ), vn( 0 ) {}

  UCIeCreditFlit( uint32_t cr, int vn_, uint8_t sid )
    : UCIeWireFlit( Type::CREDIT, sid ), credits_returned( cr ), vn( vn_ ) {}

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    UCIeWireFlit::serialize_order( ser );
    SST_SER( credits_returned );
    SST_SER( vn );
  }

  ImplementSerializable( UCIe::UCIeCreditFlit )
};

// ---------------------------------------------------------------------------
// UCIeNopFlit — wire-slot filler for BW-limit enforcement; no payload
// ---------------------------------------------------------------------------
class UCIeNopFlit : public UCIeWireFlit {
public:
  UCIeNopFlit() : UCIeWireFlit( Type::NOP, 0 ) {}

  explicit UCIeNopFlit( uint8_t sid ) : UCIeWireFlit( Type::NOP, sid ) {}

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    UCIeWireFlit::serialize_order( ser );
  }

  ImplementSerializable( UCIe::UCIeNopFlit )
};

// ---------------------------------------------------------------------------
// UCIeLinkInitFlit — untimed phase 0, link-level advertisement.
//
// Carries physical-layer parameters that must match on both sides, plus
// sender_id so the receiver can record the remote endpoint's identity.
// ---------------------------------------------------------------------------
class UCIeLinkInitFlit : public UCIeFlitBase {
public:
  int64_t  sender_id;       // endpoint ID of the sender; recorded as remote_id_
  uint32_t num_stacks;      // how many protocol stacks this side has
  int      flit_format;     // UCIe FLIT format (1-6); must match remote
  uint32_t num_lanes;       // lane count per module; must match remote
  uint32_t lane_speed_gts;  // lane speed GT/s; must match remote
  uint32_t num_modules;     // number of UCIe modules bonded together; must match remote

  UCIeLinkInitFlit() : UCIeFlitBase( Type::LINK_INIT ), sender_id( 0 ), num_stacks( 0 ), flit_format( 0 ),
                       num_lanes( 0 ), lane_speed_gts( 0 ), num_modules( 0 ) {}

  UCIeLinkInitFlit( int64_t sid, uint32_t ns, int ff, uint32_t nl, uint32_t ls, uint32_t nm )
    : UCIeFlitBase( Type::LINK_INIT ), sender_id( sid ), num_stacks( ns ), flit_format( ff ),
      num_lanes( nl ), lane_speed_gts( ls ), num_modules( nm ) {}

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    UCIeFlitBase::serialize_order( ser );
    SST_SER( sender_id );
    SST_SER( num_stacks );
    SST_SER( flit_format );
    SST_SER( num_lanes );
    SST_SER( lane_speed_gts );
    SST_SER( num_modules );
  }

  ImplementSerializable( UCIe::UCIeLinkInitFlit )
};

// ---------------------------------------------------------------------------
// UCIeStackInitFlit — untimed phase 0, per-stack advertisement.
//
// Carries VN count, receive-buffer credits, and bandwidth-limit preference
// for one protocol stack.
// ---------------------------------------------------------------------------
class UCIeStackInitFlit : public UCIeFlitBase {
public:
  uint8_t  stack_id;
  uint32_t num_vns;
  uint32_t credits_per_vn;
  uint8_t  bw_limit;  // 0 = receiver accepts 100% BW; 1 = limited to 50%

  UCIeStackInitFlit() : UCIeFlitBase( Type::STACK_INIT ), stack_id( 0 ), num_vns( 0 ),
                        credits_per_vn( 0 ), bw_limit( 0 ) {}

  UCIeStackInitFlit( uint8_t sid, uint32_t nvns, uint32_t creds, uint8_t bwl )
    : UCIeFlitBase( Type::STACK_INIT ), stack_id( sid ), num_vns( nvns ),
      credits_per_vn( creds ), bw_limit( bwl ) {}

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    UCIeFlitBase::serialize_order( ser );
    SST_SER( stack_id );
    SST_SER( num_vns );
    SST_SER( credits_per_vn );
    SST_SER( bw_limit );
  }

  ImplementSerializable( UCIe::UCIeStackInitFlit )
};

// ---------------------------------------------------------------------------
// UCIeLinkAgreeFlit — untimed phase 1, link-level confirmation.
//
// Carries effective_num_stacks: the min(local, remote) after negotiation.
// ---------------------------------------------------------------------------
class UCIeLinkAgreeFlit : public UCIeFlitBase {
public:
  uint32_t effective_num_stacks;

  UCIeLinkAgreeFlit() : UCIeFlitBase( Type::LINK_AGREE ), effective_num_stacks( 0 ) {}

  explicit UCIeLinkAgreeFlit( uint32_t ens )
    : UCIeFlitBase( Type::LINK_AGREE ), effective_num_stacks( ens ) {}

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    UCIeFlitBase::serialize_order( ser );
    SST_SER( effective_num_stacks );
  }

  ImplementSerializable( UCIe::UCIeLinkAgreeFlit )
};

// ---------------------------------------------------------------------------
// UCIeStackAgreeFlit — untimed phase 1, per-stack confirmation.
//
// Carries the negotiated effective bw_limit, VN count, and credits for one
// protocol stack.
// ---------------------------------------------------------------------------
class UCIeStackAgreeFlit : public UCIeFlitBase {
public:
  uint8_t  stack_id;
  uint8_t  effective_bw_limit;       // 0=100%, 1=50%
  uint32_t effective_num_vns;
  uint32_t effective_credits_per_vn;

  UCIeStackAgreeFlit() : UCIeFlitBase( Type::STACK_AGREE ), stack_id( 0 ), effective_bw_limit( 0 ),
                         effective_num_vns( 0 ), effective_credits_per_vn( 0 ) {}

  UCIeStackAgreeFlit( uint8_t sid, uint8_t bwl, uint32_t nvns, uint32_t creds )
    : UCIeFlitBase( Type::STACK_AGREE ), stack_id( sid ), effective_bw_limit( bwl ),
      effective_num_vns( nvns ), effective_credits_per_vn( creds ) {}

  void serialize_order( SST::Core::Serialization::serializer& ser ) override {
    UCIeFlitBase::serialize_order( ser );
    SST_SER( stack_id );
    SST_SER( effective_bw_limit );
    SST_SER( effective_num_vns );
    SST_SER( effective_credits_per_vn );
  }

  ImplementSerializable( UCIe::UCIeStackAgreeFlit )
};

}  // namespace SST::Prydwen::UCIe
