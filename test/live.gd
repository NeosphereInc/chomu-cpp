extends SceneTree
# The third player of the live test in live.cpp, from the Godot add-on:
#   godot --headless --path GAME --script res://live.gd
# GAME has the add-on and this file. The project key is in CHOMU_PROJECT_KEY
# and the room's code in CHOMU_ROOM_CODE.

var failures := 0
var room
var joins := 0
var names := {}
var events := []
var inputs := {}
var sequence := 0

func check(passed: bool, what: String) -> void:
	print("Godot %s  %s" % ["pass" if passed else "FAIL", what])
	if not passed:
		failures += 1

# Waits until `done`, and sends an input every frame, like a game's movement.
func until(what: String, done: Callable, seconds := 30.0) -> bool:
	var end := Time.get_ticks_msec() + int(seconds * 1000)
	while not done.call():
		if Time.get_ticks_msec() > end:
			check(false, "%s (state %d, close code %d, %s)" % [what, room.get_state(), room.get_close_code(), room.get_message()])
			return false
		room.send_input(sequence, "s".to_utf8_buffer())
		sequence += 1
		await process_frame
	check(true, what)
	return true

func _initialize() -> void:
	Engine.max_fps = 60
	await play()
	print("Godot %d failed" % failures)
	quit(1 if failures else 0)

func play() -> void:
	if not ClassDB.class_exists(&"Chomu"):
		check(false, "the add-on is loaded")
		return
	var chomu = ClassDB.instantiate(&"Chomu")
	chomu.project_key = OS.get_environment("CHOMU_PROJECT_KEY")
	if OS.has_environment("CHOMU_API_URL"):
		chomu.api_url = OS.get_environment("CHOMU_API_URL")
	root.add_child(chomu)

	room = chomu.join_room(OS.get_environment("CHOMU_ROOM_CODE"), "Cy")
	room.joined.connect(func(): joins += 1)
	room.player_joined.connect(func(player, player_name): names[player] = player_name)
	room.event_received.connect(func(_player, _channel, payload): events.append(payload.get_string_from_utf8()))
	room.input_received.connect(func(player, _sequence, _payload): inputs[player] = true)
	if not await until("it joins by the code", func(): return joins == 1):
		return
	if not await until("an event arrives", func(): return events.has("hello from Ann"), 60):
		return
	room.send(1, "hello from Cy".to_utf8_buffer())
	if not await until("it is asked to reconnect", func(): return events.has("reconnect, Cy"), 60):
		return
	check(names.values().has("Ann") and names.values().has("Ben"), "it saw the two others join, with their names")
	check(inputs.size() >= 2, "inputs arrived from the two others")
	var list: Array = await room.list_players()
	check(list.size() == 3 and list[2].id == room.get_player(), "the player list has three players, this one last")
	check(list.map(func(info): return info.name).has("Ben"), "and their names")

	check(room.reconnect(), "it starts to reconnect")
	if not await until("it is back in the room", func(): return joins == 2):
		return
	room.send(1, "back from Cy".to_utf8_buffer())
	await until("the first player ends the test", func(): return events.has("done"))
