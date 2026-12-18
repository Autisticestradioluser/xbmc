/*
 *  Copyright (C) 2022 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlayerUtils.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "application/ApplicationPlayer.h"
#include "cores/playercorefactory/PlayerCoreFactory.h"
#include "music/MusicUtils.h"
#include "utils/Variant.h"
#include "video/VideoFileItemClassify.h"
#include "video/guilib/VideoGUIUtils.h"

using namespace KODI;

bool CPlayerUtils::IsItemPlayable(const CFileItem& itemIn)
{
  const CFileItem item(itemIn.GetItemToPlay());

  // General
  if (item.IsParentFolder())
    return false;

  // Plugins
  if (item.IsPlugin() && item.GetProperty("isplayable").asBoolean())
    return true;

  // Music
  if (MUSIC_UTILS::IsItemPlayable(item))
    return true;

  // Movies / TV Shows / Music Videos
  if (VIDEO::UTILS::IsItemPlayable(item))
    return true;

  //! @todo add more types on demand.

  return false;
}

void CPlayerUtils::AdvanceTempoStep(const std::shared_ptr<CApplicationPlayer>& appPlayer,
                                    TempoStepChange change)
{
  const auto step = 0.1f;
  const auto currentTempo = appPlayer->GetPlayTempo();
  switch (change)
  {
    case TempoStepChange::INCREASE:
      appPlayer->SetTempo(currentTempo + step);
      break;
    case TempoStepChange::DECREASE:
      appPlayer->SetTempo(currentTempo - step);
      break;
  }
}

void CPlayerUtils::AdvancePlaySpeedStep(const std::shared_ptr<CApplicationPlayer>& appPlayer,
                                        PlaySpeedStepChange change)
{
  float speed = appPlayer->GetPlaySpeed();

  if (appPlayer->IsPlayingAudio())
  {
    // audio players only implement integer multipliers (PAPlayer truncates
    // fractional speeds internally), keep doubling for them
    if (change == PlaySpeedStepChange::DECREASE && speed == 1.0f)
      speed = -2.0f;
    else if (speed < 0.0f)
      speed *= (change == PlaySpeedStepChange::INCREASE) ? 0.5f : 2.0f;
    else
      speed *= (change == PlaySpeedStepChange::INCREASE) ? 2.0f : 0.5f;

    if (speed == -1.0f)
      speed = 1.0f;
  }
  else
  {
    // Step in 0.5x increments. Speeds strictly between -1.5x and 1.0x are not part of
    // the ladder (0.5x is owned by the slowmo toggle), step over that dead zone.
    speed += (change == PlaySpeedStepChange::INCREASE) ? 0.5f : -0.5f;
    if (speed > -1.5f && speed < 1.0f)
      speed = (change == PlaySpeedStepChange::INCREASE) ? 1.0f : -1.5f;
    // 1.5x lies inside the engine's tempo range and keeps audio playing only when
    // the tempo machinery is available - step over it otherwise
    else if (speed == 1.5f && !appPlayer->SupportsTempo())
      speed = (change == PlaySpeedStepChange::INCREASE) ? 2.0f : 1.0f;
  }

  if (speed > 32.0f || speed < -32.0f)
    speed = 1.0f;

  appPlayer->SetPlaySpeed(speed);
}

std::vector<std::string> CPlayerUtils::GetPlayersForItem(const CFileItem& item)
{
  const CPlayerCoreFactory& playerCoreFactory{CServiceBroker::GetPlayerCoreFactory()};

  std::vector<std::string> players;
  if (VIDEO::IsVideoDb(item))
  {
    //! @todo CPlayerCoreFactory and classes called from there do not handle dyn path correctly.
    CFileItem item2{item};
    item2.SetPath(item.GetDynPath());
    playerCoreFactory.GetPlayers(item2, players);
  }
  else
  {
    playerCoreFactory.GetPlayers(item, players);
  }

  return players;
}

bool CPlayerUtils::HasItemMultiplePlayers(const CFileItem& item)
{
  return GetPlayersForItem(item).size() > 1;
}
