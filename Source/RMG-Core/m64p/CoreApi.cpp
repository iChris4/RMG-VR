/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2026 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "CoreApi.hpp"
#include "Macros.hpp"

using namespace m64p;

CoreApi::CoreApi(void)
{
    this->Unhook();
}

CoreApi::~CoreApi(void)
{
}

bool CoreApi::Hook(m64p_dynlib_handle handle)
{
    this->errorMessage = "CoreApi::Hook Failed: ";

    HOOK_FUNC(handle, Core, Startup);
    HOOK_FUNC(handle, Core, Shutdown);
    HOOK_FUNC(handle, Core, AttachPlugin);
    HOOK_FUNC(handle, Core, DetachPlugin);
    HOOK_FUNC(handle, Core, DoCommand);
    HOOK_FUNC(handle, Core, OverrideVidExt);
    HOOK_FUNC(handle, Core, AddCheat);
    HOOK_FUNC(handle, Core, CheatEnabled);
    HOOK_FUNC(handle, Core, GetRomSettings);
    HOOK_FUNC(handle, Core, GetAPIVersions);
    HOOK_FUNC(handle, Core, ErrorMessage);

    this->VRIsEnabled = reinterpret_cast<ptr_VR_IsEnabled>(CoreGetLibrarySymbol(handle, "VR_IsEnabled"));
    this->VRRecenter = reinterpret_cast<ptr_VR_Recenter>(CoreGetLibrarySymbol(handle, "VR_Recenter"));
    this->VRGetState = reinterpret_cast<ptr_VR_GetState>(CoreGetLibrarySymbol(handle, "VR_GetState"));
    this->AgentSetTick = reinterpret_cast<ptr_Agent_SetTick>(CoreGetLibrarySymbol(handle, "Agent_SetTick"));
    this->AgentGetCounters = reinterpret_cast<ptr_Agent_GetCounters>(CoreGetLibrarySymbol(handle, "Agent_GetCounters"));
    this->AgentReadScreen = reinterpret_cast<ptr_Agent_ReadScreen>(CoreGetLibrarySymbol(handle, "Agent_ReadScreen"));
    this->AgentSetPad = reinterpret_cast<ptr_Agent_SetPad>(CoreGetLibrarySymbol(handle, "Agent_SetPad"));
    this->AgentGetMemoryInfo = reinterpret_cast<ptr_Agent_GetMemoryInfo>(CoreGetLibrarySymbol(handle, "Agent_GetMemoryInfo"));
    this->AgentReadMemory = reinterpret_cast<ptr_Agent_ReadMemory>(CoreGetLibrarySymbol(handle, "Agent_ReadMemory"));
    this->AgentWriteMemory = reinterpret_cast<ptr_Agent_WriteMemory>(CoreGetLibrarySymbol(handle, "Agent_WriteMemory"));
    this->AgentGetCpuEmulator = reinterpret_cast<ptr_Agent_GetCpuEmulator>(CoreGetLibrarySymbol(handle, "Agent_GetCpuEmulator"));
    this->AgentSetCpuEmulator = reinterpret_cast<ptr_Agent_SetCpuEmulator>(CoreGetLibrarySymbol(handle, "Agent_SetCpuEmulator"));
    this->AgentVirtualToPhysical = reinterpret_cast<ptr_Agent_VirtualToPhysical>(CoreGetLibrarySymbol(handle, "Agent_VirtualToPhysical"));
    this->AgentReadVirtual = reinterpret_cast<ptr_Agent_ReadVirtual>(CoreGetLibrarySymbol(handle, "Agent_ReadVirtual"));
    this->AgentDebugEnable = reinterpret_cast<ptr_Agent_DebugEnable>(CoreGetLibrarySymbol(handle, "Agent_DebugEnable"));
    this->AgentDebugAddBreakpoint = reinterpret_cast<ptr_Agent_DebugAddBreakpoint>(CoreGetLibrarySymbol(handle, "Agent_DebugAddBreakpoint"));
    this->AgentDebugRemoveBreakpoint = reinterpret_cast<ptr_Agent_DebugRemoveBreakpoint>(CoreGetLibrarySymbol(handle, "Agent_DebugRemoveBreakpoint"));
    this->AgentDebugListBreakpoints = reinterpret_cast<ptr_Agent_DebugListBreakpoints>(CoreGetLibrarySymbol(handle, "Agent_DebugListBreakpoints"));
    this->AgentDebugReadHits = reinterpret_cast<ptr_Agent_DebugReadHits>(CoreGetLibrarySymbol(handle, "Agent_DebugReadHits"));
    this->AgentDebugGetState = reinterpret_cast<ptr_Agent_DebugGetState>(CoreGetLibrarySymbol(handle, "Agent_DebugGetState"));
    this->AgentDebugContinue = reinterpret_cast<ptr_Agent_DebugContinue>(CoreGetLibrarySymbol(handle, "Agent_DebugContinue"));
    this->AgentDebugBreak = reinterpret_cast<ptr_Agent_DebugBreak>(CoreGetLibrarySymbol(handle, "Agent_DebugBreak"));
    this->AgentDebugGetRegisters = reinterpret_cast<ptr_Agent_DebugGetRegisters>(CoreGetLibrarySymbol(handle, "Agent_DebugGetRegisters"));
    this->AgentDebugSetRegister = reinterpret_cast<ptr_Agent_DebugSetRegister>(CoreGetLibrarySymbol(handle, "Agent_DebugSetRegister"));
    this->AgentDebugProfile = reinterpret_cast<ptr_Agent_DebugProfile>(CoreGetLibrarySymbol(handle, "Agent_DebugProfile"));
    this->AgentDebugReadProfile = reinterpret_cast<ptr_Agent_DebugReadProfile>(CoreGetLibrarySymbol(handle, "Agent_DebugReadProfile"));
    this->AgentDebugDisassemble = reinterpret_cast<ptr_Agent_DebugDisassemble>(CoreGetLibrarySymbol(handle, "Agent_DebugDisassemble"));
    this->AgentSetVRHead = reinterpret_cast<ptr_Agent_SetVRHead>(CoreGetLibrarySymbol(handle, "Agent_SetVRHead"));
    this->AgentSetVRHands = reinterpret_cast<ptr_Agent_SetVRHands>(CoreGetLibrarySymbol(handle, "Agent_SetVRHands"));
    this->AgentGetVRInfo = reinterpret_cast<ptr_Agent_GetVRInfo>(CoreGetLibrarySymbol(handle, "Agent_GetVRInfo"));
    this->AgentSetEyeCapture = reinterpret_cast<ptr_Agent_SetEyeCapture>(CoreGetLibrarySymbol(handle, "Agent_SetEyeCapture"));
    this->AgentReadEye = reinterpret_cast<ptr_Agent_ReadEye>(CoreGetLibrarySymbol(handle, "Agent_ReadEye"));
    this->AgentSetInputHook = reinterpret_cast<ptr_Agent_SetInputHook>(CoreGetLibrarySymbol(handle, "Agent_SetInputHook"));
    this->AgentReadEyeScaled = reinterpret_cast<ptr_Agent_ReadEyeScaled>(CoreGetLibrarySymbol(handle, "Agent_ReadEyeScaled"));
    this->VRMenuSetCallback = reinterpret_cast<ptr_VR_MenuSetCallback>(CoreGetLibrarySymbol(handle, "VR_MenuSetCallback"));
    this->VRMenuSetOpen = reinterpret_cast<ptr_VR_MenuSetOpen>(CoreGetLibrarySymbol(handle, "VR_MenuSetOpen"));
    this->VRMenuSetPick = reinterpret_cast<ptr_VR_MenuSetPick>(CoreGetLibrarySymbol(handle, "VR_MenuSetPick"));
    this->VRMenuShowToast = reinterpret_cast<ptr_VR_MenuShowToast>(CoreGetLibrarySymbol(handle, "VR_MenuShowToast"));
    this->VRMenuPulse = reinterpret_cast<ptr_VR_MenuPulse>(CoreGetLibrarySymbol(handle, "VR_MenuPulse"));
    this->VRMenuSetCapture = reinterpret_cast<ptr_VR_MenuSetCapture>(CoreGetLibrarySymbol(handle, "VR_MenuSetCapture"));
    this->AgentSetVRAim = reinterpret_cast<ptr_Agent_SetVRAim>(CoreGetLibrarySymbol(handle, "Agent_SetVRAim"));
    this->AgentGetVRMenu = reinterpret_cast<ptr_Agent_GetVRMenu>(CoreGetLibrarySymbol(handle, "Agent_GetVRMenu"));
    this->AgentReadVRMenu = reinterpret_cast<ptr_Agent_ReadVRMenu>(CoreGetLibrarySymbol(handle, "Agent_ReadVRMenu"));

    this->handle = handle;
    this->hooked = true;
    return true;
}

