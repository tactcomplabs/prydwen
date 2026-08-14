#pragma once
// All method implementations are inline in this header because UCIeAdapterBase
// is a class template; the compiler must see the full implementation at each
// instantiation point (UCIeInterfaceSN and UCIePhysChannel).

#include "PhysChannelAPI.h"
#include "sst_tclconfig.h"
#include "ucieFlit.h"
#include <cinttypes>
#include <cmath>
#include <deque>
#include <sstream>
#include <string>
#include <vector>

namespace SST::Prydwen::UCIe {

// ---------------------------------------------------------------------------
// StackProtocolState — per-stack protocol state, without payload queues.
//
// Tracks credit counters, handshake flags, and bandwidth-limit negotiation
// for one UCIe protocol stack. The payload send/receive queues are owned by
// the derived class so they can hold the typed payload appropriate for each
// interface (Request* for SimpleNetwork, SST::Event* for PhysChannelAPI).
// ---------------------------------------------------------------------------
struct StackProtocolState {
  int      stack_id;
  uint32_t num_vns;
  uint32_t num_credits;  // receive-buffer credits per VN, advertised to remote

  std::vector<uint32_t> credits_available;  // send credits granted by remote
  std::vector<uint32_t> credits_to_return;  // received FLITs pending ACK

  uint32_t last_vn_sent;  // last inner VN that sent (round-robin within stack)

  // Bandwidth-limit negotiation (UCIe spec §3.1, Enhanced_Multi_Protocol_Enable)
  bool local_bw_limit;
  bool remote_bw_limit;
  bool effective_bw_limit;

  // Handshake state
  bool remote_init_received;
  bool agree_received;
  bool enabled;

  // Effective VN count after negotiation: min(local num_vns, remote num_vns)
  uint32_t effective_num_vns;

  StackProtocolState( int sid, uint32_t nvns, uint32_t creds, bool bw_lim, bool ena = true )
    : stack_id( sid ), num_vns( nvns ), num_credits( creds ), credits_available( nvns, 0 ),
      credits_to_return( nvns, 0 ), last_vn_sent( 0 ), local_bw_limit( bw_lim ),
      remote_bw_limit( false ), effective_bw_limit( bw_lim ), remote_init_received( false ),
      agree_received( false ), enabled( ena ), effective_num_vns( nvns ) {}
};

// ---------------------------------------------------------------------------
// UCIeAdapterBase<SSTBase> — shared UCIe adapter-layer machinery.
//
// Implements the full UCIe wire protocol — FLIT serialization, credit-based
// flow control, and the three-phase Init/Agree link handshake — independently
// of the payload type used by the upper SST interface.
//
// SSTBase is the SST SubComponent interface this adapter exposes:
//   SST::Interfaces::SimpleNetwork  →  UCIeInterfaceSN
//   SST::Prydwen::PhysChannelAPI    →  UCIePhysChannel
//
// Derived classes supply five pure virtual hooks (see the "Pure virtual hooks"
// section below) that bind the shared machinery to their concrete payload
// type. Everything else — parameter parsing, physical-layer validation, VN
// mapping, link handshake, credit accounting, multi-stack arbitration, and
// statistics — is implemented once here.
//
// Usage: inherit as
//   class MyConcrete : public UCIeAdapterBase<MySST Base> { ... }
// Then implement the five hooks and the public interface methods required by
// SSTBase (send, recv, spaceToSend, …).  ELI macros remain in the concrete
// class.  See ucieInterfaceSN.h / uciePhysChannel.h for working examples.
// ---------------------------------------------------------------------------
template<typename SSTBase>
class UCIeAdapterBase : public SSTBase {
public:
  using HandlerBase = typename SSTBase::HandlerBase;

  UCIeAdapterBase( SST::ComponentId_t id, SST::Params& params, int num_vns );
  ~UCIeAdapterBase() override = default;

  // Shared SSTBase overrides — same logic regardless of payload type
  bool                     isNetworkInitialized() const override { return initialized_; }
  const SST::UnitAlgebra&  getLinkBW() const override { return link_bw_; }
  void setNotifyOnReceive( HandlerBase* h ) override { notify_receive_ = h; }
  void setNotifyOnSend( HandlerBase* h ) override { notify_send_ = h; }

  void init( unsigned int phase ) override;
  void complete( unsigned int phase ) override;
  void setup() override;
  void finish() override;

protected:
  // -------------------------------------------------------------------------
  // Pure virtual hooks — each derived class implements these five methods.
  //
  // They are the only points where payload-type knowledge is required.
  // All hooks have access to the protected members below (stacks_, stats,
  // flit_payload_bytes_, notify_receive_, toExtVn(), returnCredits(), …)
  // so they can update statistics and fire callbacks directly.
  // -------------------------------------------------------------------------

  // True when send_queue[sid][ivn] is non-empty.
  virtual bool hasPayload( uint32_t sid, uint32_t ivn ) const = 0;

  // Fill out_flits (credit cost) and out_bytes (value for stat_bytes_sent_)
  // for the front item in send_queue[sid][ivn]. Called before dequeueAndWrap.
  virtual void frontFlitCost(
    uint32_t sid, uint32_t ivn, uint32_t& out_flits, uint64_t& out_bytes
  ) const = 0;

  // Pop the front item from send_queue[sid][ivn], wrap it in the appropriate
  // DATA FLIT subclass, and return it. Caller (base) takes ownership and
  // sends it over the wire.
  virtual UCIeFlitBase* dequeueAndWrap( uint32_t sid, uint32_t ivn ) = 0;

