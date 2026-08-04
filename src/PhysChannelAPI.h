//
// PhysChannelAPI.h
//
// Copyright (C) 2025-2026 Tactical Computing Laboratories, LLC
// All Rights Reserved
// contact@tactcomplabs.com
//
// See LICENSE in the top level directory for licensing details
//

#ifndef PRYDWEN_PHYSCHANNEL_API_H
#define PRYDWEN_PHYSCHANNEL_API_H

#include <functional>
#include <vector>

#include "sst_tclconfig.h"

namespace SST::Prydwen {

// -- Verbosity Constants
#define PRYDWEN_VERBOSE_NONE  0
#define PRYDWEN_VERBOSE_MIN   1
#define PRYDWEN_VERBOSE_LOW   2
#define PRYDWEN_VERBOSE_MED   5
#define PRYDWEN_VERBOSE_HIGH  8
#define PRYDWEN_VERBOSE_ALL   10

/**
 * Descriptor passed to PhysChannelAPI::send().
 *
 * Carries the logical flit event together with the metadata needed for the
 * physical channel to fragment (or forward) it correctly.
 *
 * Ownership: the PhysChannelAPI implementation takes ownership of
 * `desc.flit` on every send() call (it will delete it after use).
 */
struct PhysChannelFlitDescriptor {
  SST::Event*                              flit{};               // logical flit / credit / event — OWNED by callee
  SST::Interfaces::SimpleNetwork::Request* req{};                // non-owning; nullptr for credits
  uint64_t                                 packet_id{};          // Mordred packet ID (0 for credits)
  uint32_t                                 packet_size_bits{};   // full logical packet size in bits (0 for credits)
  bool                                     is_first{ false };    // true only for the HEAD flit of a packet
  bool                                     is_last{ false };     // true only for the TAIL flit of a packet
};

/**
 * Abstract base class for Prydwen physical channel subcomponents.
 *
 * A physical channel moves SST::Event* objects between two endpoints over a
 * raw SST::Link. It is the pluggable transport layer beneath MordredNicPC and
 * RtrPortControlPC. Multiple virtual networks (VNs) are supported for
 * ordering and flow-control separation.
 *
 * VN count is passed as a constructor argument so implementations can size
 * internal queues at construction time.
 *
 * Callers pass their native event types (e.g., MordredFlit, MordredCreditEvent, …)
 * directly. No SimpleNetwork::Request wrapper is required or produced.
 */
class PhysChannelAPI : public SST::SubComponent {
public:
  SST_ELI_REGISTER_SUBCOMPONENT_API( SST::Prydwen::PhysChannelAPI, int )

  using HandlerBase = SSTHandlerBase<bool, int>;

  template<typename classT, auto funcT, typename dataT = void>
#if defined(SST_MAJOR_VERSION) && SST_MAJOR_VERSION >= 16
  using Handler2 = SSTHandler<bool, int, classT, dataT, funcT>;
#else
  using Handler2 = SSTHandler2<bool, int, classT, dataT, funcT>;
#endif

  // Factory type: given the deserialized HEAD flit event, the total Mordred
  // flit count (m_count >= 2), and the external VN, returns a vector of
  // exactly m_count SST::Event* objects (HEAD + BODYs + TAIL).
  // The PhysChannelAPI implementation calls this on the receive side after
  // reassembling all physical-layer fragments of one logical message.
  using FlitFactory = std::function<std::vector<SST::Event*>( SST::Event*, uint32_t, int )>;

  PhysChannelAPI( ComponentId_t id, Params& /*params*/, int /*num_vns*/ ) : SubComponent( id ) {}

  // Single-arg overload used by UCIeAdapterBase<PhysChannelAPI> so the template
  // base can call SSTBase(id) uniformly regardless of which interface is in use.
  explicit PhysChannelAPI( ComponentId_t id ) : SubComponent( id ) {}

  ~PhysChannelAPI() override                                 = default;

  // --- Timed send / receive ---

  // send() takes ownership of desc.flit on every call.
  // For HEAD (desc.is_first == true): serialize+fragment the flit.
  // For BODY/TAIL (desc.is_first == false): may be discarded by implementations
  //   that reconstruct them on the receive side.
  virtual bool        send( const PhysChannelFlitDescriptor& desc, int vn ) = 0;
  virtual SST::Event* recv( int vn )                                         = 0;

  // --- Untimed phases (init / complete) ---

  virtual void        sendUntimedData( SST::Event* payload ) = 0;
  virtual SST::Event* recvUntimedData()                      = 0;

  // --- Flow control ---

  // Default returns true; implementations backed by hardware (e.g. UCIe) may
  // override to reflect actual TX buffer availability.
  virtual bool spaceToSend( int /*vn*/, int /*num_bits*/ ) { return true; }

  virtual bool requestToReceive( int vn )                 = 0;

  // --- Fragmentation support ---

  // Tell the physical channel the logical network flit size (in bits).
  // Called during setup() so implementations can compute the number of physical flits
  // m_count = ceil(packet_size_bits / network_flit_size_bits) on send.
  // Default: no-op (raw-link channels forward whole flits).
  virtual void setNetworkFlitSize( uint32_t /*bits*/ ) {}

  // Register the factory function used to synthesize M Mordred flits from
  // the deserialized HEAD flit on the receive side.
  // Default: no-op (raw-link channels deliver the event directly).
  virtual void setFlitFactory( FlitFactory /*factory*/ ) {}

  // --- Receive / send notification ---

  virtual void setNotifyOnReceive( HandlerBase* handler ) = 0;

  virtual void setNotifyOnSend( HandlerBase* /*handler*/ ) {}  // optional; no-op default

  // --- Status ---

  virtual bool               isNetworkInitialized() const = 0;
  virtual const UnitAlgebra& getLinkBW() const            = 0;

  // Returns the maximum payload bytes that fit in a single flit.
  // Returns 0 if this implementation has no flit-size constraint.
  // Callers that must decompose large payloads should query this before sending.
  virtual uint32_t getFlitPayloadBytes() const { return 0; }

  // --- Serialization ---

  PhysChannelAPI() : SubComponent() {}

  void serialize_order( SST::Core::Serialization::serializer& ser ) override { SubComponent::serialize_order( ser ); }
};

}  // namespace SST::Prydwen
#endif  // PRYDWEN_PHYSCHANNEL_API_H
