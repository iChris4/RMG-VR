/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *  Agent Server ported from DolphinXR (Copyright 2026 Dolphin Emulator Project, GPL-2.0-or-later)
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Server.hpp"

namespace Agent
{
std::string GetServerInstructions()
{
    return R"INSTRUCTIONS(RMG-VR is Rosalie's Mupen GUI (RMG), a Nintendo 64 emulator, with OpenXR VR in mupen64plus-core and the GLideN64 video plugin. This server lets you help the user make N64 games comfortable in VR: drive emulation and the controllers, look at the game as each eye sees it, tune the VR settings, place the HUD and 2D elements, and read the log.

General rules
- The user wears the headset; you see screenshots. Depth, scale and comfort are the user's call: propose, then ask them to confirm in the headset before saving anything.
- Start with get_status. Most tools need a running game: boot_game starts the ROM started last (or a path); otherwise ask the user to start it. stop_game, restart_game (the same ROM, from its start) and reset_game (the console's Reset button) recover a game that froze or needs a clean start; load a savestate afterwards. quit_rmg closes RMG: only when the user asks.
- Make agent savestates (save_state label=...) as reference points, and load_state label=... to go back. Never write the user's slots 0-9 unless they ask (overwrite_user_slot=true). The core runs savestate saves and loads while emulation runs: when paused, they step one frame.
- pause waits until emulation is paused; advance_frames steps frames the video plugin draws and stays paused. screenshot works while paused and while running; in a VR session it shows both eye pictures side by side, as the headset shows them (eyes=left/right for one, eyes=desktop for RMG's window).
- RMG pauses emulation when its window loses focus (its "Pause emulation on focus loss" setting, on by default), and always while its Settings dialog is open: if get_status says paused and you did not pause, that is why.
- Tool calls run one at a time. A call sent in parallel waits for a quick one, but is refused while another call lets emulation run (advance_frames with several frames, boot, restart): run after it, it would see a game that has moved on. get_status, screenshot, read_log, cancel_tool, stop_game and quit_rmg work at any time: a screenshot during a long call shows that moment, cancel_tool ends a long call early, and stop_game recovers from a call that hangs.
- Unknown tool arguments are ignored and reported: read the note.
- Keep results small: 640 px screenshots (smaller for comparisons; eye screenshots are two pictures), read_log with a regex and max_lines.
- read_log reads what RMG's log window gets: the core ([CORE], including the VR lines), the plugins ([GLideN64]...) and this server ([Agent]).

VR
- get_status describes the VR session: simulated headset or OpenXR runtime, eye image size, tracking, the head pose from home, the fields of view, and which N64 controller the VR controllers play.
- VR settings: list_vr_settings, then set_vr_setting to try a value. Global settings ([VR]) apply to every game; game settings (scope=game: UnitsPerMeter, BackgroundMode, BackgroundScale, Mode, CameraHeight, CameraForward) override them for the running game only, and value null removes the game's override. Live settings apply within a second: set_vr_setting returns once the headset shows the change (paused, it steps the few frames needed, as the game draws ahead of the picture on screen); the others apply when the next game starts. Changes stay in memory: ask the user before save_vr_settings, the only way they reach the config file (RMG's own saves keep them out, unless the user changes the setting in a dialog, which makes it theirs). reset_vr_settings puts your changes back, and so does stopping the server.
- set_vr_pose gives the headset a head pose of yours (yaw, pitch, roll in degrees; position in metres from home), to look around a scene in screenshots (it returns once the headset shows the pose; in a screen quad layer the pose moves the layer, not the picture); clear_vr_pose returns to the tracked head. While a pose is set the headset ignores the user's head: tell the user, and clear it as soon as you are done. recenter_vr makes the current head the new home, as the user's recenter does.
- set_vr_controls sets the VR controllers' sticks, triggers and buttons (when ControllerPort maps them to an N64 controller); clear_vr_controls gives them back to the user.

VR elements (the HUD and 2D)
- In an immersive picture GLideN64 places each draw: the 3D scene in the world, and 2D draws (HUD, text, skies and backgrounds) automatically on the virtual screen, at infinity (background), over the eye's whole view, or hidden. The game's element rules override that, in its rules file (<config>/GLideN64-VR/<ROM name>.ini), which the user's headset picker (numeric keypad) also writes.
- capture_frame records the draws of the next game frame(s) and lists the elements: the draws grouped by signature (kind, before or after the frame's 3D, texture key, combiner key), numbered e1, e2... in drawing order. The numbers change with each capture. list_elements, list_draws (filters; x and y in N64 pixels of the game's picture, usually 320x240) and get_draw give the details. Nothing is placed while the game shows on the virtual screen (a menu or 2D scene, or the Mode setting): capture_frame then finds no draws.
- set_preview hides elements (skip) or everything else (isolate) without saving anything: the quickest way to tell which element is which in an eye screenshot. clear_preview when done.
- set_element_rule element=e<n> placement=screen|background|whole_view|hidden places an element (match=texture or match=combiner covers every draw sharing its texture or combiner, e.g. all the digits of a counter); it applies at once and returns once the headset shows it. remove_element_rule takes a rule back. Your edits stay in the session: show the user, save_element_rules once they agree, or discard_element_rules. A change the user makes with the headset picker drops your unsaved edits (list_element_rules says so).

Input
- press_input plays steps of N64 buttons and stick on a controller (port 1 by default), timed in VIs, then releases everything and returns a screenshot. Hold a button 4 VIs or more, and put a wait step between two presses of the same button. list_input_controls gives the names. The user's own controller keeps working alongside it.

Memory and codes
- RDRAM is 4 MB (8 MB with the Expansion Pak). Give addresses as the game's pointers write them, in KSEG0 (80000000-807FFFFF); KSEG1 (A0000000) and physical addresses work too. Values are big-endian, as the game sees them. TLB-mapped addresses (some games run code at 7Fxxxxxx) are not translated.
- read_memory reads values at an address or a path through pointers ([[8033B1AC]+68]+3C); dump_struct reads a block with each word's likely meaning, and compares it with an earlier dump (label, then compare_to) to find the fields that moved. find_pointer_paths finds stable paths from the game's fixed data (its boot segment and bss) to an object; many N64 games keep their main objects in the bss, at fixed addresses, and games that load their main code after boot (Zelda) need static_ranges for it. watch_memory samples addresses at every VI to find timers and counters. cheat_search narrows down candidate addresses over several searches (new, then next after changing the game).
- write_memory writes once; the game may write the address again at its next frame. set_temporary_code holds values (or any GameShark code) with the core's cheat engine, at every VI, without touching the user's files, until you turn it off or the game stops. test_memory_write measures the game with and without writes, from a reference savestate: frames per VI, the draws of one frame in a VR session, a hang, and screenshots; then it undoes the writes and loads the reference again.
- The user's GameShark codes: list_codes, set_code_enabled (saved in RMG's settings and applied at once, as ticking it in the Cheats dialog; tell the user what you leave enabled). add_code and remove_code change the user's cheat file: ask the user first, and add only codes that work (try them with set_temporary_code or test_memory_write).)INSTRUCTIONS";
}
} // namespace Agent
