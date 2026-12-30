/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIEPGGridContainerModel.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "pvr/PVRManager.h"
#include "pvr/channels/PVRChannel.h"
#include "pvr/epg/Epg.h"
#include "pvr/epg/EpgChannelData.h"
#include "pvr/epg/EpgContainer.h"
#include "pvr/epg/EpgInfoTag.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

using namespace PVR;

static const unsigned int GRID_START_PADDING = 30; // minutes

CGUIEPGGridContainerModel::CGUIEPGGridContainerModel(unsigned int minutesPerBlock)
  : m_minutesPerBlock(minutesPerBlock)
{
}

CGUIEPGGridContainerModel::CGUIEPGGridContainerModel(const CGUIEPGGridContainerModel& other)
  : m_minutesPerBlock(other.m_minutesPerBlock)
{
  std::unique_lock lock(other.m_critSection);

  m_epgItems = other.m_epgItems;
  m_gridStart = other.m_gridStart;
  m_gridEnd = other.m_gridEnd;
  m_channelItems = other.m_channelItems;
  m_channelIndexByUniqueId = other.m_channelIndexByUniqueId;
  m_rulerItems = other.m_rulerItems;
  m_gridIndex = other.m_gridIndex;
  m_blocks = other.m_blocks;
  m_fBlockSize = other.m_fBlockSize;
  m_firstActiveChannel = other.m_firstActiveChannel;
  m_lastActiveChannel = other.m_lastActiveChannel;
  m_firstActiveBlock = other.m_firstActiveBlock;
  m_lastActiveBlock = other.m_lastActiveBlock;
}

void CGUIEPGGridContainerModel::SetInvalid() const
{
  std::unique_lock lock(m_critSection);

  for (const auto& [_, gridItem] : m_gridIndex)
    gridItem.item->SetInvalid();
  for (const auto& channel : m_channelItems)
    channel->SetInvalid();
  for (const auto& ruler : m_rulerItems)
    ruler->SetInvalid();
}

std::shared_ptr<CFileItem> CGUIEPGGridContainerModel::CreateGapItem(int iChannel) const
{
  const std::shared_ptr<const CPVRChannel> channel =
      m_channelItems[iChannel]->GetPVRChannelInfoTag();
  const std::shared_ptr<CPVREpgInfoTag> gapTag = channel->CreateEPGGapTag(m_gridStart, m_gridEnd);
  return std::make_shared<CFileItem>(gapTag);
}

std::vector<std::shared_ptr<CPVREpgInfoTag>> CGUIEPGGridContainerModel::GetEPGTimeline(
    int iChannel, const CDateTime& minEventEnd, const CDateTime& maxEventStart) const
{
  CDateTime min =
      minEventEnd - CDateTimeSpan(0, 0, m_minutesPerBlock, 0) + CDateTimeSpan(0, 0, 0, 1);
  CDateTime max = maxEventStart + CDateTimeSpan(0, 0, m_minutesPerBlock, 0);

  if (min < m_gridStart)
    min = m_gridStart;

  if (max > m_gridEnd)
    max = m_gridEnd;

  return m_channelItems[iChannel]->GetPVRChannelInfoTag()->GetEPGTimeline(m_gridStart, m_gridEnd,
                                                                          min, max);
}

