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

// Screenshots: the picture in RMG's window, or the pictures the headset shows (each eye).

#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Error.hpp>

#include <QImage>

#include <algorithm>
#include <cstring>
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

ToolResult DesktopScreenshot(int max_width, const std::string& caption)
{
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
    ToolResult result = ToolResult::Text(std::format("{}{}Screenshot {}x{} (window {}x{}). {}", caption,
                                                     caption.empty() ? "" : "\n", width, height, picture->width,
                                                     picture->height, DescribeEmulationState()));
    result.AddImagePng(png);
    return result;
}

struct Eyes
{
    CoreAgentEyePicture picture[2];
    std::string error;
};

const char* LayerText(int layer)
{
    switch (layer)
    {
    case 1:
        return "projection layer";
    case 2:
        return "screen quad (mono: both eyes see the left picture)";
    case 3:
        return "screen quad (stereo)";
    default:
        return "no layer";
    }
}

ToolResult EyeScreenshot(int first, int last, int max_width, const std::string& caption)
{
    CoreAgentVRInfo info;
    if (!CoreAgentGetVRInfo(info))
    {
        throw ToolError(CoreGetError());
    }
    // Running: a picture drawn after this call began, with views located after it (games draw one to
    // three frames ahead of the picture on screen); copies start with an agent's first call.
    // Paused: the last one, the one the headset shows.
    if (!IsPaused())
    {
        const u64 before = info.captured;
        const u64 target = info.frameId + 2;
        WaitUntil(
            [&] {
                return CoreAgentGetVRInfo(info) && info.captured > before &&
                       (info.capturedFrameId == 0 || info.capturedFrameId >= target);
            },
            1500ms);
    }
    if (info.captured == 0 || (IsPaused() && info.captured < info.pictures))
    {
        // copies run from an agent's call to ten minutes after its last one
        throw ToolError("The picture in the headset was drawn while no agent was working, so it was not copied "
                        "(the game was paused before this call). Draw one: screenshot advance=true, "
                        "advance_frames 1, or resume.");
    }

    const Eyes eyes = RunOnEmuThread<Eyes>([&] {
        Eyes read;
        for (int eye = first; eye <= last; eye++)
        {
            if (!CoreAgentReadEye(eye, read.picture[eye]))
            {
                read.error = CoreGetError();
                break;
            }
        }
        return read;
    });
    if (!eyes.error.empty())
    {
        throw ToolError("The eye pictures could not be read: " + eyes.error);
    }

    // each eye scaled to max_width, side by side with a gap
    constexpr int GAP = 8;
    std::vector<QImage> images;
    for (int eye = first; eye <= last; eye++)
    {
        const CoreAgentEyePicture& picture = eyes.picture[eye];
        QImage image(picture.rgb.data(), picture.width, picture.height, picture.width * 3, QImage::Format_RGB888);
        if (picture.width > max_width)
        {
            image = image.scaledToWidth(max_width, Qt::SmoothTransformation);
        }
        else
        {
            image = image.copy();
        }
        images.push_back(std::move(image));
    }
    int width = 0;
    int height = 0;
    for (const QImage& image : images)
    {
        width += image.width() + (width > 0 ? GAP : 0);
        height = std::max(height, image.height());
    }
    std::vector<u8> rgb(static_cast<size_t>(width) * static_cast<size_t>(height) * 3, 0);
    int x = 0;
    for (const QImage& image : images)
    {
        const QImage converted = image.convertToFormat(QImage::Format_RGB888);
        for (int y = 0; y < converted.height(); y++)
        {
            std::memcpy(rgb.data() + (static_cast<size_t>(y) * width + x) * 3, converted.constScanLine(y),
                        static_cast<size_t>(converted.width()) * 3);
        }
        x += converted.width() + GAP;
    }
    int png_width = 0;
    int png_height = 0;
    const std::vector<u8> png = EncodePng(rgb, width, height, width, &png_width, &png_height);

    const CoreAgentEyePicture& shown = eyes.picture[first];
    const std::string which = first == last ? (first == 0 ? "Left eye" : "Right eye") : "Left and right eyes";
    ToolResult result = ToolResult::Text(std::format(
        "{}{}{}: picture {} in a {}, each {}x{} of {}x{}, as the headset shows it (gamma-encoded). {}\n{}", caption,
        caption.empty() ? "" : "\n", which, shown.picture, LayerText(shown.layer), images.front().width(),
        images.front().height(), shown.width, shown.height, DescribeEmulationState(), DescribeVRSession()));
    result.AddImagePng(png);
    return result;
}

ToolResult Screenshot(const ToolArgs& args)
{
    RequireGame();
    RequireAgentCore();
    const int max_width = static_cast<int>(std::clamp<s64>(args.GetInt("max_width", 640), 64, 3840));
    const std::string eyes = args.GetString("eyes", "auto");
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
    return TakeScreenshot(eyes, max_width, {});
}
} // namespace

ToolResult TakeScreenshot(const std::string& eyes, int max_width, const std::string& caption)
{
    const bool vr = HasVRPictures();
    if (eyes == "desktop" || (eyes == "auto" && !vr))
    {
        return DesktopScreenshot(max_width, caption);
    }
    if (eyes != "auto" && eyes != "left" && eyes != "right" && eyes != "both")
    {
        throw ToolError("eyes is auto, desktop, left, right or both.");
    }
    if (!vr)
    {
        throw ToolError("No VR session shows pictures (get_status): eyes=desktop, or auto, takes RMG's window.");
    }
    const int first = eyes == "right" ? 1 : 0;
    const int last = eyes == "left" ? 0 : 1;
    return EyeScreenshot(first, last, max_width, caption);
}

void RegisterScreenshotTools(ToolRegistry& registry)
{
    registry.Add({.name = "screenshot",
                  .title = "Screenshot",
                  .description = "Returns a PNG of the game. In a VR session (headset or simulated) by default "
                                 "both eye pictures side by side, as the headset shows them; eyes=desktop gives "
                                 "RMG's window instead (what the video plugin mirrors there). Each picture is "
                                 "scaled down to max_width (640 is about 450 tokens per picture). Works while "
                                 "paused, and while another call runs (without advance): a screenshot sent during "
                                 "a long call shows the game at that moment.",
                  .input_schema = Schema()
                                      .String("eyes", "auto (default: both eyes in a VR session, else the window), "
                                                      "desktop, left, right or both.",
                                              {"auto", "desktop", "left", "right", "both"})
                                      .Integer("max_width", "Maximum width per picture in pixels (default 640).", 64, 3840)
                                      .Boolean("advance", "Step one frame first (paused or not).")
                                      .Build(),
                  .read_only = true,
                  .anytime = true,
                  .handler = Screenshot});
}
} // namespace Agent
