#include "GLideN64_mupenplus.h"
#include "../PluginAPI.h"
#include "../GLideN64.h"
#include "../Config.h"
#include "../VR/VRCoreApi.h"
#include "../VR/VRGraphics.h"
#include <DisplayWindow.h>
#include <cctype>
#include <cstring>

#ifdef OS_WINDOWS
#define DLSYM(a, b) GetProcAddress(a, b)
#else
#include <dlfcn.h>
#define DLSYM(a, b) dlsym(a, b)
#endif // OS_WINDOWS

ptr_ConfigGetSharedDataFilepath ConfigGetSharedDataFilepath = nullptr;
ptr_ConfigGetUserConfigPath ConfigGetUserConfigPath = nullptr;
ptr_ConfigGetUserDataPath ConfigGetUserDataPath = nullptr;
ptr_ConfigGetUserCachePath ConfigGetUserCachePath = nullptr;
ptr_ConfigOpenSection      ConfigOpenSection = nullptr;
ptr_ConfigDeleteSection ConfigDeleteSection = nullptr;
ptr_ConfigSaveSection ConfigSaveSection = nullptr;
ptr_ConfigSaveFile ConfigSaveFile = nullptr;
ptr_ConfigSetDefaultInt    ConfigSetDefaultInt = nullptr;
ptr_ConfigSetDefaultFloat  ConfigSetDefaultFloat = nullptr;
ptr_ConfigSetDefaultBool   ConfigSetDefaultBool = nullptr;
ptr_ConfigSetDefaultString ConfigSetDefaultString = nullptr;
ptr_ConfigGetParamInt      ConfigGetParamInt = nullptr;
ptr_ConfigGetParamFloat    ConfigGetParamFloat = nullptr;
ptr_ConfigGetParamBool     ConfigGetParamBool = nullptr;
ptr_ConfigGetParamString   ConfigGetParamString = nullptr;
ptr_ConfigExternalGetParameter ConfigExternalGetParameter = nullptr;
ptr_ConfigExternalOpen ConfigExternalOpen = nullptr;
ptr_ConfigExternalClose ConfigExternalClose = nullptr;

/* definitions of pointers to Core video extension functions */
ptr_VidExt_Init                  CoreVideo_Init = nullptr;
ptr_VidExt_Quit                  CoreVideo_Quit = nullptr;
ptr_VidExt_ListFullscreenModes   CoreVideo_ListFullscreenModes = nullptr;
ptr_VidExt_ListFullscreenRates   CoreVideo_ListFullscreenRates = nullptr;
ptr_VidExt_SetVideoMode          CoreVideo_SetVideoMode = nullptr;
ptr_VidExt_SetVideoModeWithRate  CoreVideo_SetVideoModeWithRate = nullptr;
ptr_VidExt_SetCaption            CoreVideo_SetCaption = nullptr;
ptr_VidExt_ToggleFullScreen      CoreVideo_ToggleFullScreen = nullptr;
ptr_VidExt_ResizeWindow          CoreVideo_ResizeWindow = nullptr;
ptr_VidExt_GL_GetProcAddress     CoreVideo_GL_GetProcAddress = nullptr;
ptr_VidExt_GL_SetAttribute       CoreVideo_GL_SetAttribute = nullptr;
ptr_VidExt_GL_GetAttribute       CoreVideo_GL_GetAttribute = nullptr;
ptr_VidExt_GL_SwapBuffers        CoreVideo_GL_SwapBuffers = nullptr;
ptr_VidExt_GL_GetDefaultFramebuffer CoreVideo_GL_GetDefaultFramebuffer = nullptr;

ptr_PluginGetVersion             CoreGetVersion = nullptr;

void*                            CoreDebugCallbackContext = nullptr;
ptr_DebugCallback                CoreDebugCallback        = nullptr;

const unsigned int* rdram_size = nullptr;

void (*renderCallback)(int) = nullptr;

// VR per game settings: the frontend's section for the game in the core config
static ptr_ConfigListSections s_ConfigListSections = nullptr;
static ptr_ConfigGetParameter s_ConfigGetParameter = nullptr;
static ptr_ConfigSetParameter s_ConfigSetParameter = nullptr;
static ptr_CoreDoCommand s_CoreDoCommand = nullptr;

static bool _sameSectionName(const char * _a, const char * _b)
{
	for (; *_a != 0 && *_b != 0; ++_a, ++_b) {
		if (std::tolower(static_cast<unsigned char>(*_a)) != std::tolower(static_cast<unsigned char>(*_b)))
			return false;
	}
	return *_a == *_b;
}