void CGUIEPGGridContainerModel::Initialize(const CFileItemList& items,
                                           const CDateTime& gridStart,
                                           const CDateTime& gridEnd,
                                           int iFirstChannel,
                                           int iChannelsPerPage,
                                           int iFirstBlock,
                                           int iBlocksPerPage,
                                           int blocksPerRulerItem,
                                           float fBlockSize)
{
  if (!m_channelItems.empty())
  {
    CLog::LogF(LOGERROR, "Already initialized!");
    return;
  }

  m_fBlockSize = fBlockSize;

  ////////////////////////////////////////////////////////////////////////
  // Create channel items
  std::ranges::copy(items, std::back_inserter(m_channelItems));
  m_channelIndexByUniqueId.clear();
  for (size_t i = 0; i < m_channelItems.size(); ++i)
  {
    const std::shared_ptr<const CPVRChannel> channel =
        m_channelItems[i]->GetPVRChannelInfoTag();
    if (channel)
      m_channelIndexByUniqueId.try_emplace(channel->UniqueID(), static_cast<int>(i));
  }

  /* check for invalid start and end time */
  if (gridStart >= gridEnd)
  {
    // default to start "now minus GRID_START_PADDING minutes" and end "start plus one page".
    m_gridStart = CDateTime::GetUTCDateTime() - CDateTimeSpan(0, 0, GetGridStartPadding(), 0);
    m_gridEnd = m_gridStart + CDateTimeSpan(0, 0, iBlocksPerPage * m_minutesPerBlock, 0);
  }
  else if (gridStart >
           (CDateTime::GetUTCDateTime() - CDateTimeSpan(0, 0, GetGridStartPadding(), 0)))
  {
    // adjust to start "now minus GRID_START_PADDING minutes".
    m_gridStart = CDateTime::GetUTCDateTime() - CDateTimeSpan(0, 0, GetGridStartPadding(), 0);
    m_gridEnd = gridEnd;
  }
  else
  {
    m_gridStart = gridStart;
    m_gridEnd = gridEnd;
  }

  // roundup
  m_gridStart = CDateTime(m_gridStart.GetYear(), m_gridStart.GetMonth(), m_gridStart.GetDay(),
                          m_gridStart.GetHour(), m_gridStart.GetMinute() >= 30 ? 30 : 0, 0);
  m_gridEnd = CDateTime(m_gridEnd.GetYear(), m_gridEnd.GetMonth(), m_gridEnd.GetDay(),
                        m_gridEnd.GetHour(), m_gridEnd.GetMinute() >= 30 ? 30 : 0, 0);

  m_blocks = GetBlock(m_gridEnd) + 1;

  const int iBlocksLastPage = m_blocks % iBlocksPerPage;
  if (iBlocksLastPage > 0)
  {
    m_gridEnd += CDateTimeSpan(0, 0, (iBlocksPerPage - iBlocksLastPage) * m_minutesPerBlock, 0);
    m_blocks += (iBlocksPerPage - iBlocksLastPage);
  }

  ////////////////////////////////////////////////////////////////////////
  // Create ruler items

  // 1) ruler date item
  CDateTime rulerDateLocal;
  rulerDateLocal.SetFromUTCDateTime(m_gridStart);
  auto rulerDateItem{std::make_shared<CFileItem>(rulerDateLocal.GetAsLocalizedDate(true))};
  rulerDateItem->SetProperty("DateLabel", true);
  m_rulerItems.emplace_back(std::move(rulerDateItem));

  // 2) ruler time items
  const CDateTimeSpan unit(0, 0, blocksPerRulerItem * m_minutesPerBlock, 0);
  CDateTime rulerLocal;
  for (CDateTime rulerUTC = m_gridStart; rulerUTC < m_gridEnd; rulerUTC += unit)
  {
    rulerLocal.SetFromUTCDateTime(rulerUTC);
    auto rulerItem{std::make_shared<CFileItem>(rulerLocal.GetAsLocalizedTime("", false))};
    rulerItem->SetLabel2(rulerLocal.GetAsLocalizedDate(true));
    m_rulerItems.emplace_back(std::move(rulerItem));
  }

  m_firstActiveChannel = iFirstChannel;
  m_lastActiveChannel = iFirstChannel + iChannelsPerPage - 1;
  m_firstActiveBlock = iFirstBlock;
  m_lastActiveBlock = iFirstBlock + iBlocksPerPage - 1;
}

std::shared_ptr<CFileItem> CGUIEPGGridContainerModel::CreateEpgTags(int iChannel, int iBlock) const
{
  std::shared_ptr<CFileItem> result;

  const int firstBlock = iBlock < m_firstActiveBlock ? iBlock : m_firstActiveBlock;
  const int lastBlock = iBlock > m_lastActiveBlock ? iBlock : m_lastActiveBlock;

  const auto tags =
      GetEPGTimeline(iChannel, GetStartTimeForBlock(firstBlock), GetStartTimeForBlock(lastBlock));

  const int firstResultBlock = GetFirstEventBlock(tags.front());
  const int lastResultBlock = GetLastEventBlock(tags.back());
  if (firstResultBlock > lastResultBlock)
    return result;

  auto it = m_epgItems.try_emplace(iChannel).first;
  EpgTags& epgTags = (*it).second;

  epgTags.firstBlock = firstResultBlock;
  epgTags.lastBlock = lastResultBlock;

  for (const auto& tag : tags)
  {
    if (GetFirstEventBlock(tag) > GetLastEventBlock(tag))
      continue;

    const auto item{std::make_shared<CFileItem>(tag)};
    if (!result && IsEventMemberOfBlock(tag, iBlock))
      result = item;

    epgTags.tags.emplace_back(item);
  }

  return result;
}