  // A timed DATA FLIT arrived on stack sid. The base has already validated sid
  // and incremented stat_flits_received_. The hook must:
  //   1. Cast flit to the correct subtype and extract inner VN and payload.
  //   2. Validate ivn; call out_.fatal() on error.
  //   3. Update stat_bytes_received_.
  //   4. Push payload to recv_queue[sid][ivn] and null the flit's pointer.
  //   5. Increment stacks_[sid].credits_to_return[ivn].
  //   6. Check recv-queue overflow (fatal if depth > num_credits).
  //   7. Fire notify_receive_ if set (clear it if handler returns false).
  //   8. Call returnCredits(sid, ivn).
  // The base deletes the flit after this call returns.
  virtual void deliverData( UCIeFlitBase* flit, uint32_t sid ) = 0;

  // An untimed DATA FLIT arrived during init() or complete(). The hook must
  // extract the payload, push it to the typed untimed receive queue, and null
  // the flit's owned pointer. The base deletes the flit after this call.
  virtual void deliverUntimedData( UCIeFlitBase* flit ) = 0;

  // -------------------------------------------------------------------------
  // Helpers available to derived classes
  // -------------------------------------------------------------------------

  // Reverse mapping: (stack_id, inner_vn) → external VN index
  int  toExtVn( uint32_t sid, uint32_t ivn ) const;

  // Enqueue credit-return FLITs for (stack sid, inner VN ivn) on the
  // reverse path, staggered by credit_ser_delay_ps_.
  void returnCredits( uint32_t sid, uint32_t ivn );

  // Top-level send dispatcher. Derived classes call this after pushing a
  // payload onto a send queue.
  void trySend();

  // -------------------------------------------------------------------------
  // Shared member state — protected so hook implementations can read/write
  // -------------------------------------------------------------------------

  SST::Output       out_;
  SST::Link*        link_;
  SST::UnitAlgebra  link_bw_;
  SST::TimeConverter tc_ps_;

  int64_t  endpoint_id_;
  int64_t  remote_id_;
  uint32_t num_stacks_;
  uint32_t num_vns_;

  // Physical-layer parameters (set from SST params, validated at construction)
  int      flit_format_;
  uint32_t flit_total_bytes_;
  uint32_t flit_payload_bytes_;
  uint32_t num_modules_;
  uint32_t num_lanes_;
  uint32_t lane_speed_gts_;

  // Serialization-pipeline timing
  SST::SimTime_t ser_delay_ps_;
  SST::SimTime_t credit_ser_delay_ps_;
  SST::SimTime_t next_send_time_ps_;
  SST::SimTime_t next_credit_send_time_ps_;

  // Flat VN mapping tables (indexed by external VN)
  std::vector<uint32_t>         ext_vn_to_stack_;
  std::vector<uint32_t>         ext_vn_to_inner_vn_;
  std::vector<std::vector<int>> inner_to_ext_vn_;  // [stack_id][inner_vn] → ext_vn

  // Per-stack protocol state (credit counters, handshake flags, BW limits).
  // Payload queues are in the derived class.
  std::vector<StackProtocolState> stacks_;

  // Multi-stack arbitration state
  uint32_t round_robin_idx_;
  int      last_sent_stack_;  // -1 sentinel: no FLIT sent yet

  // Link-level initialization state
  uint32_t remote_num_stacks_;
  uint32_t effective_num_stacks_;
  bool     link_init_received_;
  bool     link_agreed_;
  bool     initialized_;

  HandlerBase* notify_receive_;
  HandlerBase* notify_send_;

  SST::Statistics::Statistic<uint64_t>* stat_flits_sent_;
  SST::Statistics::Statistic<uint64_t>* stat_flits_received_;
  SST::Statistics::Statistic<uint64_t>* stat_bytes_sent_;
  SST::Statistics::Statistic<uint64_t>* stat_bytes_received_;
  SST::Statistics::Statistic<uint64_t>* stat_credit_stalls_;
  SST::Statistics::Statistic<uint64_t>* stat_nop_flits_sent_;

private:
  static std::vector<int>      parseIntList( const std::string& s, int default_val );
  static std::vector<uint32_t> parseUint32List( const std::string& s, uint32_t default_val );

