#pragma once
namespace amber::perm {
struct State;
}

#include "snap/snap.hpp"
#include "store/store.hpp"

#include <array>
#include <compare>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <span>
#include <unordered_map>

namespace amber::perm {
enum class Verb : std::uint8_t { Use, Take, Move, Edit, Copy, Transfer, Destroy };
using Rights = std::uint32_t;
constexpr Rights bit(Verb verb) {
  return Rights{1} << static_cast<unsigned>(verb);
}
inline constexpr Rights all_rights = (Rights{1} << 7) - 1;
inline constexpr Rights inherited_rights = bit(Verb::Edit) | bit(Verb::Copy) | bit(Verb::Transfer);
// Survey applies to unsurveyed land and cannot be granted on a particular plot.
inline constexpr Rights survey_right = Rights{1} << 13;
inline constexpr Rights all_land_rights = all_rights | (Rights{31} << 8) | survey_right;
enum class HolderKind : std::uint8_t { Player, Script };
struct Holder {
  HolderKind kind = HolderKind::Player;
  std::uint32_t id = 0;
  Handle installed_on;
  static Holder player(PlayerId id) { return {HolderKind::Player, id, {}}; }
  static Holder script(ScriptId id, Handle object) { return {HolderKind::Script, id, object}; }
  bool operator==(const Holder &) const = default;
};
enum class AccountKind : std::uint8_t { Player, Object, Group };
struct Account {
  AccountKind kind = AccountKind::Player;
  std::uint64_t subject = 0;
  static Account player(PlayerId id) { return {AccountKind::Player, id}; }
  static Account object(Handle object) { return {AccountKind::Object, object.bits}; }
  static Account group(GroupId id) { return {AccountKind::Group, id}; }
  auto operator<=>(const Account &) const = default;
};
struct AccountTarget {
  Account account;
  PlayerId controller = 0;
  static AccountTarget player(PlayerId id) { return {Account::player(id), id}; }
};
enum class ScopeKind : std::uint8_t { Object, OwnedOnPlot, Account, Avatar, Plot, Owned, AllLand };
struct Scope {
  ScopeKind kind = ScopeKind::Object;
  std::uint64_t subject = 0;
  PlayerId owner = 0;
  AccountKind account_kind = AccountKind::Player;
  static Scope object(Handle handle) { return {ScopeKind::Object, handle.bits, 0}; }
  static Scope owned_on_plot(PlayerId owner, PlotId plot) {
    return {ScopeKind::OwnedOnPlot, plot, owner};
  }
  static Scope account(Account account) {
    return {ScopeKind::Account, account.subject, 0, account.kind};
  }
  Account account() const { return {account_kind, subject}; }
  static Scope avatar(Handle body) { return {ScopeKind::Avatar, body.bits, 0}; }
  static Scope plot(PlotId id) { return {ScopeKind::Plot, id, 0}; }
  static Scope owned(PlayerId owner) { return {ScopeKind::Owned, 0, owner}; }
  static Scope all_land() { return {ScopeKind::AllLand, 0, 0}; }
  bool operator==(const Scope &) const = default;
};
struct GrantKey {
  Holder holder;
  Scope scope;
  bool operator==(const GrantKey &) const = default;
};
struct GrantKeyHash {
  std::size_t operator()(const GrantKey &) const;
};
struct Player {
  std::vector<GroupId> groups;
  std::vector<GrantId> grants_held, grants_given;
  std::vector<Handle> inventory, mailbox;
  std::vector<nlohmann::json> notices;
  std::uint32_t notices_dropped = 0;
};
struct Players {
  std::vector<Player> rows{Player{}};
};
struct Group {
  GroupId id = 0;
  PlayerId controller = 0;
  std::string name;
};
struct Groups {
  std::vector<Group> rows{Group{}};
};
struct Grant {
  GrantId id = 0;
  PlayerId issuer = 0;
  GrantId parent = 0;
  Holder holder;
  Scope scope;
  Rights verbs = 0;
  std::int64_t cap = 0, spent = 0;
  Step period_steps = 0, period_start = 0, expires_step = 0;
  bool live = false;
};
struct Grants {
  std::vector<Grant> rows{Grant{}};
  std::unordered_map<GrantKey, GrantId, GrantKeyHash> by_key;
  std::unordered_map<std::uint64_t, std::map<ScriptId, std::vector<GrantId>>> script_held;
  std::unordered_map<GrantId, std::vector<GrantId>> children;
  std::unordered_map<PlotId, std::vector<GrantId>> by_plot;
  std::unordered_map<std::uint64_t, std::vector<GrantId>> by_object;
  std::vector<GrantId> all_land;
  // Each live deadline has one ordered (step,id) entry, erased on removal.
  std::set<std::pair<Step, GrantId>> expiring, reminders;
};
struct Ledger {
  std::map<Account, std::int64_t> balance;
};
using OwnerLimits = SparseColumn<Rights>;
struct Target {
  Handle object;
  PlayerId owner = 0;
  GroupId group = 0;
  Rights preset = 0;
  PlotId plot = 0;
  std::uint32_t flags = 0;
  Rights owner_limit = inherited_rights;
  bool on_lot = false;
};
enum class Reason {
  Allowed,
  UnknownHolder,
  MissingRight,
  InheritedLimit,
  NoCopy,
  Expired,
  Allowance,
  InsufficientBalance,
  BadAmount,
  BalanceOverflow,
  Duplicate,
  InvalidDelegation,
  ExpiryRequired,
  InvalidScope,
  NotController,
  Banned,
  NotGoods,
  NotPlaced,
  InEscrow,
  OfferGone,
  WrongBuyer,
  MailboxFull,
  StaleGoods,
  NotParticipant,
  NotPresent,
  PriceChanged,
  ProtectedGoods
};
enum class LandVerb : std::uint8_t { Build, Enter, RunScripts, Transfer, Return };
enum class PlotKind : std::uint8_t { Street, Alley, Lot };
inline constexpr const char *land_verb_names[]{"build", "enter", "run_scripts", "transfer",
                                               "return"};
inline constexpr const char *plot_kind_names[]{"street", "alley", "lot"};
struct Plot {
  PlotId id = 0;
  PlayerId owner = 0;
  GroupId group = 0;
  Rights preset = 0;
  std::array<float, 4> bounds{}; // min x, min y, max x, max y
  std::vector<PlayerId> banned;  // sorted
  PlotKind kind = PlotKind::Lot;
  bool auction_pool = false;
};
struct Plots {
  std::vector<Plot> rows{Plot{}};
  std::unordered_map<PlayerId, std::vector<PlotId>> by_owner;
  // Plot ids by the BLOCK_M-square cells their bounds overlap (S13.1), so the
  // plot under a point, or the plots near one, are found in a few cells.
  float cell_m = 0;
  std::unordered_map<std::uint64_t, std::vector<PlotId>> by_cell;
};
// The surveyed layout (S13.1); plots, their facts and surveying all read it.
struct LandSettings {
  float street_width_m, port_spacing_m, block_m, way_m, lot_front_m, lot_min_m;
  std::uint32_t pool_lots_min;
  GroupId way_group = 0;
  float survey_max_span_m = 0;
  std::uint32_t survey_max_plots = 0;
};
float shared_edge_m(const std::array<float, 4> &, const std::array<float, 4> &);
std::string_view public_frontage(const Plots &, const std::array<float, 4> &, float minimum_m);
struct PlotFacts {
  PlotId id;
  PlayerId owner;
  std::array<float, 4> bounds;
  std::string_view fronts;
  std::int64_t port;
  float port_x;
  bool open, build_open;
  bool auction_pool;
};
PlotFacts plot_facts(const Plots &, PlotId, const LandSettings &);
void set_plot_owner(Plots &, PlotId, PlayerId);
PlotId add_plot(Plots &, Plot);
void rebuild_plot_index(Plots &);
const Plot *plot_at(const Plots &, Vec3);
// Live plots whose bounds touch the box [min x, min y, max x, max y], by id.
std::vector<PlotId> plots_touching(const Plots &, std::array<float, 4>);
struct Decision {
  Reason reason = Reason::MissingRight;
  GrantId grant = 0;
  explicit operator bool() const { return reason == Reason::Allowed; }
};
struct GrantRequest {
  PlayerId issuer = 0;
  Holder holder;
  Scope scope;
  Rights verbs = 0;
  std::int64_t cap = 0;
  Step period_steps = 0, expires_step = 0;
};
struct ScopeControl {
  Scope scope;
  PlayerId controller = 0;
  Rights available = 0;
  PlotId plot = 0;
  bool on_lot = false;
};
struct HolderControl {
  Holder holder;
  PlayerId controller = 0;
  bool installed = false;
};
struct GrantResult {
  Reason reason = Reason::InvalidScope;
  GrantId grant = 0;
  explicit operator bool() const { return reason == Reason::Allowed; }
};
struct GrantDeadlines {
  std::vector<GrantId> reminders, expired;
};
struct TransferResult {
  Reason reason = Reason::BadAmount;
  std::int64_t amount = 0;
  explicit operator bool() const { return reason == Reason::Allowed; }
};
struct AccountRefund {
  Handle object;
  PlayerId owner = 0;
  std::int64_t amount = 0;
};
using OfferId = std::uint32_t;
struct Offer {
  OfferId id = 0;
  PlayerId seller = 0, buyer = 0;
  Handle goods;
  std::int64_t price = 0;
  Step expires_step = 0;
  std::uint32_t trade = 0;
  bool live = false;
  std::vector<Handle> parts;
  PlotId plot = 0;
  Holder maker = {};
};
struct Offers {
  std::vector<Offer> rows{Offer{}};
  std::set<std::pair<Step, OfferId>> expiring;
  // The other ends of live offers' relations (S1): rows are never removed, so
  // nothing outside a snapshot walks them.
  std::set<OfferId> live;
  std::unordered_map<std::uint64_t, std::vector<OfferId>> by_object; // goods and escrowed parts
  std::unordered_map<PlotId, OfferId> by_plot;
};
struct CustodyChange {
  Handle goods, parent;
  bool in_world = false;
  bool stay_static = false;
};
struct OfferResult {
  Reason reason = Reason::OfferGone;
  OfferId offer = 0;
  std::vector<CustodyChange> custody;
  explicit operator bool() const { return reason == Reason::Allowed; }
};
struct Buyer {
  Holder actor;
  PlayerId beneficiary = 0;
  AccountTarget payer;
  Handle custodian;
  bool present = false;
};
struct SwapResult {
  Reason reason = Reason::OfferGone;
  std::vector<CustodyChange> custody;
  std::vector<GrantId> revoked;
  std::vector<OfferId> closed{};
  explicit operator bool() const { return reason == Reason::Allowed; }
};
using TradeId = std::uint32_t;
struct TradeSide {
  OfferId offer = 0;
  std::int64_t money = 0;
  bool confirmed = false;
};
struct Trade {
  TradeId id = 0;
  std::array<PlayerId, 2> players{};
  std::array<TradeSide, 2> sides{};
  bool live = true;
};
struct Trades {
  std::vector<Trade> rows{Trade{}};
};
struct TradeResult {
  Reason reason = Reason::OfferGone;
  TradeId trade = 0;
  bool completed = false;
  std::vector<CustodyChange> custody;
  std::vector<GrantId> revoked;
  std::vector<OfferId> closed{};
  explicit operator bool() const { return reason == Reason::Allowed; }
};
struct SnapshotSelection {
  snap::ObjectSelection objects{std::span<const Handle>{}};
  std::unordered_set<PlayerId> players;
  std::unordered_set<GroupId> groups;
  std::unordered_set<PlotId> plots;
  std::unordered_set<GrantId> grants;
  std::unordered_set<OfferId> offers;
  std::unordered_set<TradeId> trades;
};

struct Gate {
  bool allowed = false;
  std::string reason;
};
std::string_view required_right(std::string_view, Caller, const Target &);
Gate check_right(std::string_view, Caller, const Target &, const Players &, const Grants &, Step);

std::string account_name(Account);

std::string_view reason_text(Reason);

// Refresh only changed scene objects. Hidden inventory and mailboxes have no plot.
std::vector<Handle> update_plots(Objects &, const Plots &, std::span<const Handle>, bool in_world);

Decision check_land(Holder, LandVerb, const Plot &, const Players &, const Grants &, Step);

// Targets are resolved from live projections before calling these operations.
Target target(IdentityRead, AuthorityRead, const OwnerLimits &, const Plots &, Handle);
Decision check(Holder, Verb, const Target &, const Players &, const Grants &, Step);
Decision check_scope(Holder, Scope, Rights required, const Grants &, Step);
Decision check_account(Holder, AccountTarget, std::int64_t amount, const Grants &, Step);
std::int64_t balance(const Ledger &, Account);
std::int64_t allowance(const Grants &, GrantId, Step);

GrantResult create_grant(Grants &, Players &, Holder issuer, const GrantRequest &,
                         const ScopeControl &, const HolderControl &, Step);
GrantResult create_root_grant(Grants &, Players &, const GrantRequest &, const HolderControl &,
                              Step);
// Input bindings authorize issuer/architect before invoking mutation helpers.
std::vector<GrantId> revoke(Grants &, Players &, GrantId);
std::vector<GrantId> revoke_many(Grants &, Players &, std::span<const GrantId>);
std::vector<GrantId> revoke_object(Grants &, Players &, Handle);
std::vector<GrantId> revoke_objects(Grants &, Players &, std::span<const Handle>);

GrantDeadlines advance_grants(Grants &, Players &, Step now, Step reminder_steps,
                              std::size_t max_entries);
std::span<const GrantId> held_grants(const Grants &, const Players &, Holder);
void rebuild_grant_lookup(Grants &, Players &);

TransferResult pay(Ledger &, Grants &, Holder, AccountTarget payer, Account recipient,
                   std::int64_t amount, Step);

Reason can_refund_object_accounts(const Ledger &, AuthorityRead, std::span<const Handle>);
std::vector<AccountRefund> refund_object_accounts(Ledger &, AuthorityRead, std::span<const Handle>);

void close_offer(Offers &, Offer &);
void close_plot_offers(Offers &, PlotId);
PlotId split_plot(State &, PlotId, int axis, float cut, Step now);
std::vector<GrantId> join_plots(State &, PlotId, PlotId);
std::vector<GrantId> change_plot_owner(State &, PlotId, PlayerId owner);

// Changes only authority/permission-owned columns; custody is mirrored separately.
std::vector<GrantId> transfer_owner(AuthorityWrite, OwnerLimits &, PermissionFlags, Grants &,
                                    Players &, const Target &, PlayerId recipient);

OfferResult offer(amber::perm::State &perm_state, PermissionFlags, Holder, const Target &,
                  std::int64_t price, PlayerId buyer, Step expiry, bool placed, Step now,
                  std::span<const Target> parts = {});
OfferResult cancel_offer(amber::perm::State &perm_state, PermissionFlags, Holder, const Target &,
                         OfferId, Step, std::span<const Target> parts = {});
// Deadline lookup is derived, rebuilt once from authoritative rows on restore.
OfferId open_offer(Offers &, Offer);
void rebuild_offer_index(Offers &);
std::vector<OfferId> advance_offers(Offers &, IdentityRead, PermissionFlags, Step now,
                                    std::size_t max_entries);

// Authenticated adapters supply explicit financial and delivery descriptors.

SwapResult accept(amber::perm::State &perm_state, amber::ObjectState &objects_state, const Buyer &,
                  const Target &goods, OfferId, std::int64_t max_price, std::size_t mailbox_max,
                  Step, std::span<const Target> parts = {});
OfferResult offer_plot(State &, Holder, PlotId, std::int64_t price, PlayerId buyer, Step expiry,
                       Step now, bool architect = false);
Reason set_offer_price(Offers &, Holder, OfferId, std::int64_t price, Step now);
SwapResult accept_plot(State &, const Buyer &, OfferId, std::int64_t max_price, Step,
                       bool maker_architect = false);
SwapResult give(amber::perm::State &perm_state, amber::ObjectState &objects_state, Holder sender,
                const Target &, PlayerId recipient, Handle recipient_body, bool present,
                std::size_t mailbox_max, Step, std::span<const Target> parts = {});
struct ReturnRequest {
  Holder actor;
  Target goods;
  std::span<const Target> parts;
  PlotId plot = 0;
  Handle owner_body;
  bool present = false, forced = false;
  GroupId public_works_group = 0;
};
SwapResult return_goods(State &, const ReturnRequest &, Step);

std::vector<CustodyChange> deliver_mailbox(Players &, PlayerId, Handle body);

TradeResult open_trade(Trades &, const Players &, PlayerId, PlayerId);
// current_goods is null for a money-only side; escrow preserves current visibility.
TradeResult change_trade(amber::perm::State &perm_state, PermissionFlags, TradeId, PlayerId,
                         const Target *current_goods, std::int64_t money, bool in_world, Step,
                         std::span<const Target> parts = {});
// The adapter resolves both current goods and both present bodies before each confirmation.
TradeResult confirm_trade(amber::perm::State &perm_state, amber::ObjectState &objects_state,
                          TradeId, PlayerId, const std::array<Target, 2> &,
                          const std::array<Handle, 2> &bodies, Step,
                          const std::array<std::span<const Target>, 2> &parts = {});
TradeResult cancel_trade(Trades &, Offers &, PermissionFlags, TradeId, PlayerId);
// Invalidates quotations touching a full goods/part handle; goods stay where they are.
// Call before lifetime retirement or after a successful definition rebind.
std::vector<Handle> invalidate_goods_offers(Offers &, Trades &, IdentityRead, PermissionFlags,
                                            Handle);

SnapshotSelection capture_authority(AuthorityRead, std::span<const Handle>,
                                    std::span<const PlayerId> actors,
                                    const amber::perm::State &perm_state);
void write_players(snap::Output &, const Players &, const Ledger &, const Plots &, const Groups &,
                   const SnapshotSelection * = nullptr);
void read_players(snap::Input &, Players &, Ledger &, Plots &, Groups &);
void write_grants(snap::Output &, const Grants &, const Offers &, const Trades &,
                  const OwnerLimits &, const SnapshotSelection * = nullptr);
void read_grants(snap::Input &, Grants &, Players &, Offers &, Trades &, OwnerLimits &,
                 std::size_t object_slots);

struct State {
  Players players;
  Groups groups;
  Plots plots;
  Grants grants;
  Ledger ledger;
  OwnerLimits owner_limits;
  Offers offers;
  Trades trades;
};
} // namespace amber::perm

namespace amber::perm {
struct PlotHolder {
  Holder holder;
  Rights verbs;
};
std::vector<PlotHolder> plot_holders(const Plot &, const Grants &, Step);
const Offer *plot_offer(const Offers &, PlotId, Step, PlayerId caller);
nlohmann::json plot_record(const Plots &, const Grants &, PlotId, const LandSettings &, Step,
                           const Offer * = nullptr);
} // namespace amber::perm
