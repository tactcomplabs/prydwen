#include "uciePhysChannel.h"
#include <cinttypes>
#include <sst/core/serialization/serialize.h>
#include <sst/core/serialization/serializable.h>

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
  // reconstructs them via the FlitFactory from the serialized HEAD.
  if( !desc.is_first ) {
    delete desc.flit;
    return true;
  }

  // --- HEAD (or single-event, e.g. MordredCreditEvent) ---

  // Serialize the flit/event to a byte buffer in two passes (size then pack).
  SST::Core::Serialization::serializer ser;
  ser.start_sizing();
  {
    SST::Event* ev = desc.flit;
    SST::Core::Serialization::sst_ser_object( ser, ev, SST::SerOption::none, "" );
  }
  const size_t total_bytes = ser.size();

  std::vector<uint8_t> buf( total_bytes );
  ser.start_packing( reinterpret_cast<char*>( buf.data() ), total_bytes );
  {
    SST::Event* ev = desc.flit;
    SST::Core::Serialization::sst_ser_object( ser, ev, SST::SerOption::none, "" );
  }
  delete desc.flit;  // callee owns the flit; original is no longer needed

  // Number of UCIe physical flits needed to carry the serialized bytes
  const uint32_t p_count = static_cast<uint32_t>( ( total_bytes + flit_payload_bytes_ - 1 ) / flit_payload_bytes_ );

  // Mordred flit count to synthesize on the receive side.
  // 0 means "deliver the deserialized event directly" (used for credit events).
  uint32_t m_count = 0;
  if( network_flit_size_ > 0 && desc.packet_size_bits > 0 ) {
    m_count = ( desc.packet_size_bits + network_flit_size_ - 1 ) / network_flit_size_;
    if( m_count < 2 )
      m_count = 2;  // Mordred calcNumFlits() guarantees >= 2
  }

  out_.verbose(
    CALL_INFO,
    7,
    0,
    "send: ext_vn=%d total_bytes=%zu p_count=%" PRIu32 " m_count=%" PRIu32 "\n",
    ext_vn,
    total_bytes,
    p_count,
    m_count
  );

  // Create P UCIePhysFragFlit objects and push them to the send queue.
  const uint32_t msg_id = next_msg_id_++;
  for( uint32_t p = 0; p < p_count; p++ ) {
    auto* frag       = new UCIePhysFragFlit( static_cast<int>( ivn ), static_cast<uint8_t>( sid ) );
    frag->msg_id     = msg_id;
    frag->frag_idx   = p;
    frag->frag_count = p_count;
    frag->m_count    = m_count;
    frag->packet_id  = desc.packet_id;

    const size_t offset = static_cast<size_t>( p ) * flit_payload_bytes_;
    const size_t len    = std::min( static_cast<size_t>( flit_payload_bytes_ ), total_bytes - offset );
    frag->data.assign( buf.data() + offset, buf.data() + offset + len );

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
  // behaviour the original (pre-fragmentation) uciePhysChannel used, and it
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
  out_.verbose( CALL_INFO, 7, 0, "sendUntimedData\n" );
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
  out_.verbose( CALL_INFO, 7, 0, "recvUntimedData: queue_remaining=%zu\n", untimed_recv_queue_.size() );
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
  // can reuse the credit slot.
  stacks_[sid].credits_to_return[uivn]++;
  returnCredits( sid, uivn );

  // --- Reassembly ---
  auto& rs = reassembly_[sid][uivn];
  if( !rs.active ) {
    // First fragment of a new message — initialize the assembly buffer.
    rs.msg_id         = f->msg_id;
    rs.frag_count     = f->frag_count;
    rs.m_count        = f->m_count;
    rs.received_frags = 0;
    rs.data.clear();
    rs.data.reserve( static_cast<size_t>( flit_payload_bytes_ ) * f->frag_count );
    rs.active = true;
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

  rs.data.insert( rs.data.end(), f->data.begin(), f->data.end() );
  rs.received_frags++;

  if( rs.received_frags < rs.frag_count )
    return;  // Still waiting for more fragments

  // --- All fragments received: deserialize and deliver ---
  rs.active = false;

  SST::Core::Serialization::serializer deser;
  deser.start_unpacking( reinterpret_cast<char*>( rs.data.data() ), rs.data.size() );
  SST::Event* head_event = nullptr;
  SST::Core::Serialization::sst_ser_object( deser, head_event, SST::SerOption::none, "" );

  if( !head_event ) {
    out_.fatal( CALL_INFO, -1, "UCIePhysChannel: deserialization produced null event\n" );
    return;
  }

  out_.verbose(
    CALL_INFO, 7, 0,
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

  for( auto* ev : out_events )
    recv_queues_[sid][uivn].push_back( ev );

  if( recv_queues_[sid][uivn].size() > stacks_[sid].num_credits * std::max( rs.m_count, 1u ) ) {
    out_.fatal(
      CALL_INFO, -1,
      "recv_queue overflow: stack=%" PRIu32 " ivn=%" PRIu32 " depth=%zu > num_credits=%" PRIu32 ". "
      "Increase num_credits or slow the link.\n",
      sid, uivn, recv_queues_[sid][uivn].size(), stacks_[sid].num_credits
    );
  }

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
      CALL_INFO, 7, 0, "untimed PhysData FLIT received; untimed_queue now %zu\n",
      untimed_recv_queue_.size() + 1
    );
    untimed_recv_queue_.push_back( f->payload );
    f->payload = nullptr;
  }
}