  void buildVnMapping();
  bool tryFlitFromStack( uint32_t sid );
  bool hasWork( uint32_t sid ) const;
  void sendNop( uint32_t sid );
  bool trySendOnce();
  void handleIncoming( SST::Event* ev );
  void checkInitComplete();
};

// ===========================================================================
// Inline method implementations
// (In a class template, definitions must be visible at each instantiation
// point, so they live in this header rather than a separate .cc file.)
// ===========================================================================

// ---------------------------------------------------------------------------
// Helpers — parse comma-separated value strings
// ---------------------------------------------------------------------------

template<typename SSTBase>
std::vector<int> UCIeAdapterBase<SSTBase>::parseIntList( const std::string& s, int default_val ) {
  std::vector<int>   result;
  std::istringstream ss( s );
  std::string        tok;
  while( std::getline( ss, tok, ',' ) ) {
    auto first = tok.find_first_not_of( " \t" );
    if( first == std::string::npos )
      continue;
    tok = tok.substr( first, tok.find_last_not_of( " \t" ) - first + 1 );
    try {
      result.push_back( std::stoi( tok ) );
    } catch( ... ) {
      result.push_back( default_val );
    }
  }
  if( result.empty() )
    result.push_back( default_val );
  return result;
}

template<typename SSTBase>
std::vector<uint32_t>
UCIeAdapterBase<SSTBase>::parseUint32List( const std::string& s, uint32_t default_val ) {
  auto                  iv = parseIntList( s, static_cast<int>( default_val ) );
  std::vector<uint32_t> rv;
  rv.reserve( iv.size() );
  for( int v : iv )
    rv.push_back( static_cast<uint32_t>( v < 0 ? 0 : v ) );
  return rv;
}

// ---------------------------------------------------------------------------
// VN mapping — build flat external-VN ↔ (stack, inner_vn) tables
// ---------------------------------------------------------------------------

template<typename SSTBase>
void UCIeAdapterBase<SSTBase>::buildVnMapping() {
  ext_vn_to_stack_.resize( num_vns_ );
  ext_vn_to_inner_vn_.resize( num_vns_ );
  inner_to_ext_vn_.resize( num_stacks_ );

  uint32_t ext = 0;
  for( uint32_t sid = 0; sid < num_stacks_; sid++ ) {
    inner_to_ext_vn_[sid].resize( stacks_[sid].num_vns );
    for( uint32_t ivn = 0; ivn < stacks_[sid].num_vns; ivn++, ext++ ) {
      ext_vn_to_stack_[ext]      = sid;
      ext_vn_to_inner_vn_[ext]   = ivn;
      inner_to_ext_vn_[sid][ivn] = static_cast<int>( ext );
    }
  }
}

template<typename SSTBase>
int UCIeAdapterBase<SSTBase>::toExtVn( uint32_t sid, uint32_t ivn ) const {
  return inner_to_ext_vn_[sid][ivn];
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

template<typename SSTBase>
UCIeAdapterBase<SSTBase>::UCIeAdapterBase( SST::ComponentId_t id, SST::Params& params, int num_vns )
  : SSTBase( id ), out_( this->getName() + ": ", 5, 0, SST::Output::STDOUT ), remote_id_( -1 ),
    num_vns_( static_cast<uint32_t>( num_vns ) ), num_lanes_( 0 ), lane_speed_gts_( 0 ),
    next_send_time_ps_( 0 ), next_credit_send_time_ps_( 0 ), round_robin_idx_( 0 ),
    last_sent_stack_( -1 ), remote_num_stacks_( 0 ), effective_num_stacks_( 0 ),
    link_init_received_( false ), link_agreed_( false ), initialized_( false ),
    notify_receive_( nullptr ), notify_send_( nullptr ) {

  auto verbose = params.find<uint32_t>( "verbose", 5 );
  out_         = SST::Output( this->getName() + ": ", verbose, 0, SST::Output::STDOUT );

  endpoint_id_ = params.find<int64_t>( "endpoint_id", 0 );
  num_stacks_  = params.find<uint32_t>( "num_stacks", 1 );

  if( num_stacks_ < 1 || num_stacks_ > 2 ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "num_stacks=%" PRIu32 " is invalid. UCIe supports 1 or 2 stacks per physical link "
      "(UCIe spec §3.1: Multi_Protocol_Enable enables exactly two stacks).\n",
      num_stacks_
    );
  }

  effective_num_stacks_ = num_stacks_;

  auto mpm            = params.find<std::string>( "multi_protocol_mode", "enhanced" );
  bool is_static_mode = false;
  if( mpm == "static" ) {
    if( num_stacks_ != 2 ) {
      out_.fatal(
        CALL_INFO,
        -1,
        "multi_protocol_mode=\"static\" requires num_stacks=2 "
        "(Multi_Protocol_Enable is only defined for two stacks, UCIe spec §3.1)\n"
      );
    }
    is_static_mode = true;
  } else if( mpm == "enhanced" || mpm == "Enhanced" ) {
    is_static_mode = false;
  } else {
    out_.fatal(
      CALL_INFO,
      -1,
      "multi_protocol_mode=\"%s\" is not valid. "
      "Use \"static\" (Multi_Protocol_Enable) or \"enhanced\" (Enhanced_Multi_Protocol_Enable)\n",
      mpm.c_str()
    );
  }

  auto vns_str      = params.find<std::string>( "num_vns_per_stack", "1" );
  auto credits_str  = params.find<std::string>( "credits_per_vn", "32" );
  auto bw_limit_str = params.find<std::string>( "bw_limit_per_stack", "0" );

  auto vns_list      = parseUint32List( vns_str, 1 );
  auto credits_list  = parseUint32List( credits_str, 32 );
  auto bw_limit_list = parseIntList( bw_limit_str, 0 );

  vns_list.resize( num_stacks_, vns_list.empty() ? 1u : vns_list.back() );
  credits_list.resize( num_stacks_, credits_list.empty() ? 32u : credits_list.back() );
  bw_limit_list.resize( num_stacks_, bw_limit_list.empty() ? 0 : bw_limit_list.back() );

  uint32_t total_vns = 0;
  for( uint32_t v : vns_list )
    total_vns += v;
  if( total_vns != num_vns_ ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "num_vns_per_stack sums to %" PRIu32 " but parent requested %" PRIu32 " VNs. "
      "Set num_vns_per_stack to a comma-separated list that sums to the num_vns "
      "passed when loading this SubComponent.\n",
      total_vns,
      num_vns_
    );
  }