bool CoreApi::Unhook(void)
{
    UNHOOK_FUNC(Core, Startup);
    UNHOOK_FUNC(Core, Shutdown);
    UNHOOK_FUNC(Core, AttachPlugin);
    UNHOOK_FUNC(Core, DetachPlugin);
    UNHOOK_FUNC(Core, DoCommand);
    UNHOOK_FUNC(Core, OverrideVidExt);
    UNHOOK_FUNC(Core, AddCheat);
    UNHOOK_FUNC(Core, CheatEnabled);
    UNHOOK_FUNC(Core, GetRomSettings);
    UNHOOK_FUNC(Core, GetAPIVersions);
    UNHOOK_FUNC(Core, ErrorMessage);
    this->VRIsEnabled = nullptr;
    this->VRRecenter = nullptr;
    this->VRGetState = nullptr;
    this->AgentSetTick = nullptr;
    this->AgentGetCounters = nullptr;
    this->AgentReadScreen = nullptr;
    this->AgentSetPad = nullptr;
    this->AgentGetMemoryInfo = nullptr;
    this->AgentReadMemory = nullptr;
    this->AgentWriteMemory = nullptr;
    this->AgentGetCpuEmulator = nullptr;
    this->AgentSetCpuEmulator = nullptr;
    this->AgentVirtualToPhysical = nullptr;
    this->AgentReadVirtual = nullptr;
    this->AgentDebugEnable = nullptr;
    this->AgentDebugAddBreakpoint = nullptr;
    this->AgentDebugRemoveBreakpoint = nullptr;
    this->AgentDebugListBreakpoints = nullptr;
    this->AgentDebugReadHits = nullptr;
    this->AgentDebugGetState = nullptr;
    this->AgentDebugContinue = nullptr;
    this->AgentDebugBreak = nullptr;
    this->AgentDebugGetRegisters = nullptr;
    this->AgentDebugSetRegister = nullptr;
    this->AgentDebugProfile = nullptr;
    this->AgentDebugReadProfile = nullptr;
    this->AgentDebugDisassemble = nullptr;
    this->AgentSetVRHead = nullptr;
    this->AgentSetVRHands = nullptr;
    this->AgentGetVRInfo = nullptr;
    this->AgentSetEyeCapture = nullptr;
    this->AgentReadEye = nullptr;
    this->AgentSetInputHook = nullptr;
    this->AgentReadEyeScaled = nullptr;
    this->VRMenuSetCallback = nullptr;
    this->VRMenuSetOpen = nullptr;
    this->VRMenuSetPick = nullptr;
    this->VRMenuShowToast = nullptr;
    this->VRMenuPulse = nullptr;
    this->VRMenuSetCapture = nullptr;
    this->AgentSetVRAim = nullptr;
    this->AgentGetVRMenu = nullptr;
    this->AgentReadVRMenu = nullptr;

    this->handle = nullptr;
    this->hooked = false;
    return true;
}

bool CoreApi::IsHooked(void)
{
    return this->hooked;
}

m64p_dynlib_handle CoreApi::GetHandle(void)
{
    return this->handle;
}

std::string CoreApi::GetLastError(void)
{
    return this->errorMessage;
}
