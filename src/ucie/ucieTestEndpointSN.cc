#include "ucieTestEndpointSN.h"
#include "ucieInterfaceSN.h"
#include <cinttypes>

using namespace UCIe;
using namespace SST;

UCIeTestEndpointSN::UCIeTestEndpointSN( ComponentId_t id, Params& params )
  : SST::Component( id )
  , out_( getName() + ": ", 5, 0, Output::STDOUT )
  , next_send_vn_( 0 )
  , send_done_( false )
  , recv_done_( false ) {
  uint32_t verbose = params.find<uint32_t>( "verbose", PRYDWEN_VERBOSE_MED );
  out_             = SST::Output( getName() + ": ", verbose, 0, Output::STDOUT );

  my_id_                = params.find<int64_t>( "id", 0 );
  remote_id_            = params.find<int64_t>( "remote_id", 1 );
  num_messages_         = params.find<uint32_t>( "num_messages", 10 );
  msg_size_bytes_       = params.find<uint32_t>( "msg_size", 64 );
  num_total_vns_        = params.find<uint32_t>( "num_total_vns", 1 );
  expect_overflow_drops_ = params.find<uint32_t>( "expect_overflow_drops", 2 );
  is_primary_            = params.find<bool>( "primary", true );

  if( num_total_vns_ < 1 )
    num_total_vns_ = 1;

  msgs_sent_.assign( num_total_vns_, 0 );
  msgs_received_.assign( num_total_vns_, 0 );

  auto send_interval = params.find<std::string>( "send_interval", "10ns" );
  registerClock( send_interval, new Clock::Handler2<UCIeTestEndpointSN, &UCIeTestEndpointSN::clockTick>( this ) );

  auto recv_interval = params.find<std::string>( "recv_interval", "" );
  if( recv_interval.empty() )
    recv_interval = send_interval;
  registerClock( recv_interval, new Clock::Handler2<UCIeTestEndpointSN, &UCIeTestEndpointSN::recvClockTick>( this ) );

  iface_ =
    loadUserSubComponent<Interfaces::SimpleNetwork>( "iface", ComponentInfo::SHARE_NONE, static_cast<int>( num_total_vns_ ) );
  if( !iface_ ) {
    out_.fatal( CALL_INFO, -1, "UCIeTestEndpointSN requires a SimpleNetwork SubComponent in slot 'iface'\n" );
  }

  iface_->setNotifyOnReceive( new Interfaces::SimpleNetwork::Handler2<UCIeTestEndpointSN, &UCIeTestEndpointSN::onReceive>( this ) );
  iface_->setNotifyOnSend( new Interfaces::SimpleNetwork::Handler2<UCIeTestEndpointSN, &UCIeTestEndpointSN::onSendReady>( this ) );

  if( is_primary_ ) {
    registerAsPrimaryComponent();
    primaryComponentDoNotEndSim();
  }

  out_.verbose(
    CALL_INFO,
    PRYDWEN_VERBOSE_MIN,
    0,
    "UCIeTestEndpointSN: id=%" PRId64 " remote=%" PRId64 " total_vns=%" PRIu32 " msgs/vn=%" PRIu32 " size=%" PRIu32
    "B send_interval=%s recv_interval=%s\n",
    my_id_,
    remote_id_,
    num_total_vns_,
    num_messages_,
    msg_size_bytes_,
    send_interval.c_str(),
    recv_interval.c_str()
  );
}

void UCIeTestEndpointSN::init( unsigned int phase ) {
  out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "init phase=%u network_initialized=%s\n", phase, iface_->isNetworkInitialized() ? "yes" : "no" );
  iface_->init( phase );
  out_.verbose(
    CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "init phase=%u done; network_initialized=%s\n", phase, iface_->isNetworkInitialized() ? "yes" : "no"
  );
  out_.flush();
}

void UCIeTestEndpointSN::setup() {
  out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "setup()\n" );
  out_.flush();
  iface_->setup();
  out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "setup() done\n" );
  out_.flush();
}

void UCIeTestEndpointSN::finish() {
  iface_->finish();
  uint32_t total_sent = 0, total_recv = 0;
  for( uint32_t vn = 0; vn < num_total_vns_; vn++ ) {
    total_sent += msgs_sent_[vn];
    total_recv += msgs_received_[vn];
    out_.verbose(
      CALL_INFO, PRYDWEN_VERBOSE_MIN, 0, "  vn=%" PRIu32 ": sent=%" PRIu32 " received=%" PRIu32 "\n", vn, msgs_sent_[vn], msgs_received_[vn]
    );
  }
  out_.output(
    "UCIeTestEndpointSN %" PRId64 ": total_sent=%" PRIu32 " total_received=%" PRIu32 "\n", my_id_, total_sent, total_recv
  );

  // Query drop count from the underlying ucieInterfaceSN for sweep-test validation.
  uint64_t drops = 0;
  if( auto* sn = dynamic_cast<SST::Prydwen::UCIe::UCIeInterfaceSN*>( iface_ ) ) {
    drops = sn->getDroppedFlitCount();
  }
  out_.output( "UCIeTestEndpointSN %" PRId64 ": overflow_drops=%" PRIu64 "\n", my_id_, drops );

  if( expect_overflow_drops_ == 0 && drops > 0 ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "SWEEP_FAIL: expected no overflow drops but %" PRIu64 " occurred on endpoint %" PRId64 "\n",
      drops,
      my_id_
    );
  } else if( expect_overflow_drops_ == 1 && drops == 0 ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "SWEEP_FAIL: expected overflow drops but none occurred on endpoint %" PRId64 " "
      "(recv clock may be fast enough to keep up with the link)\n",
      my_id_
    );
  } else if( expect_overflow_drops_ == 1 ) {
    out_.output( "SWEEP_PASS: overflow drops confirmed on endpoint %" PRId64 " (%" PRIu64 " drops)\n", my_id_, drops );
  }
}

