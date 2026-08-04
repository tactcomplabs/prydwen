#include "uciePhysChannel.h"
#include <cinttypes>

using namespace SST::Prydwen::UCIe;

// ---------------------------------------------------------------------------
// Construction — size typed queues and reassembly state from stacks_ vector
// ---------------------------------------------------------------------------

UCIePhysChannel::UCIePhysChannel( SST::ComponentId_t id, SST::Params& params, int num_vns )
  : UCIeAdapterBase<SST::Prydwen::PhysChannelAPI>( id, params, num_vns ) {
  send_queues_.resize( num_stacks_ );
  recv_queues_.resize( num_stacks_ );
  reassembly_.resize( num_stacks_ );
  for( uint32_t sid = 0; sid < num_stacks_; sid++ ) {
    send_queues_[sid].resize( stacks_[sid].num_vns );
    recv_queues_[sid].resize( stacks_[sid].num_vns );
    reassembly_[sid].resize( stacks_[sid].num_vns );
  }
  stat_messages_dropped_overflow_ = registerStatistic<uint64_t>( "messages_dropped_overflow" );
}

// ---------------------------------------------------------------------------
// SST::Prydwen::PhysChannelAPI public interface
// ---------------------------------------------------------------------------

bool UCIePhysChannel::send( const PhysChannelFlitDescriptor& desc, int ext_vn ) {
  if( ext_vn < 0 || static_cast<uint32_t>( ext_vn ) >= num_vns_ )
    out_.fatal( CALL_INFO, -1, "send: ext_vn=%d out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_ );

  auto     uevn = static_cast<uint32_t>( ext_vn );
  uint32_t sid  = ext_vn_to_stack_[uevn];
  uint32_t ivn  = ext_vn_to_inner_vn_[uevn];

  // Non-HEAD flits (BODY, TAIL) are discarded here; the receive side
  // reconstructs them via the FlitFactory from the HEAD event.
  if( !desc.is_first ) {
    delete desc.flit;
    return true;
  }

  // --- HEAD (or single-event, e.g. MordredCreditEvent) ---

  // Compute the number of UCIe physical flit slots needed from the logical
  // packet data size.  Credits and other zero-size events occupy one slot.
  const uint32_t data_bytes = ( desc.packet_size_bits + 7 ) / 8;
  const uint32_t p_count    = ( data_bytes == 0 )
                              ? 1u
                              : ( data_bytes + flit_payload_bytes_ - 1 ) / flit_payload_bytes_;

  if( desc.packet_size_bits == 0 && desc.packet_id != 0 ) {
    out_.output(
      CALL_INFO,
      "[WARNING] send: HEAD flit with packet_id=%" PRIu64 " has packet_size_bits=0; "
      "p_count forced to 1 — caller may have forgotten to set packet_size_bits.\n",
      desc.packet_id
    );
  }

  // Mordred flit count to synthesize on the receive side.
  // 0 means "deliver the event directly" (used for credit events).
  uint32_t m_count = 0;
  if( network_flit_size_ > 0 && desc.packet_size_bits > 0 ) {
    m_count = ( desc.packet_size_bits + network_flit_size_ - 1 ) / network_flit_size_;
    if( m_count < 2 )
      m_count = 2;  // Mordred calcNumFlits() guarantees >= 2
  }

  out_.verbose(
    CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0,
    "send: ext_vn=%d data_bytes=%" PRIu32 " p_count=%" PRIu32 " m_count=%" PRIu32 "\n",
    ext_vn, data_bytes, p_count, m_count
  );

  // Create P UCIePhysFragFlit objects.  The HEAD event is attached to frag 0;
  // frags 1..P-1 are timing-only tokens (event_payload == nullptr).
  const uint32_t msg_id = next_msg_id_++;
  for( uint32_t p = 0; p < p_count; p++ ) {
    auto* frag           = new UCIePhysFragFlit( static_cast<int>( ivn ), static_cast<uint8_t>( sid ) );
    frag->msg_id         = msg_id;
    frag->frag_idx       = p;
    frag->frag_count     = p_count;
    frag->m_count        = m_count;
    frag->packet_id      = desc.packet_id;
    frag->event_payload  = ( p == 0 ) ? desc.flit : nullptr;

    send_queues_[sid][ivn].push_back( frag );
  }

  trySend();
  return true;
}

SST::Event* UCIePhysChannel::recv( int ext_vn ) {
  if( ext_vn < 0 || static_cast<uint32_t>( ext_vn ) >= num_vns_ )
    out_.fatal( CALL_INFO, -1, "recv: ext_vn=%d out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_ );
  auto     uevn = static_cast<uint32_t>( ext_vn );
  uint32_t sid  = ext_vn_to_stack_[uevn];
  uint32_t ivn  = ext_vn_to_inner_vn_[uevn];
  auto&    q    = recv_queues_[sid][ivn];
  if( q.empty() )
    return nullptr;
  auto* ev = q.front();
  q.pop_front();
  return ev;
}

bool UCIePhysChannel::requestToReceive( int ext_vn ) {
  if( ext_vn < 0 || static_cast<uint32_t>( ext_vn ) >= num_vns_ )
    out_.fatal( CALL_INFO, -1, "requestToReceive: ext_vn=%d out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_ );
  auto     uevn = static_cast<uint32_t>( ext_vn );
  uint32_t sid  = ext_vn_to_stack_[uevn];
  uint32_t ivn  = ext_vn_to_inner_vn_[uevn];
  return !recv_queues_[sid][ivn].empty();
}

bool UCIePhysChannel::spaceToSend( int ext_vn, int /*num_bits*/ ) {
  // Return whether there is at least one UCIe credit available to transmit the
  // next Mordred logical flit.  When credits are exhausted (all num_credits
  // slots are in-flight), returning false lets the Mordred port controller set
  // sent=false which gives returnCredit() a chance to fire and send
  // accumulated inBuf credits back to the upstream router.  This is the same
  // behavior the original (pre-fragmentation) uciePhysChannel used, and it
  // is essential for correct flow-control when num_credits is small relative
  // to the number of in-flight flits.
  if( ext_vn < 0 || static_cast<uint32_t>( ext_vn ) >= num_vns_ )
    return false;
  auto     uevn = static_cast<uint32_t>( ext_vn );
  uint32_t sid  = ext_vn_to_stack_[uevn];
  uint32_t ivn  = ext_vn_to_inner_vn_[uevn];
  return stacks_[sid].credits_available[ivn] >= 1;
}

void UCIePhysChannel::sendUntimedData( SST::Event* payload ) {
  out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "sendUntimedData\n" );
  out_.flush();
  auto* f    = new UCIePhysDataFlit( 0, 0 );
  f->payload = payload;
  link_->sendUntimedData( f );
}

SST::Event* UCIePhysChannel::recvUntimedData() {
  if( untimed_recv_queue_.empty() )
    return nullptr;
  auto* ev = untimed_recv_queue_.front();
  untimed_recv_queue_.pop_front();
  out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "recvUntimedData: queue_remaining=%zu\n", untimed_recv_queue_.size() );
  out_.flush();
  return ev;
}

// ---------------------------------------------------------------------------
// UCIeAdapterBase hooks
// ---------------------------------------------------------------------------

bool UCIePhysChannel::hasPayload( uint32_t sid, uint32_t ivn ) const {
  return !send_queues_[sid][ivn].empty();
}

void UCIePhysChannel::frontFlitCost(
  uint32_t /*sid*/, uint32_t /*ivn*/, uint32_t& out_flits, uint64_t& out_bytes
) const {
  // Each queued UCIePhysFragFlit occupies exactly one UCIe FLIT slot.
  out_flits = 1;
  out_bytes = flit_payload_bytes_;
}

uint32_t UCIePhysChannel::getFlitPayloadBytes() const {
  return flit_payload_bytes_;
}

UCIeFlitBase* UCIePhysChannel::dequeueAndWrap( uint32_t sid, uint32_t ivn ) {
  // Fragments are pre-built in send(); just return the front one.
  // UCIePhysFragFlit IS a UCIeFlitBase (via UCIeWireFlit), so no wrapping needed.
  auto* frag = send_queues_[sid][ivn].front();
  send_queues_[sid][ivn].pop_front();
  return frag;
}

void UCIePhysChannel::deliverData( UCIeFlitBase* flit, uint32_t sid ) {
  auto* f = dynamic_cast<UCIePhysFragFlit*>( flit );
  if( !f ) {
    out_.fatal(
      CALL_INFO,
      1,
      "Received DATA FLIT that is not a UCIePhysFragFlit — "
      "both ends of the link must use prydwen.uciePhysChannel\n"
    );
    return;
  }

  int      ivn  = f->vn;
  uint32_t uivn = static_cast<uint32_t>( ivn );

  if( ivn < 0 || uivn >= stacks_[sid].num_vns ) {
    out_.fatal(
      CALL_INFO, 1,
      "Received UCIePhysFragFlit with invalid vn=%" PRId32 " for stack=%" PRIu32 "\n",
      ivn, sid
    );
    return;
  }

  stat_bytes_received_->addData( flit_payload_bytes_ );

  // Acknowledge receipt of this physical fragment immediately so the sender
  // can reuse the credit slot. This is local-buffer-occupancy accounting
  // only, by design — see the class doc's "Credit scope" section for why
  // this must not (and does not) wait on upper-layer processing.
  stacks_[sid].credits_to_return[uivn]++;
  returnCredits( sid, uivn );

  // --- Reassembly ---
  auto& rs = reassembly_[sid][uivn];
  if( !rs.active ) {
    // First fragment of a new message — initialize reassembly state.
    rs.msg_id         = f->msg_id;
    rs.frag_count     = f->frag_count;
    rs.m_count        = f->m_count;
    rs.received_frags = 0;
    rs.head_event     = nullptr;
    rs.active         = true;
  }

  if( f->msg_id != rs.msg_id ) {
    out_.fatal(
      CALL_INFO, -1,
      "UCIePhysChannel: msg_id mismatch: expected=%" PRIu32 " got=%" PRIu32
      " on stack=%" PRIu32 " ivn=%" PRIu32 "\n",
      rs.msg_id, f->msg_id, sid, uivn
    );
    return;
  }

  // Frag 0 carries the HEAD SST::Event*; transfer ownership to the reassembly state.
  if( f->frag_idx == 0 ) {
    rs.head_event     = f->event_payload;
    f->event_payload  = nullptr;  // prevent destructor double-free
  }

  rs.received_frags++;

  if( rs.received_frags < rs.frag_count )
    return;  // Still waiting for more fragments.
             // Simulation assumption: the logical layer is not notified until
             // ALL fragments have arrived (bulk delivery).  Real UCIe hardware
             // can begin forwarding to the protocol layer as soon as the first
             // flit lands.  See UCIePhysChannel class doc for details.

  // --- All fragments received: deliver ---
  rs.active = false;

  SST::Event* head_event = rs.head_event;
  rs.head_event          = nullptr;

  if( !head_event ) {
    out_.fatal( CALL_INFO, -1, "UCIePhysChannel: frag 0 carried a null event_payload\n" );
  }

  out_.verbose(
    CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0,
    "deliverData: reassembled msg_id=%" PRIu32 " m_count=%" PRIu32 " stack=%" PRIu32 " ivn=%" PRIu32 "\n",
    rs.msg_id, rs.m_count, sid, uivn
  );

  // Generate output events: M Mordred flits via factory, or direct delivery for credits.
  std::vector<SST::Event*> out_events;
  if( rs.m_count > 0 && flit_factory_ ) {
    out_events = flit_factory_( head_event, rs.m_count, toExtVn( sid, uivn ) );
  } else {
    out_events.push_back( head_event );
  }

  // Drop the entire reassembled message if the recv queue is at capacity.
  // Credits were already returned per-fragment as each physical flit arrived, so the
  // sender pipeline is unaffected.  All M out_events must be deleted together to avoid
  // a leak, since the factory transferred ownership here.
  const uint32_t capacity = stacks_[sid].num_credits * std::max( rs.m_count, 1u );
  if( recv_queues_[sid][uivn].size() >= capacity ) {
    out_.verbose(
      CALL_INFO, PRYDWEN_VERBOSE_LOW, 0,
      "recv_queue full: dropping reassembled message on stack=%" PRIu32 " ivn=%" PRIu32
      " (depth=%zu, capacity=%" PRIu32 ", m_count=%" PRIu32 "). Consumer too slow for link rate.\n",
      sid, uivn, recv_queues_[sid][uivn].size(), capacity, rs.m_count
    );
    for( auto* ev : out_events )
      delete ev;
    dropped_message_count_++;
    stat_messages_dropped_overflow_->addData( 1 );
    return;
  }

  for( auto* ev : out_events )
    recv_queues_[sid][uivn].push_back( ev );

  // Fire the receive notification once after all events are in the queue.
  int ext_vn = toExtVn( sid, uivn );
  if( notify_receive_ ) {
    bool keep = ( *notify_receive_ )( ext_vn );
    if( !keep )
      notify_receive_ = nullptr;
  }
}

void UCIePhysChannel::deliverUntimedData( UCIeFlitBase* flit ) {
  auto* f = dynamic_cast<UCIePhysDataFlit*>( flit );
  if( f && f->payload ) {
    out_.verbose(
      CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "untimed PhysData FLIT received; untimed_queue now %zu\n",
      untimed_recv_queue_.size() + 1
    );
    untimed_recv_queue_.push_back( f->payload );
    f->payload = nullptr;
  }
}