  stacks_.reserve( num_stacks_ );
  for( uint32_t sid = 0; sid < num_stacks_; sid++ ) {
    bool bw_lim = is_static_mode ? true : ( bw_limit_list[sid] != 0 );
    stacks_.emplace_back( static_cast<int>( sid ), vns_list[sid], credits_list[sid], bw_lim, true );
  }
  buildVnMapping();

  num_modules_                                    = params.find<uint32_t>( "num_modules", 1 );
  static constexpr uint32_t VALID_MODULE_COUNTS[] = { 1, 2, 4 };
  bool                      modules_ok            = false;
  for( auto v : VALID_MODULE_COUNTS )
    modules_ok |= ( num_modules_ == v );
  if( !modules_ok ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "num_modules=%" PRIu32 " is not valid. UCIe spec allows 1, 2, or 4 bonded modules.\n",
      num_modules_
    );
  }

  num_lanes_      = params.find<uint32_t>( "num_lanes", 16 );
  lane_speed_gts_ = params.find<uint32_t>( "lane_speed_gts", 32 );

  static constexpr uint32_t VALID_LANE_COUNTS[] = { 8, 16, 32, 64 };
  bool                      lanes_ok            = false;
  for( auto v : VALID_LANE_COUNTS )
    lanes_ok |= ( num_lanes_ == v );
  if( !lanes_ok ) {
    out_.fatal( CALL_INFO, -1, "num_lanes=%" PRIu32 " is not valid. Valid: 8, 16, 32, 64\n", num_lanes_ );
  }

  static constexpr uint32_t VALID_LANE_SPEEDS[] = { 4, 8, 12, 16, 24, 32, 48, 64 };
  bool                      speed_ok            = false;
  for( auto v : VALID_LANE_SPEEDS )
    speed_ok |= ( lane_speed_gts_ == v );
  if( !speed_ok ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "lane_speed_gts=%" PRIu32 " GT/s is not valid. "
      "Valid (GT/s): 4,8,12,16 (UCIe 1.0)  24,32 (UCIe 2.0)  48,64 (UCIe 3.0)\n",
      lane_speed_gts_
    );
  }

  flit_format_ = params.find<int>( "flit_format", FLIT_FORMAT_DEFAULT );
  if( flit_format_ < FLIT_FORMAT_MIN || flit_format_ > FLIT_FORMAT_MAX ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "flit_format=%" PRId32 " out of range [%" PRId32 ",%" PRId32 "]\n",
      flit_format_,
      FLIT_FORMAT_MIN,
      FLIT_FORMAT_MAX
    );
  }
  flit_total_bytes_   = FLIT_FORMATS[flit_format_].total_bytes;
  flit_payload_bytes_ = FLIT_FORMATS[flit_format_].payload_bytes;

  if( flit_format_ == 2 && lane_speed_gts_ > 32 ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "flit_format=2 (68B) is incompatible with lane_speed_gts=%" PRIu32 " GT/s. "
      "UCIe spec Table 3-7: 68B flit format is Not Supported at speeds > 32 GT/s.\n",
      lane_speed_gts_
    );
  }
  if( flit_format_ == 1 && num_stacks_ > 1 ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "flit_format=1 (Raw) is incompatible with num_stacks=%" PRIu32 ". "
      "UCIe spec §3.1: Raw Format and Multi_Protocol_Enable are mutually exclusive.\n",
      num_stacks_
    );
  }

  double bw_gbps       = num_modules_ * num_lanes_ * lane_speed_gts_;
  link_bw_             = SST::UnitAlgebra( std::to_string( static_cast<uint64_t>( bw_gbps ) ) + "GB/s" );
  // Compute serialization delays in picoseconds so high-BW links (> 1 Gbps/lane)
  // retain sub-nanosecond precision. SST's default timebase is 1 ps.
  ser_delay_ps_        = static_cast<SST::SimTime_t>( std::ceil( flit_total_bytes_ * 8.0 / bw_gbps * 1000.0 ) );
  credit_ser_delay_ps_ = static_cast<SST::SimTime_t>( std::ceil( 8.0 * 8.0 / bw_gbps * 1000.0 ) );
  tc_ps_               = this->getTimeConverter( "1ps" );

  auto latency   = params.find<std::string>( "link_latency", "2ns" );
  auto port_name = params.find<std::string>( "port_name", "ucie_link" );
  link_          = this->configureLink(
    port_name,
    latency,
    new SST::Event::Handler2<UCIeAdapterBase<SSTBase>, &UCIeAdapterBase<SSTBase>::handleIncoming>( this )
  );
  if( !link_ ) {
    out_.fatal( CALL_INFO, -1, "UCIeAdapterBase requires a connected '%s' port.\n", port_name.c_str() );
  }

  stat_flits_sent_     = this->template registerStatistic<uint64_t>( "flits_sent" );
  stat_flits_received_ = this->template registerStatistic<uint64_t>( "flits_received" );
  stat_bytes_sent_     = this->template registerStatistic<uint64_t>( "bytes_sent" );
  stat_bytes_received_ = this->template registerStatistic<uint64_t>( "bytes_received" );
  stat_credit_stalls_  = this->template registerStatistic<uint64_t>( "credit_stalls" );
  stat_nop_flits_sent_ = this->template registerStatistic<uint64_t>( "nop_flits_sent" );

  out_.verbose(
    CALL_INFO,
    PRYDWEN_VERBOSE_MIN,
    0,
    "%s: id=%" PRId64 " stacks=%" PRIu32 " mode=%s total_vns=%" PRIu32
    " format=%" PRId32 "(%s) modules=%" PRIu32 " lanes=%" PRIu32
    " speed=%" PRIu32 "GT/s bw=%s ser=%" PRIu64 "ps port=%s\n",
    this->getName().c_str(),
    endpoint_id_,
    num_stacks_,
    is_static_mode ? "static(Multi_Protocol_Enable)" : "enhanced(Enhanced_Multi_Protocol_Enable)",
    num_vns_,
    flit_format_,
    FLIT_FORMATS[flit_format_].name,
    num_modules_,
    num_lanes_,
    lane_speed_gts_,
    link_bw_.toStringBestSI().c_str(),
    static_cast<uint64_t>( ser_delay_ps_ ),
    port_name.c_str()
  );
  for( uint32_t sid = 0; sid < num_stacks_; sid++ ) {
    out_.verbose(
      CALL_INFO,
      PRYDWEN_VERBOSE_MIN,
      0,
      "  stack[%" PRIu32 "]: num_vns=%" PRIu32 " credits/vn=%" PRIu32 " local_bw_limit=%" PRId32 "\n",
      sid,
      stacks_[sid].num_vns,
      stacks_[sid].num_credits,
      stacks_[sid].local_bw_limit ? 1 : 0
    );
  }
}