std::shared_ptr<CFileItem> CGUIEPGGridContainerModel::GetEpgTags(const EpgTagsMap::iterator& itEpg,
                                                                 int iChannel,
                                                                 int iBlock) const
{
  std::shared_ptr<CFileItem> result;

  EpgTags& epgTags = (*itEpg).second;

  if (iBlock < epgTags.firstBlock)
  {
    result = GetEpgTagsBefore(epgTags, iChannel, iBlock);
  }
  else if (iBlock > epgTags.lastBlock)
  {
    result = GetEpgTagsAfter(epgTags, iChannel, iBlock);
  }
  else
  {
    const auto it =
        std::ranges::find_if(epgTags.tags, [this, iBlock](const auto& item)
                             { return IsEventMemberOfBlock(item->GetEPGInfoTag(), iBlock); });
    if (it != epgTags.tags.cend())
      result = (*it);
  }

  return result;
}

std::shared_ptr<CFileItem> CGUIEPGGridContainerModel::GetEpgTagsBefore(EpgTags& epgTags,
                                                                       int iChannel,
                                                                       int iBlock) const
{
  std::shared_ptr<CFileItem> result;

  int lastBlock = epgTags.firstBlock - 1;
  if (lastBlock < 0)
    lastBlock = 0;

  const auto tags =
      GetEPGTimeline(iChannel, GetStartTimeForBlock(iBlock), GetStartTimeForBlock(lastBlock));

  if (epgTags.lastBlock == -1)
    epgTags.lastBlock = lastBlock;

  if (tags.empty())
  {
    epgTags.firstBlock = iBlock;
  }
  else
  {
    const int firstResultBlock = GetFirstEventBlock(tags.front());
    const int lastResultBlock = GetLastEventBlock(tags.back());
    if (firstResultBlock > lastResultBlock)
      return result;

    // insert before the existing tags
    epgTags.firstBlock = firstResultBlock;

    auto it = tags.crbegin();
    if (!epgTags.tags.empty())
    {
      // ptr comp does not work for gap tags!
      // if ((*it) == epgTags.tags.front()->GetEPGInfoTag())

      const std::shared_ptr<const CPVREpgInfoTag> t = epgTags.tags.front()->GetEPGInfoTag();
      if ((*it)->StartAsUTC() == t->StartAsUTC() && (*it)->EndAsUTC() == t->EndAsUTC())
      {
        if (!result && IsEventMemberOfBlock(*it, iBlock))
          result = epgTags.tags.front();

        ++it; // skip, because we already have that epg tag
      }
    }

    for (; it != tags.crend(); ++it)
    {
      if (GetFirstEventBlock(*it) > GetLastEventBlock(*it))
        continue;

      const auto item{std::make_shared<CFileItem>(*it)};
      if (!result && IsEventMemberOfBlock(*it, iBlock))
        result = item;

      epgTags.tags.insert(epgTags.tags.begin(), item);
    }
  }

  return result;
}

std::shared_ptr<CFileItem> CGUIEPGGridContainerModel::GetEpgTagsAfter(EpgTags& epgTags,
                                                                      int iChannel,
                                                                      int iBlock) const
{
  std::shared_ptr<CFileItem> result;

  int firstBlock = epgTags.lastBlock + 1;
  if (firstBlock >= GetLastBlock())
    firstBlock = GetLastBlock();

  const auto tags =
      GetEPGTimeline(iChannel, GetStartTimeForBlock(firstBlock), GetStartTimeForBlock(iBlock));

  if (epgTags.firstBlock == -1)
    epgTags.firstBlock = firstBlock;

  if (tags.empty())
  {
    epgTags.lastBlock = iBlock;
  }
  else
  {
    const int firstResultBlock = GetFirstEventBlock(tags.front());
    const int lastResultBlock = GetLastEventBlock(tags.back());
    if (firstResultBlock > lastResultBlock)
      return result;

    // append to the existing tags
    epgTags.lastBlock = lastResultBlock;

    auto it = tags.cbegin();
    if (!epgTags.tags.empty())
    {
      // ptr comp does not work for gap tags!
      // if ((*it) == epgTags.tags.back()->GetEPGInfoTag())

      const std::shared_ptr<const CPVREpgInfoTag> t = epgTags.tags.back()->GetEPGInfoTag();
      if ((*it)->StartAsUTC() == t->StartAsUTC() && (*it)->EndAsUTC() == t->EndAsUTC())
      {
        if (!result && IsEventMemberOfBlock(*it, iBlock))
          result = epgTags.tags.back();

        ++it; // skip, because we already have that epg tag
      }
    }

    for (; it != tags.cend(); ++it)
    {
      if (GetFirstEventBlock(*it) > GetLastEventBlock(*it))
        continue;

      const auto item{std::make_shared<CFileItem>(*it)};
      if (!result && IsEventMemberOfBlock(*it, iBlock))
        result = item;

      epgTags.tags.emplace_back(item);
    }
  }

  return result;
}

