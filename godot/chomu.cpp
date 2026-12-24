// The Chomu class for Godot: a node that holds a game's project key, makes
// its rooms and polls them every frame. README.md says how a game uses it.
#include <algorithm>
#include <deque>
#include <optional>

#include "chomu_room.hpp"

// The engine finds the add-on by this one symbol.
#ifdef _WIN32
#define CHOMU_EXPORT __declspec(dllexport)
#else
#define CHOMU_EXPORT __attribute__((visibility("default")))
#endif

using namespace chomu;

namespace chomu_godot {

constexpr const char* kClass = "Chomu";
constexpr const char* kListed = "rooms_listed";

/// The saved player tokens of a game that sets `remember_player`, one for each
/// project key. It is the engine's ConfigFile in the game's own folder, so it
/// works wherever the game runs. A file that cannot be read or written is no
/// error: the player is then a new one.
class TokenFile {
 public:
  TokenFile() : file_(engine.new_object(Name("ConfigFile").data)), held_(file_) {
    call("load", 166001499, kPath);
  }

  std::string get(const std::string& project_key) {
    Variant token = call("get_value", 89809366, kSection, project_key, "");
    if (engine.variant_type(token.data) != kString) return {};
    Value<kString, 8> text;
    engine.from_variant(kString)(text.data, token.data);
    return read_string(text.data);
  }

  void set(const std::string& project_key, const std::string& token) {
    call("set_value", 2504492430, kSection, project_key, token);
    call("save", 166001499, kPath);
  }

 private:
  static constexpr const char* kPath = "user://chomu_players.cfg";
  static constexpr const char* kSection = "player_tokens";

  template <typename... Arguments>
  Variant call(const char* method, GDExtensionInt hash, const Arguments&... arguments) {
    const Variant values[] = {arguments...};
    const void* pointers[std::size(values)];
    for (size_t i = 0; i < std::size(values); i++) pointers[i] = values[i].data;
    Variant result;
    GDExtensionCallError error{};
    GDExtensionMethodBindPtr bind = engine.method(Name("ConfigFile").data, Name(method).data, hash);
    if (bind) engine.call(bind, file_, pointers, std::size(values), result.data, &error);
    return result;
  }

  GDExtensionObjectPtr file_;
  /// Holds the file until this goes.
  Variant held_;
};

class ChomuNode {
 public:
  explicit ChomuNode(GDExtensionObjectPtr object) : object_(object) {}

  /// Emits nothing: the engine has taken the node apart already, so a handler
  /// that used it would crash the game.
  ~ChomuNode() {
    for (ChomuRoom* room : rooms_) room->lose_node();
  }

  /// Polls the rooms and the room list, and emits their signals. A handler
  /// may make, leave or drop rooms. It must not free this node at once: the
  /// engine itself still uses the node after this call.
  void process() {
    // The variants hold the rooms until the end of this call.
    std::vector<ChomuRoom*> rooms = rooms_;
    std::deque<Variant> held;
    for (ChomuRoom* room : rooms) held.emplace_back(room->object());
    for (ChomuRoom* room : rooms) room->poll();
    // A new token is here, or the Chomu API replaced one it refused.
    if (remember_ && client_ && client_->player_token() != saved_token_) {
      saved_token_ = client_->player_token();
      TokenFile().set(project_key_, saved_token_);
    }

    if (!list_ || !list_->poll()) return;
    Array listed;
    for (const RoomInfo& info : list_->rooms()) {
      Dictionary room;
      set(room, "id", info.id);
      set(room, "name", info.name);
      set(room, "players", uint64_t{info.players});
      set(room, "max_players", uint64_t{info.max_players});
      append(listed, room);
    }
    Dictionary page;
    set(page, "rooms", listed);
    set(page, "cursor", list_->cursor());
    set(page, "error", list_->message());
    list_.reset();
    emit(object_, kListed, page);
  }

  Variant open(Room room) {
    rooms_.push_back(ChomuRoom::create(this, std::move(room)));
    return rooms_.back()->object();
  }

