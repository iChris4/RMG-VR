/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2026 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_AGENT_HPP
#define CORE_AGENT_HPP

#include <cstdint>
#include <vector>

// The core's functions for the Agent Server (mupen64plus-core's
// api/m64p_agent.h). They need no settings, so any thread may call
// them, except where noted.

// returns whether the core has the agent functions
bool CoreHasAgent(void);

// sets (or removes, with nullptr) the callback the core calls on the
// emulation thread after each VI (point 0), in the pause loop while
// paused (1) and before the video plugin presents a picture (2)
bool CoreAgentSetTick(void (*tick)(void* context, int point), void* context);

// VIs and presented frames since the core started
bool CoreAgentGetCounters(uint64_t& vis, uint64_t& frames);

// the picture in the emulator window as top-down RGB rows;
// emulation thread only (from the tick)
bool CoreAgentReadScreen(std::vector<uint8_t>& rgb, int& width, int& height);

// the VR session's state (m64p_vr_state), -1 when the core has no VR
int CoreGetVRState(void);

// runs emulation until the video plugin has drawn the next frame,
// then pauses it again
bool CoreAdvanceFrame(void);

#endif // CORE_AGENT_HPP