// Opening a section creates it: to read, only one that exists
static m64p_handle _openGameSection(const std::string & _section, bool _create)
{
	if (_section.empty() || ConfigOpenSection == nullptr || s_ConfigListSections == nullptr)
		return nullptr;
	if (!_create) {
		struct Search { const char * name; bool found; } search = { _section.c_str(), false };
		s_ConfigListSections(&search, [](void * _context, const char * _name) {
			Search * pSearch = static_cast<Search *>(_context);
			pSearch->found = pSearch->found || _sameSectionName(pSearch->name, _name);
		});
		if (!search.found)
			return nullptr;
	}
	m64p_handle handle = nullptr;
	return ConfigOpenSection(_section.c_str(), &handle) == M64ERR_SUCCESS ? handle : nullptr;
}

m64p_error PluginAPI::PluginStartup(m64p_dynlib_handle _CoreLibHandle, void* Context, void (*DebugCallback)(void *, int, const char *))
{
	CoreDebugCallbackContext = Context;
	CoreDebugCallback = DebugCallback;

	ConfigGetSharedDataFilepath = (ptr_ConfigGetSharedDataFilepath)	DLSYM(_CoreLibHandle, "ConfigGetSharedDataFilepath");
	ConfigGetUserConfigPath = (ptr_ConfigGetUserConfigPath)	DLSYM(_CoreLibHandle, "ConfigGetUserConfigPath");
	ConfigGetUserCachePath = (ptr_ConfigGetUserCachePath)DLSYM(_CoreLibHandle, "ConfigGetUserCachePath");
	ConfigGetUserDataPath = (ptr_ConfigGetUserDataPath)DLSYM(_CoreLibHandle, "ConfigGetUserDataPath");

	ConfigOpenSection = (ptr_ConfigOpenSection)DLSYM(_CoreLibHandle, "ConfigOpenSection");
	ConfigDeleteSection = (ptr_ConfigDeleteSection)DLSYM(_CoreLibHandle, "ConfigDeleteSection");
	ConfigSaveSection = (ptr_ConfigSaveSection)DLSYM(_CoreLibHandle, "ConfigSaveSection");
	ConfigSaveFile = (ptr_ConfigSaveFile)DLSYM(_CoreLibHandle, "ConfigSaveFile");
	ConfigSetDefaultInt = (ptr_ConfigSetDefaultInt)DLSYM(_CoreLibHandle, "ConfigSetDefaultInt");
	ConfigSetDefaultFloat = (ptr_ConfigSetDefaultFloat)DLSYM(_CoreLibHandle, "ConfigSetDefaultFloat");
	ConfigSetDefaultBool = (ptr_ConfigSetDefaultBool)DLSYM(_CoreLibHandle, "ConfigSetDefaultBool");
	ConfigSetDefaultString = (ptr_ConfigSetDefaultString)DLSYM(_CoreLibHandle, "ConfigSetDefaultString");
	ConfigGetParamInt = (ptr_ConfigGetParamInt)DLSYM(_CoreLibHandle, "ConfigGetParamInt");
	ConfigGetParamFloat = (ptr_ConfigGetParamFloat)DLSYM(_CoreLibHandle, "ConfigGetParamFloat");
	ConfigGetParamBool = (ptr_ConfigGetParamBool)DLSYM(_CoreLibHandle, "ConfigGetParamBool");
	ConfigGetParamString = (ptr_ConfigGetParamString)DLSYM(_CoreLibHandle, "ConfigGetParamString");
	ConfigExternalGetParameter = (ptr_ConfigExternalGetParameter)DLSYM(_CoreLibHandle, "ConfigExternalGetParameter");
	ConfigExternalOpen = (ptr_ConfigExternalOpen)DLSYM(_CoreLibHandle, "ConfigExternalOpen");
	ConfigExternalClose = (ptr_ConfigExternalClose)DLSYM(_CoreLibHandle, "ConfigExternalClose");

	/* Get the core Video Extension function pointers from the library handle */
	CoreVideo_Init = (ptr_VidExt_Init) DLSYM(_CoreLibHandle, "VidExt_Init");
	CoreVideo_Quit = (ptr_VidExt_Quit) DLSYM(_CoreLibHandle, "VidExt_Quit");
	CoreVideo_ListFullscreenModes = (ptr_VidExt_ListFullscreenModes) DLSYM(_CoreLibHandle, "VidExt_ListFullscreenModes");
	CoreVideo_ListFullscreenRates = (ptr_VidExt_ListFullscreenRates) DLSYM(_CoreLibHandle, "VidExt_ListFullscreenRates");
	CoreVideo_SetVideoMode = (ptr_VidExt_SetVideoMode) DLSYM(_CoreLibHandle, "VidExt_SetVideoMode");
	CoreVideo_SetVideoModeWithRate = (ptr_VidExt_SetVideoModeWithRate) DLSYM(_CoreLibHandle, "VidExt_SetVideoModeWithRate");
	CoreVideo_SetCaption = (ptr_VidExt_SetCaption) DLSYM(_CoreLibHandle, "VidExt_SetCaption");
	CoreVideo_ToggleFullScreen = (ptr_VidExt_ToggleFullScreen) DLSYM(_CoreLibHandle, "VidExt_ToggleFullScreen");
	CoreVideo_ResizeWindow = (ptr_VidExt_ResizeWindow) DLSYM(_CoreLibHandle, "VidExt_ResizeWindow");
	CoreVideo_GL_GetProcAddress = (ptr_VidExt_GL_GetProcAddress) DLSYM(_CoreLibHandle, "VidExt_GL_GetProcAddress");
	CoreVideo_GL_SetAttribute = (ptr_VidExt_GL_SetAttribute) DLSYM(_CoreLibHandle, "VidExt_GL_SetAttribute");
	CoreVideo_GL_GetAttribute = (ptr_VidExt_GL_GetAttribute) DLSYM(_CoreLibHandle, "VidExt_GL_GetAttribute");
	CoreVideo_GL_SwapBuffers = (ptr_VidExt_GL_SwapBuffers) DLSYM(_CoreLibHandle, "VidExt_GL_SwapBuffers");
	CoreVideo_GL_GetDefaultFramebuffer = (ptr_VidExt_GL_GetDefaultFramebuffer) DLSYM(_CoreLibHandle, "VidExt_GL_GetDefaultFramebuffer");

	// OpenXR: present only when the core exports all of these
	vr::CoreApi & vrApi = vr::coreApi();
	vrApi.IsEnabled = (ptr_VR_IsEnabled) DLSYM(_CoreLibHandle, "VR_IsEnabled");
	vrApi.Init = (ptr_VR_Init) DLSYM(_CoreLibHandle, "VR_Init");
	vrApi.Shutdown = (ptr_VR_Shutdown) DLSYM(_CoreLibHandle, "VR_Shutdown");
	vrApi.GetState = (ptr_VR_GetState) DLSYM(_CoreLibHandle, "VR_GetState");
	vrApi.GetFrame = (ptr_VR_GetFrame) DLSYM(_CoreLibHandle, "VR_GetFrame");
	vrApi.AcquireImage = (ptr_VR_AcquireImage) DLSYM(_CoreLibHandle, "VR_AcquireImage");
	vrApi.ReleaseImage = (ptr_VR_ReleaseImage) DLSYM(_CoreLibHandle, "VR_ReleaseImage");
	vrApi.Submit = (ptr_VR_Submit) DLSYM(_CoreLibHandle, "VR_Submit");
	vrApi.Recenter = (ptr_VR_Recenter) DLSYM(_CoreLibHandle, "VR_Recenter");
	vrApi.ReadSettings = [](vr::Settings & _settings) {
		m64p_handle section = nullptr;
		if (ConfigOpenSection == nullptr || ConfigOpenSection("VR", &section) != M64ERR_SUCCESS || section == nullptr)
			return;
		_settings.screenStereo = ConfigGetParamBool(section, "ScreenStereo") != 0;
		_settings.screenDepth = ConfigGetParamFloat(section, "ScreenDepth");
		_settings.screenConvergence = ConfigGetParamFloat(section, "ScreenConvergence");
		_settings.flatMode = ConfigGetParamInt(section, "FlatMode");
	};
	vrApi.UserConfigPath = []() -> const char * {
		return ConfigGetUserConfigPath != nullptr ? ConfigGetUserConfigPath() : nullptr;
	};
	vrApi.GetProcAddress = [](const char * _name) -> void * {
		return CoreVideo_GL_GetProcAddress != nullptr ? reinterpret_cast<void *>(CoreVideo_GL_GetProcAddress(_name)) : nullptr;
	};
	s_ConfigListSections = (ptr_ConfigListSections) DLSYM(_CoreLibHandle, "ConfigListSections");
	s_ConfigGetParameter = (ptr_ConfigGetParameter) DLSYM(_CoreLibHandle, "ConfigGetParameter");
	s_ConfigSetParameter = (ptr_ConfigSetParameter) DLSYM(_CoreLibHandle, "ConfigSetParameter");
	s_CoreDoCommand = (ptr_CoreDoCommand) DLSYM(_CoreLibHandle, "CoreDoCommand");
	vrApi.GameSection = []() -> std::string {
		if (s_CoreDoCommand == nullptr)
			return std::string();
		// The core copies at most its own size of the settings
		union { m64p_rom_settings settings; char bytes[1024]; } buffer;
		std::memset(&buffer, 0, sizeof(buffer));
		if (s_CoreDoCommand(M64CMD_ROM_GET_SETTINGS, sizeof(buffer), &buffer) != M64ERR_SUCCESS)
			return std::string();
		buffer.settings.MD5[sizeof(buffer.settings.MD5) - 1] = 0;
		return std::string(buffer.settings.MD5);
	};
	vrApi.GetGameFloat = [](const std::string & _section, const char * _key, float & _value) -> bool {
		const m64p_handle section = _openGameSection(_section, false);
		float value = 0.0f;
		if (section == nullptr || s_ConfigGetParameter == nullptr ||
			s_ConfigGetParameter(section, _key, M64TYPE_FLOAT, &value, sizeof(value)) != M64ERR_SUCCESS)
			return false;
		_value = value;
		return true;
	};
	vrApi.GetGameString = [](const std::string & _section, const char * _key, std::string & _value) -> bool {
		const m64p_handle section = _openGameSection(_section, false);
		char value[256] = {};
		if (section == nullptr || s_ConfigGetParameter == nullptr ||
			s_ConfigGetParameter(section, _key, M64TYPE_STRING, value, sizeof(value)) != M64ERR_SUCCESS)
			return false;
		value[sizeof(value) - 1] = 0;
		_value = value;
		return true;
	};
	vrApi.SetGameFloat = [](const std::string & _section, const char * _key, float _value) {
		const m64p_handle section = _openGameSection(_section, true);
		if (section != nullptr && s_ConfigSetParameter != nullptr)
			s_ConfigSetParameter(section, _key, M64TYPE_FLOAT, &_value);
	};
	vrApi.SetGameString = [](const std::string & _section, const char * _key, const char * _value) {
		const m64p_handle section = _openGameSection(_section, true);
		if (section != nullptr && s_ConfigSetParameter != nullptr)
			s_ConfigSetParameter(section, _key, M64TYPE_STRING, _value);
	};
	vrApi.SaveGameSection = [](const std::string & _section) {
		if (!_section.empty() && ConfigSaveSection != nullptr)
			ConfigSaveSection(_section.c_str());
	};

	CoreGetVersion = (ptr_PluginGetVersion) DLSYM(_CoreLibHandle, "PluginGetVersion");

#ifndef M64P_GLIDENUI
	if (Config_SetDefault()) {
		config.version = ConfigGetParamInt(g_configVideoGliden64, "configVersion");
		if (config.version != CONFIG_VERSION_CURRENT) {
			ConfigDeleteSection("Video-GLideN64");
			ConfigSaveFile();
			Config_SetDefault();
		}
	}
#endif // M64P_GLIDENUI

	return M64ERR_SUCCESS;
}

