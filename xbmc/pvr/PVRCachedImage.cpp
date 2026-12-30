/*
 *  Copyright (C) 2005-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRCachedImage.h"

#include "imagefiles/ImageFileURL.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

using namespace PVR;

CPVRCachedImage::CPVRCachedImage(std::string_view owner) : m_owner(owner)
{
}

CPVRCachedImage::CPVRCachedImage(const std::string& clientImage, std::string_view owner)
  : m_clientImage(clientImage),
    m_owner(owner)
{
}

bool CPVRCachedImage::operator==(const CPVRCachedImage& right) const
{
  return (this == &right) ||
         (m_clientImage == right.m_clientImage && m_owner == right.m_owner);
}

void CPVRCachedImage::SetClientImage(const std::string& image)
{
  if (StringUtils::StartsWith(image, "image://"))
  {
    CLog::LogF(LOGERROR, "Not allowed to call this method with an image URL");
    return;
  }

  if (m_owner.empty())
  {
    CLog::LogF(LOGERROR, "Empty owner");
    return;
  }

  m_clientImage = image;
}

void CPVRCachedImage::SetOwner(std::string_view owner)
{
  if (m_owner != owner)
    m_owner = owner;
}

std::string CPVRCachedImage::GetLocalImage() const
{
  if (m_clientImage.empty())
    return {};

  return IMAGE_FILES::URLFromFile(m_clientImage, std::string(m_owner));
}