// ---------------------------------------------------------------------------
// SST lifecycle — init()
// ---------------------------------------------------------------------------

template<typename SSTBase>
void UCIeAdapterBase<SSTBase>::init( unsigned int phase ) {
  out_.verbose(
    CALL_INFO,
    PRYDWEN_VERBOSE_HIGH,
    0,
    "init phase=%u initialized=%s link_init_rx=%s link_agreed=%s\n",
    phase,
    initialized_ ? "yes" : "no",
    link_init_received_ ? "yes" : "no",
    link_agreed_ ? "yes" : "no"
  );

  // Drain FLITs sent by the remote in the previous phase.
  SST::Event* ev;
  while( ( ev = link_->recvUntimedData() ) != nullptr ) {
    auto* base = dynamic_cast<UCIeFlitBase*>( ev );
    if( !base ) {
      delete ev;
      continue;
    }

    switch( base->type ) {

    case UCIeFlitBase::Type::LINK_INIT: {
      auto* f    = static_cast<UCIeLinkInitFlit*>( base );
      remote_id_ = f->sender_id;

      if( link_init_received_ )
        break;

      remote_num_stacks_    = f->num_stacks;
      effective_num_stacks_ = std::min( num_stacks_, remote_num_stacks_ );

      if( f->flit_format != flit_format_ ) {
        out_.fatal(
          CALL_INFO,
          -1,
          "UCIe link config mismatch: local flit_format=%" PRId32 " remote flit_format=%" PRId32
          ". Both endpoints must use the same FLIT format.\n",
          flit_format_,
          f->flit_format
        );
      }
      if( f->num_lanes != num_lanes_ ) {
        out_.fatal(
          CALL_INFO,
          -1,
          "UCIe link config mismatch: local num_lanes=%" PRIu32 " remote num_lanes=%" PRIu32 ".\n",
          num_lanes_,
          f->num_lanes
        );
      }
      if( f->lane_speed_gts != lane_speed_gts_ ) {
        out_.fatal(
          CALL_INFO,
          -1,
          "UCIe link config mismatch: local lane_speed=%" PRIu32 " remote lane_speed=%" PRIu32 " GT/s.\n",
          lane_speed_gts_,
          f->lane_speed_gts
        );
      }
      if( f->num_modules != num_modules_ ) {
        out_.fatal(
          CALL_INFO,
          -1,
          "UCIe link config mismatch: local num_modules=%" PRIu32 " remote num_modules=%" PRIu32 ".\n",
          num_modules_,
          f->num_modules
        );
      }

      for( uint32_t sid = effective_num_stacks_; sid < num_stacks_; sid++ ) {
        stacks_[sid].enabled = false;
        out_.verbose(
          CALL_INFO,
          PRYDWEN_VERBOSE_MIN,
          0,
          "stack %" PRIu32 " disabled (local=%" PRIu32 " remote=%" PRIu32 " effective=%" PRIu32 ")\n",
          sid,
          num_stacks_,
          remote_num_stacks_,
          effective_num_stacks_
        );
      }

      link_init_received_ = true;
      out_.verbose(
        CALL_INFO,
        PRYDWEN_VERBOSE_MIN,
        0,
        "UCIe link-level INIT received: remote_id=%" PRId64 " remote_stacks=%" PRIu32
        " effective_stacks=%" PRIu32 "\n",
        remote_id_,
        remote_num_stacks_,
        effective_num_stacks_
      );
      break;
    }

    case UCIeFlitBase::Type::STACK_INIT: {
      auto*    f   = static_cast<UCIeStackInitFlit*>( base );
      uint32_t sid = f->stack_id;

      if( sid >= num_stacks_ ) {
        out_.fatal(
          CALL_INFO, 1, "per-stack INIT for unknown stack %" PRIu32 " (have %" PRIu32 ")\n", sid, num_stacks_
        );
      }
      if( link_init_received_ && sid >= effective_num_stacks_ )
        break;

      if( !stacks_[sid].remote_init_received ) {
        uint32_t eff_nvns              = std::min( stacks_[sid].num_vns, f->num_vns );
        stacks_[sid].effective_num_vns = eff_nvns;
        for( uint32_t ivn = 0; ivn < eff_nvns; ivn++ )
          stacks_[sid].credits_available[ivn] = f->credits_per_vn;

        stacks_[sid].remote_bw_limit    = ( f->bw_limit != 0 );
        stacks_[sid].effective_bw_limit = stacks_[sid].local_bw_limit || stacks_[sid].remote_bw_limit;

        stacks_[sid].remote_init_received = true;
        out_.verbose(
          CALL_INFO,
          PRYDWEN_VERBOSE_MIN,
          0,
          "UCIe stack INIT received: stack=%" PRIu32 " remote_vns=%" PRIu32
          " credits/vn=%" PRIu32 " effective_bw_limit=%" PRId32 "\n",
          sid,
          f->num_vns,
          f->credits_per_vn,
          stacks_[sid].effective_bw_limit ? 1 : 0
        );
      }
      break;
    }

    case UCIeFlitBase::Type::LINK_AGREE: {
      auto* f = static_cast<UCIeLinkAgreeFlit*>( base );

      if( link_agreed_ )
        break;

      uint32_t remote_eff = f->effective_num_stacks;
      if( remote_eff != effective_num_stacks_ ) {
        out_.fatal(
          CALL_INFO,
          1,
          "link-level num_stacks agreement mismatch: "
          "local_effective=%" PRIu32 " remote_agreed=%" PRIu32 "\n",
          effective_num_stacks_,
          remote_eff
        );
      }
      link_agreed_ = true;
      out_.verbose(
        CALL_INFO, PRYDWEN_VERBOSE_MIN, 0, "UCIe link-level AGREE received: effective_num_stacks=%" PRIu32 "\n", effective_num_stacks_
      );
      checkInitComplete();
      break;
    }

    case UCIeFlitBase::Type::STACK_AGREE: {
      auto*    f   = static_cast<UCIeStackAgreeFlit*>( base );
      uint32_t sid = f->stack_id;

      if( sid >= num_stacks_ ) {
        out_.fatal( CALL_INFO, 1, "per-stack AGREE for unknown stack %" PRIu32 "\n", sid );
      }
      if( sid >= effective_num_stacks_ )
        break;

      if( !stacks_[sid].agree_received ) {
        bool remote_bwl = ( f->effective_bw_limit != 0 );
        if( remote_bwl != stacks_[sid].effective_bw_limit ) {
          out_.fatal(
            CALL_INFO,
            1,
            "stack %" PRIu32 " bw_limit agreement mismatch: "
            "local_effective=%" PRId32 " remote_agreed=%" PRId32 "\n",
            sid,
            stacks_[sid].effective_bw_limit ? 1 : 0,
            remote_bwl ? 1 : 0
          );
        }
        stacks_[sid].agree_received = true;
        out_.verbose(
          CALL_INFO,
          PRYDWEN_VERBOSE_MIN,
          0,
          "UCIe stack AGREE received: stack=%" PRIu32 " effective_bw_limit=%" PRId32
          " effective_num_vns=%" PRIu32 "\n",
          sid,
          stacks_[sid].effective_bw_limit ? 1 : 0,
          f->effective_num_vns
        );
        checkInitComplete();
      }
      break;
    }

    case UCIeFlitBase::Type::DATA:
      // Hook: extract payload, push to typed untimed queue, null the flit's
      // owned pointer. The base deletes the flit via `delete ev` below.
      deliverUntimedData( base );
      break;

    default: break;
    }

    delete ev;
  }

  if( phase == 0 ) {
    out_.verbose(
      CALL_INFO,
      PRYDWEN_VERBOSE_HIGH,
      0,
      "init phase 0: sending link-level INIT "
      "(stacks=%" PRIu32 " format=%d lanes=%" PRIu32 " speed=%" PRIu32 " modules=%" PRIu32 ")\n",
      num_stacks_,
      flit_format_,
      num_lanes_,
      lane_speed_gts_,
      num_modules_
    );
    auto* link_flit =
      new UCIeLinkInitFlit( endpoint_id_, num_stacks_, flit_format_, num_lanes_, lane_speed_gts_, num_modules_ );
    link_->sendUntimedData( link_flit );

    for( uint32_t sid = 0; sid < num_stacks_; sid++ ) {
      out_.verbose(
        CALL_INFO,
        PRYDWEN_VERBOSE_HIGH,
        0,
        "init phase 0: sending stack %" PRIu32 " INIT "
        "(vns=%" PRIu32 " credits=%" PRIu32 " bw_limit=%d)\n",
        sid,
        stacks_[sid].num_vns,
        stacks_[sid].num_credits,
        stacks_[sid].local_bw_limit ? 1 : 0
      );
      auto* stack_flit = new UCIeStackInitFlit(
        static_cast<uint8_t>( sid ), stacks_[sid].num_vns, stacks_[sid].num_credits, stacks_[sid].local_bw_limit ? 1u : 0u
      );
      link_->sendUntimedData( stack_flit );
    }
  }

  if( phase == 1 ) {
    out_.verbose(
      CALL_INFO,
      PRYDWEN_VERBOSE_HIGH,
      0,
      "init phase 1: link_init_received=%s; %s AGREE FLITs\n",
      link_init_received_ ? "yes" : "no",
      link_init_received_ ? "sending" : "skipping"
    );
    if( link_init_received_ ) {
      auto* link_agree = new UCIeLinkAgreeFlit( effective_num_stacks_ );
      link_->sendUntimedData( link_agree );

      for( uint32_t sid = 0; sid < effective_num_stacks_; sid++ ) {
        auto* stack_agree = new UCIeStackAgreeFlit(
          static_cast<uint8_t>( sid ),
          stacks_[sid].effective_bw_limit ? 1u : 0u,
          stacks_[sid].effective_num_vns,
          stacks_[sid].num_credits
        );
        link_->sendUntimedData( stack_agree );
      }
    }
  }
  out_.flush();
}

