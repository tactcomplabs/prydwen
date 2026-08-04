#include "ucieInterfaceSN.h"
#include <cinttypes>

using namespace SST::Prydwen::UCIe;
using Request = SST::Interfaces::SimpleNetwork::Request;

// ---------------------------------------------------------------------------
// Construction — size typed queues from base's stacks_ vector
// ---------------------------------------------------------------------------

UCIeInterfaceSN::UCIeInterfaceSN( SST::ComponentId_t id, SST::Params& params, int num_vns )
  : UCIeAdapterBase<SST::Interfaces::SimpleNetwork>( id, params, num_vns ) {
  send_queues_.resize( num_stacks_ );
  recv_queues_.resize( num_stacks_ );
  for( uint32_t sid = 0; sid < num_stacks_; sid++ ) {
    send_queues_[sid].resize( stacks_[sid].num_vns );
    recv_queues_[sid].resize( stacks_[sid].num_vns );
  }
  stat_flits_dropped_overflow_ = registerStatistic<uint64_t>( "flits_dropped_overflow" );
}

// ---------------------------------------------------------------------------
// SST::Interfaces::SimpleNetwork public interface
// ---------------------------------------------------------------------------

bool UCIeInterfaceSN::send( Request* req, int ext_vn ) {
  if( ext_vn < 0 || static_cast<uint32_t>( ext_vn ) >= num_vns_ )
    out_.fatal( CALL_INFO, -1, "send: ext_vn=%" PRId32 " out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_ );

  auto     uevn = static_cast<uint32_t>( ext_vn );
  uint32_t sid  = ext_vn_to_stack_[uevn];
  uint32_t ivn  = ext_vn_to_inner_vn_[uevn];
  req->vn       = static_cast<int>( ivn );

  // Self-addressed: loop back locally without consuming a wire slot
  if( req->dest == endpoint_id_ ) {
    recv_queues_[sid][ivn].push_back( req );
    int ext_out = toExtVn( sid, ivn );
    if( notify_receive_ ) {
      bool keep = ( *notify_receive_ )( ext_out );
      if( !keep )
        notify_receive_ = nullptr;
    }
    if( notify_send_ ) {
      bool keep = ( *notify_send_ )( ext_out );
      if( !keep )
        notify_send_ = nullptr;
    }
    return true;
  }

  if( !spaceToSend( ext_vn, static_cast<int>( req->size_in_bits ) ) )
    return false;
  send_queues_[sid][ivn].push_back( req );
  trySend();
  return true;
}

Request* UCIeInterfaceSN::recv( int ext_vn ) {
  if( ext_vn < 0 || static_cast<uint32_t>( ext_vn ) >= num_vns_ )
    out_.fatal( CALL_INFO, -1, "recv: ext_vn=%" PRId32 " out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_ );
  auto     uevn = static_cast<uint32_t>( ext_vn );
  uint32_t sid  = ext_vn_to_stack_[uevn];
  uint32_t ivn  = ext_vn_to_inner_vn_[uevn];
  auto&    q    = recv_queues_[sid][ivn];
  if( q.empty() )
    return nullptr;
  auto* req = q.front();
  q.pop_front();
  return req;
}

bool UCIeInterfaceSN::requestToReceive( int ext_vn ) {
  if( ext_vn < 0 || static_cast<uint32_t>( ext_vn ) >= num_vns_ )
    out_.fatal( CALL_INFO, -1, "requestToReceive: ext_vn=%" PRId32 " out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_ );
  auto     uevn = static_cast<uint32_t>( ext_vn );
  uint32_t sid  = ext_vn_to_stack_[uevn];
  uint32_t ivn  = ext_vn_to_inner_vn_[uevn];
  return !recv_queues_[sid][ivn].empty();
}

bool UCIeInterfaceSN::spaceToSend( int ext_vn, int num_bits ) {
  if( ext_vn < 0 || static_cast<uint32_t>( ext_vn ) >= num_vns_ )
    out_.fatal( CALL_INFO, -1, "spaceToSend: ext_vn=%" PRId32 " out of range [0, %" PRIu32 ")\n", ext_vn, num_vns_ );
  if( num_bits < 0 )
    out_.fatal( CALL_INFO, -1, "spaceToSend: num_bits < 0\n" );
  if( num_bits == 0 )
    return true;
  auto     uevn  = static_cast<uint32_t>( ext_vn );
  uint32_t sid   = ext_vn_to_stack_[uevn];
  uint32_t ivn   = ext_vn_to_inner_vn_[uevn];
  size_t   bytes = ( static_cast<size_t>( num_bits ) + 7 ) / 8;
  auto     flits = static_cast<uint32_t>( ( bytes + flit_payload_bytes_ - 1 ) / flit_payload_bytes_ );
  return stacks_[sid].credits_available[ivn] >= flits;
}

void UCIeInterfaceSN::sendUntimedData( Request* req ) {
  out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0,
                "sendUntimedData: dest=%" PRId64 " size_bits=%zu\n",
                req->dest, req->size_in_bits );
  out_.flush();
  if( req->dest == endpoint_id_ ) {
    untimed_recv_queue_.push_back( req );
    return;
  }
  auto* f = new UCIeDataFlit( 0, 0 );
  f->req  = req;
  link_->sendUntimedData( f );
}

Request* UCIeInterfaceSN::recvUntimedData() {
  if( untimed_recv_queue_.empty() )
    return nullptr;
  auto* req = untimed_recv_queue_.front();
  untimed_recv_queue_.pop_front();
  out_.verbose(
    CALL_INFO,
    PRYDWEN_VERBOSE_HIGH,
    0,
    "recvUntimedData: src=%" PRId64 " dest=%" PRId64 " size_bits=%zu; queue_remaining=%zu\n",
    req->src,
    req->dest,
    req->size_in_bits,
    untimed_recv_queue_.size()
  );
  out_.flush();
  return req;
}

// ---------------------------------------------------------------------------
// UCIeAdapterBase hooks
// ---------------------------------------------------------------------------

bool UCIeInterfaceSN::hasPayload( uint32_t sid, uint32_t ivn ) const {
  return !send_queues_[sid][ivn].empty();
}

void UCIeInterfaceSN::frontFlitCost( uint32_t sid, uint32_t ivn, uint32_t& out_flits, uint64_t& out_bytes ) const {
  const auto* req = send_queues_[sid][ivn].front();
  out_bytes       = ( req->size_in_bits + 7 ) / 8;
  out_flits       = static_cast<uint32_t>( ( out_bytes + flit_payload_bytes_ - 1 ) / flit_payload_bytes_ );
  if( out_flits == 0 )
    out_flits = 1;
}

UCIeFlitBase* UCIeInterfaceSN::dequeueAndWrap( uint32_t sid, uint32_t ivn ) {
  auto* req = send_queues_[sid][ivn].front();
  send_queues_[sid][ivn].pop_front();
  auto* f = new UCIeDataFlit( static_cast<int>( ivn ), static_cast<uint8_t>( sid ) );
  f->req  = req;
  return f;
}

void UCIeInterfaceSN::deliverData( UCIeFlitBase* flit, uint32_t sid ) {
  auto* f   = static_cast<UCIeDataFlit*>( flit );
  int   ivn = f->req ? f->req->vn : 0;

  if( ivn < 0 || static_cast<uint32_t>( ivn ) >= stacks_[sid].num_vns ) {
    out_.fatal( CALL_INFO, 1, "Received DATA flit has invalid vn=%" PRId32 " for stack=%" PRIu32 "\n", ivn, sid );
    return;
  }
  auto uivn = static_cast<uint32_t>( ivn );

  stat_bytes_received_->addData( f->req ? ( f->req->size_in_bits + 7 ) / 8 : 0 );

  // Return credits matching what the sender deducted: ceil(size_bytes / flit_payload_bytes).
  // Returning 1 per message regardless of size would slowly drain the credit pool when
  // messages span multiple UCIe payload slots, eventually leaving the sender permanently stuck.
  const uint64_t msg_bytes = f->req ? ( f->req->size_in_bits + 7 ) / 8 : 0;
  const uint32_t flit_cost = msg_bytes == 0
                             ? 1u
                             : static_cast<uint32_t>( ( msg_bytes + flit_payload_bytes_ - 1 ) / flit_payload_bytes_ );

  // Drop the arriving message if the recv queue is at capacity (slow consumer).
  // Credits are still returned so the sender's pipeline keeps flowing; the drop is counted.
  if( recv_queues_[sid][uivn].size() >= stacks_[sid].num_credits ) {
    out_.verbose(
      CALL_INFO,
      PRYDWEN_VERBOSE_LOW,
      0,
      "recv_queue full: dropping flit on stack=%" PRIu32 " inner_vn=%" PRIu32
      " (depth=%zu, capacity=%" PRIu32 "). Consumer clock too slow for link rate.\n",
      sid,
      uivn,
      recv_queues_[sid][uivn].size(),
      stacks_[sid].num_credits
    );
    delete f->req;
    f->req = nullptr;
    dropped_flit_count_++;
    stat_flits_dropped_overflow_->addData( 1 );
    stacks_[sid].credits_to_return[uivn] += flit_cost;
    returnCredits( sid, uivn );
    return;
  }

  recv_queues_[sid][uivn].push_back( f->req );
  f->req = nullptr;
  stacks_[sid].credits_to_return[uivn] += flit_cost;

  int ext_vn = toExtVn( sid, uivn );
  if( notify_receive_ ) {
    bool keep = ( *notify_receive_ )( ext_vn );
    if( !keep )
      notify_receive_ = nullptr;
  }
  returnCredits( sid, uivn );
}

void UCIeInterfaceSN::deliverUntimedData( UCIeFlitBase* flit ) {
  auto* f = static_cast<UCIeDataFlit*>( flit );
  out_.verbose(
    CALL_INFO,
    PRYDWEN_VERBOSE_HIGH,
    0,
    "untimed DATA FLIT: src=%" PRId64 " dest=%" PRId64 " size_bits=%zu; untimed_queue now %zu\n",
    f->req ? f->req->src : -1,
    f->req ? f->req->dest : -1,
    f->req ? f->req->size_in_bits : 0,
    untimed_recv_queue_.size() + 1
  );
  untimed_recv_queue_.push_back( f->req );
  f->req = nullptr;
}
