/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>
#include <string_view>

class CDateTime;

namespace PVR
{
class CPVRRecordingsPath
{
public:
  static const std::string PATH_RECORDINGS;
  static const std::string PATH_ACTIVE_TV_RECORDINGS;
  static const std::string PATH_ACTIVE_RADIO_RECORDINGS;
  static const std::string PATH_DELETED_TV_RECORDINGS;
  static const std::string PATH_DELETED_RADIO_RECORDINGS;

  explicit CPVRRecordingsPath(const std::string& strPath);
  CPVRRecordingsPath(bool bDeleted, bool bRadio);
  CPVRRecordingsPath(bool bDeleted,
                     bool bRadio,
                     std::string_view strDirectory,
                     std::string_view strTitle,
                     int iSeason,
                     int iEpisode,
                     int iYear,
                     std::string_view strSubtitle,
                     std::string_view strChannelName,
                     const CDateTime& recordingTime,
                     std::string_view strId);

  /*!
   * @brief Encode a recording directory path into a URL path prefix ending in '/'.
   * @return The encoded directory prefix, or an empty string for an empty directory.
   */
  static std::string EncodeDirectoryPath(std::string_view strDirectory);

  bool IsValid() const { return m_bValid; }

  const std::string& AsString() const& { return m_path; }
  std::string AsString() && { return std::move(m_path); }

  bool IsRecordingsRoot() const { return m_bRoot; }
  bool IsActive() const { return m_bActive; }
  bool IsDeleted() const { return !IsActive(); }
  bool IsRadio() const { return m_bRadio; }
  bool IsTV() const { return !IsRadio(); }
  std::string GetUnescapedDirectoryPath() const;
  std::string GetUnescapedSubDirectoryPath(std::string_view strPath) const;

  std::string GetTitle() const;
  void AppendSegment(const std::string& strSegment);

private:
  static std::string_view TrimSlashes(std::string_view strString);
  size_t GetDirectoryPathPosition() const;

  bool m_bValid;
  bool m_bRoot;
  bool m_bActive;
  bool m_bRadio;
  std::string m_directoryPath;
  std::string m_params;
  std::string m_path;
};
} // namespace PVR