std::shared_ptr<CFileItem> CGUIEPGGridContainerModel::GetItem(int iChannel, int iBlock) const
{
  std::shared_ptr<CFileItem> result;

  auto itEpg = m_epgItems.find(iChannel);
  if (itEpg == m_epgItems.end())
  {
    result = CreateEpgTags(iChannel, iBlock);
  }
  else
  {
    result = GetEpgTags(itEpg, iChannel, iBlock);
  }

  if (!result)
  {
    // Must never happen. if it does, fix the root cause, don't tolerate nullptr!
    CLog::LogF(LOGERROR, "EPG tag ({}, {}) not found!", iChannel, iBlock);
  }

  return result;
}

void CGUIEPGGridContainerModel::FindChannelAndBlockIndex(int channelUid,
                                                         unsigned int broadcastUid,
                                                         int eventOffset,
                                                         int& newChannelIndex,
                                                         int& newBlockIndex) const
{
  newChannelIndex = INVALID_INDEX;
  newBlockIndex = INVALID_INDEX;

  // find the new channel index
  const auto it = m_channelIndexByUniqueId.find(channelUid);
  if (it == m_channelIndexByUniqueId.cend())
    return;

  newChannelIndex = it->second;
  if (newChannelIndex < 0 || newChannelIndex >= static_cast<int>(m_channelItems.size()))
  {
    newChannelIndex = INVALID_INDEX;
    return;
  }

  // find the new block index
  const std::shared_ptr<const CPVREpg> epg =
      m_channelItems[newChannelIndex]->GetPVRChannelInfoTag()->GetEPG();
  if (epg)
  {
    const std::shared_ptr<const CPVREpgInfoTag> tag = epg->GetTagByBroadcastId(broadcastUid);
    if (tag)
      newBlockIndex = GetFirstEventBlock(tag) + eventOffset;
  }
}

GridItem* CGUIEPGGridContainerModel::GetGridItemPtr(int iChannel, int iBlock) const
{
  auto it = m_gridIndex.find({iChannel, iBlock});
  if (it == m_gridIndex.end())
  {
    const CDateTime startTime = GetStartTimeForBlock(iBlock);
    if (startTime < m_gridStart || m_gridEnd < startTime)
    {
      CLog::LogF(LOGERROR, "Requested EPG tag ({}, {}) outside grid boundaries!", iChannel, iBlock);
      return nullptr;
    }

    const std::shared_ptr<CFileItem> item = GetItem(iChannel, iBlock);
    if (!item)
    {
      CLog::LogF(LOGERROR, "Got no EPG tag ({}, {})!", iChannel, iBlock);
      return nullptr;
    }

    const std::shared_ptr<const CPVREpgInfoTag> epgTag = item->GetEPGInfoTag();

    const int startBlock = GetFirstEventBlock(epgTag);
    const int endBlock = GetLastEventBlock(epgTag);

    //! @todo it seems that this should be done somewhere else. CFileItem ctor maybe.
    item->SetProperty("GenreType", epgTag->GenreType());

    const float fItemWidth = (endBlock - startBlock + 1) * m_fBlockSize;
    it = m_gridIndex.try_emplace({iChannel, iBlock}, item, fItemWidth, startBlock, endBlock).first;
  }

  return &(*it).second;
}