bool UCIeTestEndpointSN::clockTick( Cycle_t /*cycle*/ ) {
  // Send one message on the next VN in rotation (round-robin across VNs)
  if( iface_->isNetworkInitialized() ) {
    for( uint32_t attempts = 0; attempts < num_total_vns_; attempts++ ) {
      uint32_t vn   = next_send_vn_;
      next_send_vn_ = ( next_send_vn_ + 1 ) % num_total_vns_;

      if( msgs_sent_[vn] >= num_messages_ )
        continue;

      auto* req         = new Interfaces::SimpleNetwork::Request();
      req->dest         = static_cast<Interfaces::SimpleNetwork::nid_t>( remote_id_ );
      req->src          = static_cast<Interfaces::SimpleNetwork::nid_t>( my_id_ );
      req->size_in_bits = static_cast<uint64_t>( msg_size_bytes_ ) * 8;
      req->head         = true;
      req->tail         = true;

      if( iface_->send( req, static_cast<int>( vn ) ) ) {
        out_.verbose(
          CALL_INFO,
          PRYDWEN_VERBOSE_LOW,
          0,
          "Sent msg %" PRIu32 " on vn=%" PRIu32 " to %" PRId64 " (%" PRIu32 "B)\n",
          msgs_sent_[vn] + 1,
          vn,
          remote_id_,
          msg_size_bytes_
        );
        msgs_sent_[vn]++;
      } else {
        out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "send() returned false on vn=%" PRIu32 " (credit stall or queue full)\n", vn );
        delete req;
      }
      break;  // one send per clock tick
    }
  }

  // Check whether all sends are done
  bool all_sent = true;
  for( uint32_t vn = 0; vn < num_total_vns_; vn++ ) {
    if( msgs_sent_[vn] < num_messages_ ) {
      all_sent = false;
      break;
    }
  }
  if( all_sent && !send_done_ ) {
    send_done_ = true;
    checkDone();
    return true;  // unregister send clock
  }
  return false;
}

bool UCIeTestEndpointSN::recvClockTick( Cycle_t /*cycle*/ ) {
  // Drain-all model: empty the adapter recv queue on every tick regardless of depth.
  //
  // The UCIe link is fully pipelined — FLITs arrive back-to-back at link rate, one
  // every ser_delay_ns.  The ucieInterfaceSN recv queue (depth = credits_per_vn,
  // typically 32) absorbs bursts between ticks; this loop empties it in one shot.
  //
  // Safe recv_interval upper bound:  credits_per_vn * ser_delay_ns
  // If recv_interval exceeds this, the queue fills and arriving FLITs are dropped
  // (counted in the flits_dropped_overflow statistic on ucieInterfaceSN).
  // See docs/ucie_bw_reference.xlsx for per-configuration thresholds.
  for( uint32_t vn = 0; vn < num_total_vns_; vn++ ) {
    while( iface_->requestToReceive( static_cast<int>( vn ) ) ) {
      auto* req = iface_->recv( static_cast<int>( vn ) );
      if( req ) {
        out_.verbose(
          CALL_INFO, PRYDWEN_VERBOSE_LOW, 0, "Received on vn=%" PRIu32 ": src=%" PRId64 " size=%zu b\n", vn, req->src, req->size_in_bits
        );
        msgs_received_[vn]++;
        delete req;
      }
    }
  }

  // Done receiving when all expected messages have arrived
  bool all_recv = true;
  for( uint32_t vn = 0; vn < num_total_vns_; vn++ ) {
    if( msgs_received_[vn] < num_messages_ ) {
      all_recv = false;
      break;
    }
  }
  if( all_recv && !recv_done_ ) {
    recv_done_ = true;
    checkDone();
    return true;  // unregister recv clock
  }
  return false;
}

void UCIeTestEndpointSN::checkDone() {
  if( is_primary_ && send_done_ && recv_done_ ) {
    primaryComponentOKToEndSim();
  }
}

bool UCIeTestEndpointSN::onReceive( int vn ) {
  out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "onReceive callback vn=%d\n", vn );
  return true;  // drain happens on next recv clock tick
}

bool UCIeTestEndpointSN::onSendReady( int vn ) {
  out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "onSendReady callback vn=%d\n", vn );
  return true;
}