#ifdef M64P_GLIDENUI
m64p_error PluginAPI::PluginConfig(void* parent)
{
	Config_DoConfig(parent);
	// the VR menu's Graphics tab shows the saved values again
	vr::Graphics::get().filesChanged();
	return M64ERR_SUCCESS;
}
#endif // M64P_GLIDENUI

m64p_error PluginAPI::PluginShutdown()
{
#ifdef RSPTHREAD
	_callAPICommand(acRomClosed);
	delete m_pRspThread;
	m_pRspThread = nullptr;
#endif
	return M64ERR_SUCCESS;
}

m64p_error PluginAPI::PluginGetVersion(
	m64p_plugin_type * _PluginType,
	int * _PluginVersion,
	int * _APIVersion,
	const char ** _PluginNamePtr,
	int * _Capabilities
)
{
	/* set version info */
	if (_PluginType != nullptr)
		*_PluginType = M64PLUGIN_GFX;

	if (_PluginVersion != nullptr)
		*_PluginVersion = PLUGIN_VERSION;

	if (_APIVersion != nullptr)
		*_APIVersion = VIDEO_PLUGIN_API_VERSION;

	if (_PluginNamePtr != nullptr)
		*_PluginNamePtr = pluginNameWithRevision;

	if (_Capabilities != nullptr)
	{
		*_Capabilities = 0;
	}

	return M64ERR_SUCCESS;
}

void PluginAPI::SetRenderingCallback(void (*callback)(int))
{
	renderCallback = callback;
}

void PluginAPI::ResizeVideoOutput(int _Width, int _Height)
{
	dwnd().setWindowSize(_Width, _Height);
}

void PluginAPI::ReadScreen2(void * _dest, int * _width, int * _height, int _front)
{
	dwnd().readScreen2(_dest, _width, _height, _front);
}