bool CGUIEPGGridContainerModel::IsSameGridItem(int iChannel, int iBlock1, int iBlock2) const
{
  if (iBlock1 == iBlock2)
    return true;

  std::unique_lock lock(m_critSection);

  const GridItem* item1 = GetGridItemPtr(iChannel, iBlock1);
  const GridItem* item2 = GetGridItemPtr(iChannel, iBlock2);
  if (!item1 || !item2)
    return false;

  // compare the instances, not instance pointers, pointers are not unique.
  return *item1 == *item2;
}

std::shared_ptr<CFileItem> CGUIEPGGridContainerModel::GetGridItem(int iChannel, int iBlock) const
{
  std::unique_lock lock(m_critSection);

  const GridItem* gridItem = GetGridItemPtr(iChannel, iBlock);
  return gridItem ? gridItem->item : nullptr;
}

std::shared_ptr<CFileItem> CGUIEPGGridContainerModel::GetGridItemWithGeometry(
    int iChannel, int iBlock, float truncateSize, bool adjustWidth, float& width, float& originWidth) const
{
  std::unique_lock lock(m_critSection);

  GridItem* gridItem = GetGridItemPtr(iChannel, iBlock);
  if (!gridItem)
  {
    width = 0.0f;
    originWidth = 0.0f;
    return nullptr;
  }

  if (adjustWidth)
  {
    const float newWidth = gridItem->originWidth - truncateSize;
    if (gridItem->width != newWidth)
      gridItem->width = newWidth;
  }

  width = gridItem->width;
  originWidth = gridItem->originWidth;
  return gridItem->item;
}

int CGUIEPGGridContainerModel::GetGridItemStartBlockIfSame(int iChannel,
                                                           int iBlock,
                                                           int iCompareBlock) const
{
  std::unique_lock lock(m_critSection);

  const GridItem* item1 = GetGridItemPtr(iChannel, iBlock);
  const GridItem* item2 = GetGridItemPtr(iChannel, iCompareBlock);
  if (!item1 || !item2 || !(*item1 == *item2))
    return INVALID_INDEX;

  return item1->startBlock;
}

int CGUIEPGGridContainerModel::GetGridItemStartBlock(int iChannel, int iBlock) const
{
  std::unique_lock lock(m_critSection);

  const GridItem* gridItem = GetGridItemPtr(iChannel, iBlock);
  return gridItem ? gridItem->startBlock : INVALID_INDEX;
}

int CGUIEPGGridContainerModel::GetGridItemEndBlock(int iChannel, int iBlock) const
{
  std::unique_lock lock(m_critSection);

  const GridItem* gridItem = GetGridItemPtr(iChannel, iBlock);
  return gridItem ? gridItem->endBlock : INVALID_INDEX;
}

CDateTime CGUIEPGGridContainerModel::GetGridItemEndTime(int iChannel, int iBlock) const
{
  std::unique_lock lock(m_critSection);

  const GridItem* gridItem = GetGridItemPtr(iChannel, iBlock);
  return gridItem ? gridItem->item->GetEPGInfoTag()->EndAsUTC() : CDateTime();
}

float CGUIEPGGridContainerModel::GetGridItemWidth(int iChannel, int iBlock) const
{
  std::unique_lock lock(m_critSection);

  const GridItem* gridItem = GetGridItemPtr(iChannel, iBlock);
  return gridItem ? gridItem->width : 0.0f;
}

float CGUIEPGGridContainerModel::GetGridItemOriginWidth(int iChannel, int iBlock) const
{
  std::unique_lock lock(m_critSection);

  const GridItem* gridItem = GetGridItemPtr(iChannel, iBlock);
  return gridItem ? gridItem->originWidth : 0.0f;
}

void CGUIEPGGridContainerModel::DecreaseGridItemWidth(int iChannel, int iBlock, float fSize)
{
  std::unique_lock lock(m_critSection);

  auto it = m_gridIndex.find({iChannel, iBlock});
  if (it != m_gridIndex.end() && (*it).second.width != ((*it).second.originWidth - fSize))
    (*it).second.width = (*it).second.originWidth - fSize;
}

unsigned int CGUIEPGGridContainerModel::GetGridStartPadding() const
{
  unsigned int iPastMinutes =
      CServiceBroker::GetPVRManager().EpgContainer().GetPastDaysToDisplay() * 24 * 60;

  if (iPastMinutes < GRID_START_PADDING)
    return iPastMinutes;

  return GRID_START_PADDING; // minutes
}

