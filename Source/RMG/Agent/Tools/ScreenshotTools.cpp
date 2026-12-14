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

// Screenshots of the picture in RMG's window.

#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Error.hpp>

#include <algorithm>
#include <format>

namespace Agent
{
namespace
{
struct Picture
{
    std::vector<u8> rgb;
    int width = 0;
    int height = 0;
    std::string error;
};

Picture ReadScreen()
{
    Picture picture;
    if (!CoreAgentReadScreen(picture.rgb, picture.width, picture.height))
    {
        picture.error = CoreGetError();
    }
    return picture;
}

ToolResult Screenshot(const ToolArgs& args)
{
    RequireGame();
    RequireAgentCore();
    const int max_width = static_cast<int>(std::clamp<s64>(args.GetInt("max_width", 640), 64, 3840));
    if (args.GetBool("advance", false))
    {
        // a screenshot runs alongside other calls; a frame step would pause emulation under them
        if (const auto running = Server::Get().GetCallGate().GetRunning())
        {
            throw ToolError(std::format("{} is running: a screenshot taken meanwhile cannot step a frame. Call "
                                        "it without advance.",
                                        running->tool));
        }
        AdvanceFrames(1);
    }

    // Running: the next picture the video plugin presents. Paused, or when no picture comes
    // (a game that stopped drawing): the one on screen.
    std::optional<Picture> picture =
        EmuThread::Get().Run<Picture>(ReadScreen, 1500ms, EmuThread::When::Picture);
    if (!picture)
    {
        picture = RunOnEmuThread<Picture>(ReadScreen, EMU_JOB_TIMEOUT);
    }
    if (!picture->error.empty())
    {
        throw ToolError("The video plugin did not give the picture: " + picture->error);
    }

    int width = 0;
    int height = 0;
    const std::vector<u8> png = EncodePng(picture->rgb, picture->width, picture->height, max_width, &width, &height);
    ToolResult result = ToolResult::Text(std::format("Screenshot {}x{} (window {}x{}). {}", width, height,
                                                     picture->width, picture->height, DescribeEmulationState()));
    result.AddImagePng(png);
    return result;
}
} // namespace

void RegisterScreenshotTools(ToolRegistry& registry)
{
    registry.Add({.name = "screenshot",
                  .title = "Screenshot",
                  .description = "Returns the picture in RMG's window as a PNG: the game as the video plugin "
                                 "draws it on the desktop (in a VR session, what the desktop window mirrors). "
                                 "Images are scaled down to max_width (640 is about 450 tokens). Works while "
                                 "paused, and while another call runs (without advance): a screenshot sent "
                                 "during a long call shows the game at that moment.",
                  .input_schema = Schema()
                                      .Integer("max_width", "Maximum width in pixels (default 640).", 64, 3840)
                                      .Boolean("advance", "Step one frame first (paused or not).")
                                      .Build(),
                  .read_only = true,
                  .anytime = true,
                  .handler = Screenshot});
}
} // namespace Agent
