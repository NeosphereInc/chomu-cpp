#include "chomu_room.hpp"

using namespace chomu;

namespace chomu_godot {
namespace {

constexpr const char* kClass = "ChomuRoom";
constexpr const char* kListed = "players_listed";

const Signal kSignals[] = {
    {"joined", {}},
    {"closed", {{"failure", kString}}},
    {"player_joined", {{"player", kInt}, {"name", kString}}},
    {"player_left", {{"player", kInt}, {"code", kInt}}},
    {"event_received", {{"player", kInt}, {"channel", kInt}, {"payload", kBytes}}},
    {"input_received", {{"player", kInt}, {"sequence", kInt}, {"payload", kBytes}}},
    {kListed, {{"players", kArray}}},
};

}  // namespace

ChomuRoom* ChomuRoom::create(ChomuNode* node, Room room) {
  GDExtensionObjectPtr object = engine.new_object(Name("RefCounted").data);
  ChomuRoom* instance = new ChomuRoom(object, node, std::move(room));
  engine.set_instance(object, Name(kClass).data, instance);
  return instance;
}

ChomuRoom::~ChomuRoom() {
  if (node_) forget_room(*node_, this);
}

void ChomuRoom::list_players() {
  if (list_asked_) return;
  list_asked_ = true;
  list_running_ = room_.list_players();
}

void ChomuRoom::end_list() {
  std::vector<PlayerInfo> players;
  if (!list_asked_ || (list_running_ && !room_.next_players(players))) return;
  list_asked_ = false;
  Array listed;
  for (const PlayerInfo& info : players) {
    Dictionary player;
    set(player, "id", info.id);
    set(player, "name", info.name);
    set(player, "ping", uint64_t{info.ping});
    append(listed, player);
  }
  emit(object_, kListed, listed);
}

void ChomuRoom::poll() {
  receive();
  end_list();
}

void ChomuRoom::receive() {
  // A handler may leave the room or join it again. Either ends what this
  // call still had to tell about the connection it started with.
  if (announced_ > State::Joined) return;
  const uint32_t join = joins_;
  auto current = [&] { return !left_ && join == joins_; };
  bool had_left = left_;
  if (room_.poll() == State::Joined && announced_ == State::Joining) {
    announced_ = State::Joined;
    emit(object_, "joined");
  }
  Message message;
  while (current() && room_.next(message)) {
    if (message.channel == kPresence) {
      for (const Presence& record : decode_presence(message.payload)) {
        if (!current()) break;
        if (record.kind == PresenceKind::Join) {
          emit(object_, "player_joined", record.player, record.name);
        } else {
          emit(object_, "player_left", record.player, static_cast<uint64_t>(record.code));
        }
      }
    } else if (std::optional<Relayed> event = decode_relayed(message.payload)) {
      emit(object_, "event_received", event->player, uint64_t{message.channel}, event->payload);
    }
  }
  Input input;
  while (current() && room_.next_input(input)) {
    emit(object_, "input_received", input.player, uint64_t{input.sequence}, input.payload);
  }
  // After a handler's `leave`, the next frame emits `closed`.
  if (join == joins_ && left_ == had_left && room_.state() > State::Joined) {
    announced_ = room_.state();
    emit(object_, "closed", room_.failure());
  }
}

bool ChomuRoom::reconnect() {
  if (!node_ || room_.id().empty()) return false;
  room_ = room_.reconnect();
  joins_++;
  announced_ = State::Joining;
  left_ = false;
  // The old connection's player list never comes.
  list_running_ = false;
  return true;
}

void ChomuRoom::leave() {
  left_ = true;
  room_.close();
}

void ChomuRoom::lose_node() {
  leave();
  node_ = nullptr;
}

const Method ChomuRoom::kMethods[] = {
    {"send",
     {{"channel", kInt}, {"payload", kBytes}},
     0,
     {"", kBool},
     [](void* self, const GDExtensionConstTypePtr* arguments) -> Variant {
       int64_t channel = read_int(arguments[0]);
       return channel >= 0 && channel < kPresence &&
              room_of(self).send(static_cast<uint8_t>(channel), view_bytes(arguments[1]));
     }},
    {"send_input",
     {{"sequence", kInt}, {"payload", kBytes}},
     0,
     {"", kBool},
     [](void* self, const GDExtensionConstTypePtr* arguments) -> Variant {
       int64_t sequence = read_int(arguments[0]);
       return sequence >= 0 && sequence <= UINT32_MAX &&
              room_of(self).send_input(static_cast<uint32_t>(sequence), view_bytes(arguments[1]));
     }},
    {"leave", {}, 0, {"", kNothing},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant {
       static_cast<ChomuRoom*>(self)->leave();
       return {};
     }},
    {"reconnect", {}, 0, {"", kBool},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant { return static_cast<ChomuRoom*>(self)->reconnect(); }},
    {"get_state", {}, 0, {"", kInt},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant { return static_cast<uint64_t>(room_of(self).state()); }},
    {"get_close_code", {}, 0, {"", kInt},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant {
       return static_cast<uint64_t>(room_of(self).close_code());
     }},
    {"get_id", {}, 0, {"", kString},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant { return room_of(self).id(); }},
    {"get_code", {}, 0, {"", kString},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant { return room_of(self).code(); }},
    {"get_player", {}, 0, {"", kInt},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant { return room_of(self).player(); }},
    {"list_players", {}, 0, {"", kSignal},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant {
       ChomuRoom& room = *static_cast<ChomuRoom*>(self);
       room.list_players();
       Value<kSignal, 16> listed;
       Name name(kListed);
       const void* parts[] = {&room.object_, name.data};
       engine.new_signal(listed.data, parts);
       return Variant(kSignal, listed.data);
     }},
    {"get_message", {}, 0, {"", kString},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant { return room_of(self).message(); }},
};

void ChomuRoom::add_class() {
  GDExtensionClassCreationInfo3 info{};
  info.is_exposed = true;
  // A game gets its rooms from the Chomu node, and cannot make one itself.
  info.is_abstract = true;
  info.free_instance_func = [](void*, GDExtensionClassInstancePtr room) { delete static_cast<ChomuRoom*>(room); };
  engine.add_class(engine.library, Name(kClass).data, Name("RefCounted").data, &info);
  for (const Method& method : kMethods) add_method(kClass, method);
  for (const Signal& signal : kSignals) add_signal(kClass, signal);
}

void ChomuRoom::remove_class() { engine.remove_class(engine.library, Name(kClass).data); }

}  // namespace chomu_godot
