/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef ISSUEREPORT_PATHS_HPP
#define ISSUEREPORT_PATHS_HPP

// The reports keep their paths as UTF-8 strings (report.folder): to and from std::filesystem.

#include <filesystem>
#include <string>

namespace IssueReport
{
std::filesystem::path ToPath(const std::string& utf8);
// with '/' separators
std::string ToUtf8(const std::filesystem::path& path);
} // namespace IssueReport

#endif // ISSUEREPORT_PATHS_HPP
