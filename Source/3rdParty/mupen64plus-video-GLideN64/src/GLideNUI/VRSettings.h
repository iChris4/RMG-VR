#ifndef GLIDENUI_VR_SETTINGS_H
#define GLIDENUI_VR_SETTINGS_H

// GLideN64's settings files for the VR menu's Graphics tab (VR/VRGraphics.cpp), read and written one
// key at a time, so that nothing else of the settings in memory (the values VR forces while a game
// runs) reaches them. Keys are named as in the files: "frameBufferEmulation/nativeResFactor".
// Implemented in Settings.cpp; no Qt in this header.

#include <map>
#include <string>

namespace vr_settings_file {

struct Values
{
	bool userFile = false;                 // GLideN64.ini in the user's folder (else the shared one was read)
	std::map<std::string, double> global;  // the numbers the current profile sets
	int gameSection = 0;                   // this game's section: 0 none, 1 in the user's GLideN64.custom.ini,
	                                       // 2 in the shared one
	std::string gameGroup;                 // the section's name (the ROM's name, as GLideN64 makes it)
	std::map<std::string, double> game;    // the numbers it sets
};

// Reads the current profile of GLideN64.ini and this game's section of GLideN64.custom.ini
void read(const wchar_t * _iniFolder, const wchar_t * _sharedFolder, const char * _romName, Values & _values);

// Writes one key: for all games in GLideN64.ini's current profile (_romName null), or in the ROM's
// section of the user's GLideN64.custom.ini. A new section starts as a copy of the shared file's, if it
// has one, so that its values keep applying. _remove takes the key out of the ROM's section.
// false, with _error, when the file could not be written.
bool write(const wchar_t * _iniFolder, const wchar_t * _sharedFolder, const char * _romName, const char * _key,
	double _value, bool _isFloat, bool _remove, std::string & _error);

}

#endif // GLIDENUI_VR_SETTINGS_H
