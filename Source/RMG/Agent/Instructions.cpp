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
    return R"INSTRUCTIONS(RMG-VR is Rosalie's Mupen GUI (RMG), a Nintendo 64 emulator, with OpenXR VR in mupen64plus-core and the GLideN64 video plugin. This server lets you help the user make N64 games comfortable in VR: drive emulation, look at the game, read the log, and (in later versions) tune the VR settings and place the HUD and 2D elements.

General rules
- The user wears the headset; you see screenshots. Depth, scale and comfort are the user's call: propose, then ask them to confirm in the headset before saving anything.
- Start with get_status. Most tools need a running game: boot_game starts the ROM started last (or a path); otherwise ask the user to start it. stop_game, restart_game (the same ROM, from its start) and reset_game (the console's Reset button) recover a game that froze or needs a clean start; load a savestate afterwards. quit_rmg closes RMG: only when the user asks.
- Make agent savestates (save_state label=...) as reference points, and load_state label=... to go back. Never write the user's slots 0-9 unless they ask (overwrite_user_slot=true). The core runs savestate saves and loads while emulation runs: when paused, they step one frame.
- pause waits until emulation is paused; advance_frames steps frames the video plugin draws and stays paused. screenshot works while paused and while running; it shows the picture in RMG's window (in a VR session, what the desktop window mirrors).
- RMG pauses emulation when its window loses focus (its "Pause emulation on focus loss" setting, on by default), and always while its Settings dialog is open: if get_status says paused and you did not pause, that is why.
- Tool calls run one at a time. A call sent in parallel waits for a quick one, but is refused while another call lets emulation run (advance_frames with several frames, boot, restart): run after it, it would see a game that has moved on. get_status, screenshot, read_log, cancel_tool, stop_game and quit_rmg work at any time: a screenshot during a long call shows that moment, cancel_tool ends a long call early, and stop_game recovers from a call that hangs.
- Unknown tool arguments are ignored and reported: read the note.
- Keep results small: 640 px screenshots (smaller for comparisons), read_log with a regex and max_lines.
- read_log reads what RMG's log window gets: the core ([CORE], including the VR lines), the plugins ([GLideN64]...) and this server ([Agent]).)INSTRUCTIONS";
}
} // namespace Agent