// ---------------------------------------------------------------------------
// checkInitComplete
// ---------------------------------------------------------------------------

template<typename SSTBase>
void UCIeAdapterBase<SSTBase>::checkInitComplete() {
  if( !link_agreed_ )
    return;
  for( uint32_t sid = 0; sid < effective_num_stacks_; sid++ ) {
    if( !stacks_[sid].agree_received )
      return;
  }
  if( !initialized_ ) {
    initialized_ = true;
    out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_MIN, 0, "UCIe link fully initialized: effective_stacks=%" PRIu32 "\n", effective_num_stacks_ );
    out_.flush();
  }
}

// ---------------------------------------------------------------------------
// complete / setup / finish
// ---------------------------------------------------------------------------

template<typename SSTBase>
void UCIeAdapterBase<SSTBase>::complete( unsigned int phase ) {
  out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "complete phase=%u\n", phase );
  SST::Event* ev;
  while( ( ev = link_->recvUntimedData() ) != nullptr ) {
    auto* base = dynamic_cast<UCIeFlitBase*>( ev );
    if( base && base->type == UCIeFlitBase::Type::DATA )
      deliverUntimedData( base );
    delete ev;
  }
  out_.flush();
}

template<typename SSTBase>
void UCIeAdapterBase<SSTBase>::setup() {
  out_.verbose( CALL_INFO, PRYDWEN_VERBOSE_HIGH, 0, "setup(): initialized=%s\n", initialized_ ? "yes" : "no" );
  out_.flush();
  if( !initialized_ ) {
    out_.fatal(
      CALL_INFO,
      -1,
      "%s setup(): link initialization did not complete — AGREE FLITs were not received "
      "before setup(). Ensure both endpoints have connected the link port and completed "
      "init() phases 0 and 1.\n",
      this->getName().c_str()
    );
  }
  out_.verbose( CALL_INFO, 7, 0, "setup() complete\n" );
  out_.flush();
}