  void forget(ChomuRoom* room) { rooms_.erase(std::remove(rooms_.begin(), rooms_.end(), room), rooms_.end()); }

  /// The client, which the first call makes from the three properties.
  Client& client() {
    if (!client_) {
      Settings settings;
      settings.project_key = project_key_;
      // A token that the game set itself wins over the saved one.
      if (remember_) saved_token_ = TokenFile().get(project_key_);
      settings.player_token = player_token_.empty() ? saved_token_ : player_token_;
      if (!api_url_.empty()) settings.api_url = api_url_;
      client_.emplace(settings);
    }
    return *client_;
  }

  static const Method kMethods[];

 private:
  static ChomuNode& of(void* instance) { return *static_cast<ChomuNode*>(instance); }

  GDExtensionObjectPtr object_;
  std::string project_key_, player_token_, api_url_;
  /// Whether the player token is kept in the game's folder for the next run,
  /// and the token that is there.
  bool remember_ = false;
  std::string saved_token_;
  std::optional<Client> client_;
  /// Every room of this node that the game still holds. A room takes itself
  /// out when the game drops it.
  std::vector<ChomuRoom*> rooms_;
  /// The page that `list_rooms` asked for and `rooms_listed` has not told yet.
  std::optional<RoomList> list_;
};

void forget_room(ChomuNode& node, ChomuRoom* room) { node.forget(room); }

namespace {

const Parameter kRoom = {"", kObject, "ChomuRoom"};

}  // namespace

const Method ChomuNode::kMethods[] = {
    {"set_project_key", {{"project_key", kString}}, 0, {"", kNothing},
     [](void* self, const GDExtensionConstTypePtr* arguments) -> Variant {
       of(self).project_key_ = read_string(arguments[0]);
       return {};
     }},
    {"get_project_key", {}, 0, {"", kString},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant { return of(self).project_key_; }},
    {"set_player_token", {{"player_token", kString}}, 0, {"", kNothing},
     [](void* self, const GDExtensionConstTypePtr* arguments) -> Variant {
       of(self).player_token_ = read_string(arguments[0]);
       return {};
     }},
    {"get_player_token", {}, 0, {"", kString},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant {
       ChomuNode& node = of(self);
       return node.client_ ? node.client_->player_token() : node.player_token_;
     }},
    {"set_api_url", {{"api_url", kString}}, 0, {"", kNothing},
     [](void* self, const GDExtensionConstTypePtr* arguments) -> Variant {
       of(self).api_url_ = read_string(arguments[0]);
       return {};
     }},
    {"get_api_url", {}, 0, {"", kString},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant { return of(self).api_url_; }},
    {"set_remember_player", {{"remember_player", kBool}}, 0, {"", kNothing},
     [](void* self, const GDExtensionConstTypePtr* arguments) -> Variant {
       of(self).remember_ = *static_cast<const GDExtensionBool*>(arguments[0]) != 0;
       return {};
     }},
    {"get_remember_player", {}, 0, {"", kBool},
     [](void* self, const GDExtensionConstTypePtr*) -> Variant { return of(self).remember_; }},
    {"create_room",
     {{"max_players", kInt}, {"room_name", kString}, {"player_name", kString}},
     3,
     kRoom,
     [](void* self, const GDExtensionConstTypePtr* arguments) -> Variant {
       RoomOptions options;
       // A number that no room can have stays one, so the Chomu API refuses it.
       options.max_players = static_cast<uint32_t>(std::clamp<int64_t>(read_int(arguments[0]), 0, UINT32_MAX));
       options.room_name = read_string(arguments[1]);
       options.player_name = read_string(arguments[2]);
       return of(self).open(of(self).client().create_room(options));
     }},
    {"join_room",
     {{"room_id", kString}, {"player_name", kString}},
     1,
     kRoom,
     [](void* self, const GDExtensionConstTypePtr* arguments) -> Variant {
       return of(self).open(of(self).client().join_room(read_string(arguments[0]), read_string(arguments[1])));
     }},
    {"match_room",
     {{"player_name", kString}},
     1,
     kRoom,
     [](void* self, const GDExtensionConstTypePtr* arguments) -> Variant {
       return of(self).open(of(self).client().match_room(read_string(arguments[0])));
     }},
    {"list_rooms",
     {{"cursor", kString}},
     1,
     {"", kSignal},
     [](void* self, const GDExtensionConstTypePtr* arguments) -> Variant {
       ChomuNode& node = of(self);
       // A call while a page is on its way waits for that page.
       if (!node.list_) node.list_.emplace(node.client().list_rooms(read_string(arguments[0])));
       Value<kSignal, 16> listed;
       Name name(kListed);
       const void* parts[] = {&node.object_, name.data};
       engine.new_signal(listed.data, parts);
       return Variant(kSignal, listed.data);
     }},
};

namespace {

const Signal kSignals[] = {{kListed, {{"page", kDictionary}}}};

GDExtensionMethodBindPtr set_process_mode;

void add_class() {
  // The number is the method's hash in extension_api.json. The engine has no
  // Node class yet when it loads the add-on, so `load` cannot find this.
  set_process_mode = engine.method(Name("Node").data, Name("set_process_mode").data, 1841290486);
  GDExtensionClassCreationInfo3 info{};
  info.is_exposed = true;
  // The editor shows the properties and runs nothing of the node.
  info.is_runtime = true;
  info.create_instance_func = [](void*) {
    GDExtensionObjectPtr object = engine.new_object(Name("Node").data);
    engine.set_instance(object, Name(kClass).data, new ChomuNode(object));
    // Keeps the rooms alive while the game is paused. The Chomu server drops a
    // player it has not heard from for 10 seconds.
    int64_t always = 3;
    const void* arguments[] = {&always};
    engine.call_with_types(set_process_mode, object, arguments, nullptr);
    return object;
  };
  info.free_instance_func = [](void*, GDExtensionClassInstancePtr node) { delete static_cast<ChomuNode*>(node); };
  // The engine calls `_process` on every frame of a node that has it.
  info.get_virtual_func = [](void*, GDExtensionConstStringNamePtr name) -> GDExtensionClassCallVirtual {
    if (std::memcmp(name, Name("_process").data, sizeof(Name::data)) != 0) return nullptr;
    return [](GDExtensionClassInstancePtr node, const GDExtensionConstTypePtr*, GDExtensionTypePtr) {
      static_cast<ChomuNode*>(node)->process();
    };
  };
  engine.add_class(engine.library, Name(kClass).data, Name("Node").data, &info);
  for (const Method& method : ChomuNode::kMethods) add_method(kClass, method);
  for (const Signal& signal : kSignals) add_signal(kClass, signal);
  add_property(kClass, "project_key", kString, "set_project_key", "get_project_key");
  add_property(kClass, "player_token", kString, "set_player_token", "get_player_token");
  add_property(kClass, "api_url", kString, "set_api_url", "get_api_url");
  add_property(kClass, "remember_player", kBool, "set_remember_player", "get_remember_player");
}

}  // namespace
}  // namespace chomu_godot

extern "C" CHOMU_EXPORT GDExtensionBool chomu_godot_init(GDExtensionInterfaceGetProcAddress find,
                                                         GDExtensionClassLibraryPtr library,
                                                         GDExtensionInitialization* setup) {
  using namespace chomu_godot;
  engine.library = library;
  setup->minimum_initialization_level = GDEXTENSION_INITIALIZATION_SCENE;
  setup->initialize = [](void*, GDExtensionInitializationLevel level) {
    if (level != GDEXTENSION_INITIALIZATION_SCENE) return;
    ChomuRoom::add_class();
    add_class();
  };
  setup->deinitialize = [](void*, GDExtensionInitializationLevel level) {
    if (level != GDEXTENSION_INITIALIZATION_SCENE) return;
    engine.remove_class(engine.library, Name(kClass).data);
    ChomuRoom::remove_class();
  };
  return load(find);
}