void CGUIEPGGridContainerModel::FreeChannelMemory(int keepStart, int keepEnd)
{
  if (keepStart < keepEnd)
  {
    // remove before keepStart and after keepEnd
    for (int i = 0; i < keepStart && i < ChannelItemsSize(); ++i)
      m_channelItems[i]->FreeMemory();
    for (int i = keepEnd + 1; i < ChannelItemsSize(); ++i)
      m_channelItems[i]->FreeMemory();
  }
  else
  {
    // wrapping
    for (int i = keepEnd + 1; i < keepStart && i < ChannelItemsSize(); ++i)
      m_channelItems[i]->FreeMemory();
  }
}

bool CGUIEPGGridContainerModel::FreeProgrammeMemory(int firstChannel,
                                                    int lastChannel,
                                                    int firstBlock,
                                                    int lastBlock)
{
  std::unique_lock lock(m_critSection);

  const bool channelsChanged =
      (firstChannel != m_firstActiveChannel || lastChannel != m_lastActiveChannel);
  const bool blocksChanged = (firstBlock != m_firstActiveBlock || lastBlock != m_lastActiveBlock);
  if (!channelsChanged && !blocksChanged)
    return false;

  // Evict only the grid index entries that left the active window, so entries for cells
  // that stay visible are reused after a small scroll.
  for (auto it = m_gridIndex.begin(); it != m_gridIndex.end();)
  {
    const GridCoordinates& coordinates = it->first;
    if (coordinates.channel < firstChannel || coordinates.channel > lastChannel ||
        coordinates.block < firstBlock || coordinates.block > lastBlock)
      it = m_gridIndex.erase(it);
    else
      ++it;
  }

  if (channelsChanged)
  {
    // purge epg tags for inactive channels
    for (auto it = m_epgItems.begin(); it != m_epgItems.end();)
    {
      if ((*it).first < firstChannel || (*it).first > lastChannel)
        it = m_epgItems.erase(it);
      else
        ++it;
    }
  }

  // Keep the cached tags of active channels across scrolls, trimming only tags that are
  // outside the active window plus one window width. Tags missing for newly visible
  // blocks are fetched lazily by GetGridItem()/CreateEpgTags/GetEpgTagsBefore/After.
  const int keepMargin = std::max(1, lastBlock - firstBlock + 1);
  const int keepFirstBlock = firstBlock - keepMargin;
  const int keepLastBlock = lastBlock + keepMargin;
  for (auto it = m_epgItems.begin(); it != m_epgItems.end();)
  {
    EpgTags& epgTags = it->second;
    if (epgTags.tags.empty())
    {
      it = m_epgItems.erase(it);
      continue;
    }

    epgTags.tags.erase(
        std::remove_if(epgTags.tags.begin(), epgTags.tags.end(),
                       [this, keepFirstBlock, keepLastBlock](const auto& item)
                       {
                         const auto& tag = item->GetEPGInfoTag();
                         return GetLastEventBlock(tag) < keepFirstBlock ||
                                GetFirstEventBlock(tag) > keepLastBlock;
                       }),
        epgTags.tags.end());

    if (epgTags.tags.empty())
    {
      it = m_epgItems.erase(it);
      continue;
    }

    epgTags.firstBlock = GetFirstEventBlock(epgTags.tags.front()->GetEPGInfoTag());
    epgTags.lastBlock = GetLastEventBlock(epgTags.tags.back()->GetEPGInfoTag());
    ++it;
  }

  m_firstActiveChannel = firstChannel;
  m_lastActiveChannel = lastChannel;
  m_firstActiveBlock = firstBlock;
  m_lastActiveBlock = lastBlock;

  return true;
}

void CGUIEPGGridContainerModel::FreeRulerMemory(int keepStart, int keepEnd)
{
  if (keepStart < keepEnd)
  {
    // remove before keepStart and after keepEnd
    for (int i = 1; i < keepStart && i < RulerItemsSize(); ++i)
      m_rulerItems[i]->FreeMemory();
    for (int i = keepEnd + 1; i < RulerItemsSize(); ++i)
      m_rulerItems[i]->FreeMemory();
  }
  else
  {
    // wrapping
    for (int i = keepEnd + 1; i < keepStart && i < RulerItemsSize(); ++i)
    {
      if (i == 0)
        continue;

      m_rulerItems[i]->FreeMemory();
    }
  }
}

unsigned int CGUIEPGGridContainerModel::GetPageNowOffset() const
{
  return GetGridStartPadding() /
         m_minutesPerBlock; // this is the 'now' block relative to page start
}