template<typename SSTBase>
void UCIeAdapterBase<SSTBase>::finish() {
  out_.verbose(
    CALL_INFO,
    PRYDWEN_VERBOSE_MIN,
    0,
    "%s finish: flits_sent=%" PRIu64 " flits_received=%" PRIu64
    " bytes_sent=%" PRIu64 " bytes_received=%" PRIu64 "\n",
    this->getName().c_str(),
    stat_flits_sent_->getCollectionCount(),
    stat_flits_received_->getCollectionCount(),
    stat_bytes_sent_->getCollectionCount(),
    stat_bytes_received_->getCollectionCount()
  );
}

// ---------------------------------------------------------------------------
// Arbitration helpers
// ---------------------------------------------------------------------------

template<typename SSTBase>
bool UCIeAdapterBase<SSTBase>::tryFlitFromStack( uint32_t sid ) {
  if( !stacks_[sid].enabled )
    return false;

  auto& st = stacks_[sid];

  for( uint32_t vi = 0; vi < st.num_vns; vi++ ) {
    uint32_t ivn = ( st.last_vn_sent + vi ) % st.num_vns;

    if( !hasPayload( sid, ivn ) )
      continue;

    uint32_t flits;
    uint64_t bytes;
    frontFlitCost( sid, ivn, flits, bytes );

    if( st.credits_available[ivn] < flits ) {
      stat_credit_stalls_->addData( 1 );
      continue;
    }

    st.credits_available[ivn] -= flits;
    st.last_vn_sent = ( ivn + 1 ) % st.num_vns;

    auto* wire_flit    = dequeueAndWrap( sid, ivn );
    auto  now_ps       = this->getCurrentSimTime( tc_ps_ );
    auto  departure_ps = std::max( now_ps, next_send_time_ps_ );
    link_->send( departure_ps - now_ps, tc_ps_, wire_flit );
    next_send_time_ps_ = departure_ps + flits * ser_delay_ps_;

    stat_flits_sent_->addData( flits );
    stat_bytes_sent_->addData( bytes );

    round_robin_idx_ = ( sid + 1 ) % num_stacks_;
    last_sent_stack_ = static_cast<int>( sid );

    if( notify_send_ ) {
      bool keep = ( *notify_send_ )( toExtVn( sid, ivn ) );
      if( !keep )
        notify_send_ = nullptr;
    }
    return true;
  }
  return false;
}

template<typename SSTBase>
bool UCIeAdapterBase<SSTBase>::hasWork( uint32_t sid ) const {
  if( !stacks_[sid].enabled )
    return false;
  for( uint32_t ivn = 0; ivn < stacks_[sid].num_vns; ivn++ ) {
    if( hasPayload( sid, ivn ) )
      return true;
  }
  return false;
}

