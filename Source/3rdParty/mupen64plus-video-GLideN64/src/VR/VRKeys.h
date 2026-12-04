#pragma once

// The element picker's keys: the numeric keypad (see VRElements.h).

namespace vr {

enum class Key : int
{
	Picker = 0,          // *
	Previous, Next,      // 4, 6
	PlaceNext, PlacePrevious,  // 8, 2
	Match, Clear, Scope, // 5, 0, .
	BackgroundPrevious, BackgroundNext,  // 7, 9
	Smaller, Larger,     // 1, 3: background size
	WorldSmaller, WorldLarger,  // -, +: world scale
	Spare,               // /
	Count
};

// The keys held down now. False (nothing read) when the emulator does not have
// the focus or the platform has no reader.
bool readKeys(bool _down[]);

} // namespace vr
