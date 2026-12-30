/*
 *  Copyright (C) 2005-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>
#include <string_view>

namespace PVR
{

class CPVRCachedImage
{
public:
  CPVRCachedImage() = delete;
  ~CPVRCachedImage() = default;

  // The owner is not copied; the referenced string must outlive this object.
  explicit CPVRCachedImage(std::string_view owner);
  CPVRCachedImage(const std::string& clientImage, std::string_view owner);

  bool operator==(const CPVRCachedImage& right) const;

  const std::string& GetClientImage() const { return m_clientImage; }
  std::string GetLocalImage() const;

  void SetClientImage(const std::string& image);

  void SetOwner(std::string_view owner);

private:
  std::string m_clientImage;
  std::string_view m_owner;
};

} // namespace PVR
