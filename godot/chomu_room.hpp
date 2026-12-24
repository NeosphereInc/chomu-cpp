// The ChomuRoom class for Godot: one player's place in a room. A game gets
// one from its Chomu node, which polls it every frame. README.md says how a
// game uses both.
#pragma once

#include "../src/client.hpp"
#include "engine.hpp"

namespace chomu_godot {

class ChomuNode;

class ChomuRoom {
 public:
  static void add_class();
  static void remove_class();

  /// Makes the engine's object for a room of `node`. The first variant that
  /// takes the object holds it, and it frees itself with its last one.
  static ChomuRoom* create(ChomuNode* node, chomu::Room room);
  ~ChomuRoom();

  GDExtensionObjectPtr object() const { return object_; }

  /// Receives, sends and emits the signals, until `closed` was emitted. The
  /// caller holds the object, so a handler may drop the game's last
  /// reference. A handler may also leave the room or join it again.
  void poll();

  /// Leaves the room. The next `poll` emits `closed`.
  void leave();
  /// Joins the room again on this object, as the same player. False without a
  /// room ID or a node.
  bool reconnect();
  /// Leaves the room for good, because the node is going. Nothing is emitted
  /// after this.
  void lose_node();
  /// Asks for the player list. `players_listed` tells the answer.
  void list_players();

 private:
  ChomuRoom(GDExtensionObjectPtr object, ChomuNode* node, chomu::Room room)
      : object_(object), node_(node), room_(std::move(room)) {}
  void receive();
  /// Emits `players_listed` if a call is waiting and has its answer, or has
  /// none to wait for.
  void end_list();
  static chomu::Room& room_of(void* instance) { return static_cast<ChomuRoom*>(instance)->room_; }

  GDExtensionObjectPtr object_;
  /// Null once the node is freed.
  ChomuNode* node_;
  chomu::Room room_;
  /// The last state that a signal told the game.
  chomu::State announced_ = chomu::State::Joining;
  bool left_ = false;
  /// How often `reconnect` has started over.
  uint32_t joins_ = 0;
  /// Whether `players_listed` is due, and whether the room is still to answer.
  bool list_asked_ = false, list_running_ = false;

  static const Method kMethods[];
};

/// The Chomu class's side of a room: it forgets one that is freed.
void forget_room(ChomuNode& node, ChomuRoom* room);

}  // namespace chomu_godot
