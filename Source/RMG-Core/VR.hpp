/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2026 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_VR_HPP
#define CORE_VR_HPP

// returns whether the core can show games in a VR headset
// (mupen64plus-core built with OpenXR), for the user interface
bool CoreHasVR(void);

// returns whether VR is on in the core's VR settings
bool CoreIsVREnabled(void);

// makes the head's current pose the home position and forward
// direction of the VR view; may be called from any thread
bool CoreVRRecenter(void);

#endif // CORE_VR_HPP
