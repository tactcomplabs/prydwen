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

#include "sst_tclconfig.h"

namespace SST::Prydwen {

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
  using Handler2 = SSTHandler2<bool, int, classT, dataT, funcT>;

  PhysChannelAPI( ComponentId_t id, Params& /*params*/, int /*num_vns*/ ) : SubComponent( id ) {}

  // Single-arg overload used by UCIeAdapterBase<PhysChannelAPI> so the template
  // base can call SSTBase(id) uniformly regardless of which interface is in use.
  explicit PhysChannelAPI( ComponentId_t id ) : SubComponent( id ) {}

  ~PhysChannelAPI() override                                 = default;

  // --- Timed send / receive ---

  virtual bool        send( SST::Event* payload, int vn )    = 0;
  virtual SST::Event* recv( int vn )                         = 0;

  // --- Untimed phases (init / complete) ---

  virtual void        sendUntimedData( SST::Event* payload ) = 0;
  virtual SST::Event* recvUntimedData()                      = 0;

  // --- Flow control ---

  // Default returns true; implementations backed by hardware (e.g. UCIe) may
  // override to reflect actual TX buffer availability.
  virtual bool spaceToSend( int /*vn*/, int /*num_bits*/ ) { return true; }

  virtual bool requestToReceive( int vn )                 = 0;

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
