#include "uciePhysChannel.h"
#include <cinttypes>

using namespace SST::Prydwen::UCIe;

// ---------------------------------------------------------------------------
// Construction — size typed queues from base's stacks_ vector
// ---------------------------------------------------------------------------

UCIePhysChannel::UCIePhysChannel( SST::ComponentId_t id, SST::Params& params, int num_vns )
  : UCIeAdapterBase<SST::Prydwen::PhysChannelAPI>( id, params, num_vns ) {
  send_queues_.resize( num_stacks_ );
  recv_queues_.resize( num_stacks_ );
  for( uint32_t sid = 0; sid < num_stacks_; sid++ ) {
    send_queues_[sid].resize( stacks_[sid].num_vns );
    recv_queues_[sid].resize( stacks_[sid].num_vns );
  }
}

// ---------------------------------------------------------------------------
// SST::Prydwen::PhysChannelAPI public interface
// ---------------------------------------------------------------------------

bool UCIePhysChannel::send( SST::Event* payload, int ext_vn ) {
  if( ext_vn < 0 || static_cast<uint32_t>( ext_vn ) >= num_vns_ )
    out_.fatal( CALL_INFO, -1, "send: ext_vn=%d out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_ );

  auto     uevn = static_cast<uint32_t>( ext_vn );
  uint32_t sid  = ext_vn_to_stack_[uevn];
  uint32_t ivn  = ext_vn_to_inner_vn_[uevn];

  // Each send() occupies exactly one UCIe FLIT credit slot
  if( stacks_[sid].credits_available[ivn] < 1 )
    return false;

  send_queues_[sid][ivn].push_back( payload );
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

bool UCIePhysChannel::spaceToSend( int ext_vn, int num_bits ) {
  if( ext_vn < 0 || static_cast<uint32_t>( ext_vn ) >= num_vns_ )
    out_.fatal( CALL_INFO, -1, "spaceToSend: ext_vn=%d out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_ );
  if( num_bits < 0 )
    out_.fatal( CALL_INFO, -1, "spaceToSend: num_bits < 0\n" );
  if( num_bits == 0 )
    return true;

  // Warn if the caller's event is larger than one FLIT payload slot. Each
  // send() always consumes exactly one credit regardless of event size.
  if( num_bits > static_cast<int>( flit_payload_bytes_ * 8 ) ) {
    out_.verbose(
      CALL_INFO,
      2,
      0,
      "spaceToSend: num_bits=%d exceeds UCIe FLIT payload=%" PRIu32 "B "
      "(format %d). Each send() occupies exactly one FLIT slot.\n",
      num_bits,
      flit_payload_bytes_,
      flit_format_
    );
  }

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

void UCIePhysChannel::frontFlitCost( uint32_t /*sid*/, uint32_t /*ivn*/, uint32_t& out_flits, uint64_t& out_bytes ) const {
  // PhysChannel: each event always occupies exactly one FLIT slot
  out_flits = 1;
  out_bytes = flit_payload_bytes_;
}

uint32_t UCIePhysChannel::getFlitPayloadBytes() const {
  return flit_payload_bytes_;
}

UCIeFlitBase* UCIePhysChannel::dequeueAndWrap( uint32_t sid, uint32_t ivn ) {
  auto* payload = send_queues_[sid][ivn].front();
  send_queues_[sid][ivn].pop_front();
  auto* f    = new UCIePhysDataFlit( static_cast<int>( ivn ), static_cast<uint8_t>( sid ) );
  f->payload = payload;
  return f;
}

void UCIePhysChannel::deliverData( UCIeFlitBase* flit, uint32_t sid ) {
  auto* f = dynamic_cast<UCIePhysDataFlit*>( flit );
  if( !f ) {
    out_.fatal(
      CALL_INFO,
      1,
      "Received DATA FLIT that is not a UCIePhysDataFlit — "
      "both ends of the link must use ucie.UCIePhysChannel\n"
    );
    return;
  }

  int ivn = f->vn;
  if( ivn < 0 || static_cast<uint32_t>( ivn ) >= stacks_[sid].num_vns ) {
    out_.fatal( CALL_INFO, 1, "Received PhysData FLIT with invalid vn=%" PRId32 " for stack=%" PRIu32 "\n", ivn, sid );
    return;
  }
  auto uivn = static_cast<uint32_t>( ivn );

  stat_bytes_received_->addData( flit_payload_bytes_ );

  recv_queues_[sid][uivn].push_back( f->payload );
  f->payload = nullptr;
  stacks_[sid].credits_to_return[uivn]++;

  if( recv_queues_[sid][uivn].size() > stacks_[sid].num_credits ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "recv_queue overflow: stack=%" PRIu32 " inner_vn=%" PRIu32 " depth=%zu > num_credits=%" PRIu32 ". "
      "The consumer is not draining events at link rate. "
      "Increase num_credits or slow the link.\n",
      sid,
      uivn,
      recv_queues_[sid][uivn].size(),
      stacks_[sid].num_credits
    );
  }

  int ext_vn = toExtVn( sid, uivn );
  if( notify_receive_ ) {
    bool keep = ( *notify_receive_ )( ext_vn );
    if( !keep )
      notify_receive_ = nullptr;
  }
  returnCredits( sid, uivn );
}

void UCIePhysChannel::deliverUntimedData( UCIeFlitBase* flit ) {
  auto* f = dynamic_cast<UCIePhysDataFlit*>( flit );
  if( f && f->payload ) {
    out_.verbose(
      CALL_INFO, 7, 0, "untimed PhysData FLIT received; untimed_queue now %zu\n", untimed_recv_queue_.size() + 1
    );
    untimed_recv_queue_.push_back( f->payload );
    f->payload = nullptr;
  }
}