CDateTime CGUIEPGGridContainerModel::GetStartTimeForBlock(int block) const
{
  if (block < 0)
    block = 0;
  else if (block >= GridItemsSize())
    block = GetLastBlock();

  return m_gridStart + CDateTimeSpan(0, 0, block * m_minutesPerBlock, 0);
}

int CGUIEPGGridContainerModel::GetBlock(const CDateTime& datetime) const
{
  int diff;

  if (m_gridStart == datetime)
    return 0; // block is at grid start
  else if (m_gridStart > datetime)
    diff = -1 * (m_gridStart - datetime).GetSecondsTotal(); // block is before grid start
  else
    diff = (datetime - m_gridStart).GetSecondsTotal(); // block is after grid start

  // Note: Subtract 1 second from diff to ensure that events ending exactly at block boundary
  //       are unambiguous. Example: An event ending at 5:00:00 shall be mapped to block 9 and
  //       an event starting at 5:00:00 shall be mapped to block 10, not both at block 10.
  //       Only exception is grid end, because there is no successor.
  if (datetime >= m_gridEnd)
    return diff / 60 / m_minutesPerBlock; // block is equal or after grid end
  else
    return (diff - 1) / 60 / m_minutesPerBlock;
}

int CGUIEPGGridContainerModel::GetNowBlock() const
{
  return GetBlock(CDateTime::GetUTCDateTime()) - GetPageNowOffset();
}

int CGUIEPGGridContainerModel::GetFirstEventBlock(
    const std::shared_ptr<const CPVREpgInfoTag>& event) const
{
  const CDateTime eventStart = event->StartAsUTC();
  int diff;

  if (m_gridStart == eventStart)
    return 0; // block is at grid start
  else if (m_gridStart > eventStart)
    diff = -1 * (m_gridStart - eventStart).GetSecondsTotal();
  else
    diff = (eventStart - m_gridStart).GetSecondsTotal();

  // First block of a tag is always the block calculated using event's start time, rounded up.
  const float fBlockIndex =
      static_cast<float>(diff) / 60.0f / static_cast<float>(m_minutesPerBlock);
  return static_cast<int>(std::ceil(fBlockIndex));
}

int CGUIEPGGridContainerModel::GetLastEventBlock(
    const std::shared_ptr<const CPVREpgInfoTag>& event) const
{
  // Last block of a tag is always the block calculated using event's end time, not rounded up.
  return GetBlock(event->EndAsUTC());
}

bool CGUIEPGGridContainerModel::IsEventMemberOfBlock(
    const std::shared_ptr<const CPVREpgInfoTag>& event, int iBlock) const
{
  const int iFirstBlock = GetFirstEventBlock(event);
  const int iLastBlock = GetLastEventBlock(event);

  if (iFirstBlock > iLastBlock)
  {
    return false;
  }
  else if (iFirstBlock == iBlock)
  {
    return true;
  }
  else if (iFirstBlock < iBlock)
  {
    return (iBlock <= iLastBlock);
  }
  return false;
}

std::unique_ptr<CFileItemList> CGUIEPGGridContainerModel::GetCurrentTimeLineItems(
    int firstChannel, int numChannels) const
{
  // Note: No need to keep this in a member. Gets generally not called multiple times for the
  //       same timeline, but content must be synced with m_epgItems, which changes quite often.

  std::unique_lock lock(m_critSection);

  auto items{std::make_unique<CFileItemList>()};

  if (numChannels > ChannelItemsSize())
    numChannels = ChannelItemsSize();

  int i = 0;
  for (int channel = firstChannel; channel < (firstChannel + numChannels); ++channel)
  {
    // m_epgItems is not sorted, fileitemlist must be sorted, so we have to 'find' the channel
    const auto itEpg = m_epgItems.find(channel);
    if (itEpg != m_epgItems.end())
    {
      // tags are sorted, so we can iterate and append
      for (const auto& tag : (*itEpg).second.tags)
      {
        tag->SetProperty("TimelineIndex", i);
        items->Add(tag);
        ++i;
      }
    }
    else
    {
      // fake empty EPG
      const std::shared_ptr<CFileItem> tag = CreateGapItem(channel);
      tag->SetProperty("TimelineIndex", i);
      items->Add(tag);
      ++i;
    }
  }
  return items;
}
