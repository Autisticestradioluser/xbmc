/*
 *  Copyright (C) 2005-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

class CTextureDatabase;

namespace PVR
{

struct PVRImagePattern
{
  PVRImagePattern(const std::string& _owner, const std::string& _path) : owner(_owner), path(_path)
  {
  }

  std::string owner;
  std::string path;
};

struct PVRImageEntry
{
  int textureId{0};
  std::string url;   // the image the entry was cached for
  std::string owner; // the owner (special type) the entry was cached under
};

class CPVRCachedImages
{
public:
  CPVRCachedImages();
  ~CPVRCachedImages();

  /*!
   * @brief Erase stale texture db entries and image files.
   * @param urlPatterns The URL patterns to fetch from texture database.
   * @param urlsToCheck The URLs to check for still being present in the texture db.
   * @param clearTextureForPath Whether to clear the path in texture database.
   * @return number of cleaned up images.
   */
  static int Cleanup(const std::vector<PVRImagePattern>& urlPatterns,
                     const std::vector<std::string>& urlsToCheck,
                     bool clearTextureForPath = false);

  /*!
   * @brief Fetch the texture db entries matching the given URL patterns.
   * @param urlPatterns The URL patterns to fetch from texture database.
   * @return The matching texture db entries, with unwrapped image URLs.
   */
  std::vector<PVRImageEntry> GetImages(const std::vector<PVRImagePattern>& urlPatterns);

  /*!
   * @brief Fetch the texture db entries whose image URL owner starts with the given prefix.
   * @param ownerPrefix The prefix of the owner (special type) of the image URLs.
   * @return The matching texture db entries, with unwrapped image URLs.
   */
  std::vector<PVRImageEntry> GetImagesByOwnerPrefix(std::string_view ownerPrefix);

  /*!
   * @brief Erase the cached image files of the given texture db entries.
   * @param entries The texture db entries to erase.
   * @param clearTextureForPath Whether to clear the path in texture database.
   * @return number of cleaned up images.
   */
  int ClearImages(const std::vector<PVRImageEntry>& entries, bool clearTextureForPath = false);

  /*!
   * @brief Erase stale texture db entries and image files, like Cleanup, reusing this
   *        object's open texture database.
   * @param urlPatterns The URL patterns to fetch from texture database.
   * @param urlsToCheck The URLs to check for still being present in the texture db.
   * @param clearTextureForPath Whether to clear the path in texture database.
   * @return number of cleaned up images.
   */
  int CleanupImages(const std::vector<PVRImagePattern>& urlPatterns,
                    const std::vector<std::string>& urlsToCheck,
                    bool clearTextureForPath = false);

private:
  bool EnsureDatabaseOpen();

  std::unique_ptr<CTextureDatabase> m_database;
};

} // namespace PVR