template<typename SSTBase>
void UCIeAdapterBase<SSTBase>::sendNop( uint32_t sid ) {
  auto  now_ps       = this->getCurrentSimTime( tc_ps_ );
  auto  departure_ps = std::max( now_ps, next_send_time_ps_ );
  auto* f            = new UCIeNopFlit( static_cast<uint8_t>( sid ) );
  link_->send( departure_ps - now_ps, tc_ps_, f );
  next_send_time_ps_ = departure_ps + ser_delay_ps_;
  last_sent_stack_   = static_cast<int>( sid );
  stat_nop_flits_sent_->addData( 1 );
}

// trySendOnce() dispatches at most one wire slot's worth of work (either one
// data/credit flit via tryFlitFromStack(), or one mandatory NOP when a
// BW-limited stack must yield its slot) — this is exactly the logic that used
// to live directly in trySend(). trySend() now drains repeatedly so that a
// single send() call which enqueues P physical fragments (e.g. from a
// coalesced multi-flit packet) pushes all P onto the wire back-to-back at
// ser_delay_ps_ spacing, instead of dispatching only the first fragment and
// waiting for a credit round-trip to unblock each subsequent one.
template<typename SSTBase>
bool UCIeAdapterBase<SSTBase>::trySendOnce() {
  if( num_stacks_ == 1 ) {
    return tryFlitFromStack( 0 );
  }

  bool last_was_limited = ( last_sent_stack_ >= 0 ) && stacks_[static_cast<uint32_t>( last_sent_stack_ )].effective_bw_limit;

  if( last_was_limited ) {
    uint32_t required = 1u - static_cast<uint32_t>( last_sent_stack_ );
    auto     other    = static_cast<uint32_t>( last_sent_stack_ );

    if( tryFlitFromStack( required ) )
      return true;

    if( hasWork( other ) ) {
      sendNop( required );
      tryFlitFromStack( other );
      return true;  // a NOP occupied this wire slot regardless of whether `other` also had work
    }
    return false;
  }

  for( uint32_t si = 0; si < num_stacks_; si++ ) {
    uint32_t sid = ( round_robin_idx_ + si ) % num_stacks_;
    if( tryFlitFromStack( sid ) )
      return true;
  }
  return false;
}

template<typename SSTBase>
void UCIeAdapterBase<SSTBase>::trySend() {
  while( trySendOnce() ) {}
}

// ---------------------------------------------------------------------------
// Incoming FLIT handler — routes timed DATA / CREDIT / NOP FLITs
// ---------------------------------------------------------------------------

template<typename SSTBase>
void UCIeAdapterBase<SSTBase>::handleIncoming( SST::Event* ev ) {
  auto* base = dynamic_cast<UCIeFlitBase*>( ev );
  if( !base ) {
    delete ev;
    return;
  }

  switch( base->type ) {

  case UCIeFlitBase::Type::NOP:
    // UCIe spec §3.1: NOP FLITs are never forwarded to the Protocol Layer.
    break;

  case UCIeFlitBase::Type::CREDIT: {
    auto*    f   = static_cast<UCIeCreditFlit*>( base );
    uint32_t sid = f->stack_id;
    int      ivn = f->vn;
    if( sid < num_stacks_ && stacks_[sid].enabled && ivn >= 0 && static_cast<uint32_t>( ivn ) < stacks_[sid].num_vns ) {
      stacks_[sid].credits_available[static_cast<uint32_t>( ivn )] += f->credits_returned;
      trySend();
    } else {
      out_.fatal( CALL_INFO, 1, "Received CREDIT flit with invalid stack=%" PRIu32 " vn=%" PRId32 "\n", sid, ivn );
    }
    break;
  }

  case UCIeFlitBase::Type::DATA: {
    auto*    wire = static_cast<UCIeWireFlit*>( base );
    uint32_t sid  = wire->stack_id;

    if( sid >= num_stacks_ || !stacks_[sid].enabled ) {
      out_.fatal( CALL_INFO, 1, "Received DATA flit with invalid stack=%" PRIu32 "\n", sid );
      delete ev;
      return;
    }

    stat_flits_received_->addData( 1 );
    // Hook: extracts ivn and payload, pushes to recv queue, updates
    // stat_bytes_received_, handles credits and notify callback.
    // The base deletes the flit (with its payload pointer nulled) below.
    deliverData( base, sid );
    break;
  }

  default:
    out_.fatal( CALL_INFO, 1, "Received unexpected FLIT type %" PRId32 "\n", static_cast<int>( base->type ) );
    break;
  }

  delete ev;
}

// ---------------------------------------------------------------------------
// Credit return
// ---------------------------------------------------------------------------

template<typename SSTBase>
void UCIeAdapterBase<SSTBase>::returnCredits( uint32_t sid, uint32_t ivn ) {
  if( stacks_[sid].credits_to_return[ivn] == 0 )
    return;

  auto* f = new UCIeCreditFlit(
    stacks_[sid].credits_to_return[ivn], static_cast<int>( ivn ), static_cast<uint8_t>( sid )
  );
  stacks_[sid].credits_to_return[ivn] = 0;

  auto now_ps                         = this->getCurrentSimTime( tc_ps_ );
  auto departure_ps                   = std::max( now_ps, next_credit_send_time_ps_ );
  link_->send( departure_ps - now_ps, tc_ps_, f );
  next_credit_send_time_ps_ = departure_ps + credit_ser_delay_ps_;
}

}  // namespace SST::Prydwen::UCIe
