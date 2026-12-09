#include "aoapplication.h"

#include "area_registry.h"
#include "core/logging.h"
#include "courtroom.h"
#include "debug_functions.h"
#include "network_manager.h"
#include "options.h"
#include "player_registry.h"
#include "spritechat_defs.h"

spritechat::Timer *spritechat::AOApplication::timer(theory::TimerId id) const
{
  if (id < 0 || id >= m_timers.size())
  {
    return nullptr;
  }

  return m_timers.at(id);
}

void spritechat::AOApplication::process(const theory::CharacterListPacket &packet)
{
  w_courtroom->set_characters(packet.characters, packet.categories);

  w_courtroom->character_loading_finished();
  w_courtroom->refresh_taken_chars();
}

void spritechat::AOApplication::process(const theory::MusicListPacket &packet)
{
  w_courtroom->set_music(packet.playlists);
  w_courtroom->list_music();
}

void spritechat::AOApplication::process(const theory::AreaRecordPacket &packet)
{
  switch (packet.action)
  {
  default:
    return;

  case theory::AreaRecordPacket::Action::Add:
    if (packet.areaId < 0)
    {
      zWarning(log::protocol) << QStringLiteral("area record with an invalid area id: %1").arg(packet.areaId);
      return;
    }

    m_area_registry.add(packet.areaId);
    if (auto area = m_area_registry.area(packet.areaId))
    {
      area->inventoryId = packet.inventoryId;
      m_area_registry.update(packet.areaId, area.value());
    }

    break;

  case theory::AreaRecordPacket::Action::Remove:
    m_area_registry.remove(packet.areaId);
    break;
  }
}

void spritechat::AOApplication::process(const theory::CharacterAcceptedPacket &packet)
{
  w_courtroom->enter_courtroom();
  w_courtroom->set_courtroom_size();
  w_courtroom->update_character(packet.character);
}

void spritechat::AOApplication::process(const theory::BackgroundPacket &packet)
{
  if (packet.side)
  {
    w_courtroom->set_side(packet.side.value());
  }

  w_courtroom->set_background(packet.background, packet.display);
}

void spritechat::AOApplication::process(const theory::SetPositionPacket &packet)
{
  w_courtroom->set_side(packet.position.value_or(w_courtroom->default_side()));
}

void spritechat::AOApplication::process(const theory::AreaUpdatePacket &packet)
{
  const auto maybe_area = m_area_registry.area(packet.areaId);
  if (!maybe_area)
  {
    return;
  }

  AreaInfo area = maybe_area.value();

  std::optional<theory::JsonCodecError> error;
  switch (packet.property)
  {
  default:
    return;

  case theory::AreaUpdatePacket::Property::Name:
    error = theory::decodeJson(packet.data, area.name);
    break;

  case theory::AreaUpdatePacket::Property::Status:
    error = theory::decodeJson(packet.data, area.status);
    area.extraStatus = packet.extraStatus;
    break;

  case theory::AreaUpdatePacket::Property::Ownership:
    error = theory::decodeJson(packet.data, area.owners);
    break;

  case theory::AreaUpdatePacket::Property::Locked:
    error = theory::decodeJson(packet.data, area.lock);
    break;
  }

  if (error)
  {
    return;
  }

  m_area_registry.update(packet.areaId, area);
}

void spritechat::AOApplication::process(const theory::SubthemePacket &packet)
{
  subtheme = packet.subtheme;

  if (Options::getInstance().settingsSubTheme().toLower() != "server")
  {
    return;
  }

  Options::getInstance().setServerSubTheme(subtheme);
  w_courtroom->on_reload_theme_clicked();
}

void spritechat::AOApplication::process(const theory::TimerPacket &packet)
{
  Timer *l_timer = timer(packet.timerId);
  if (l_timer == nullptr)
  {
    return;
  }

  std::optional<theory::JsonCodecError> error;
  switch (packet.property)
  {
  default:
    return;

  case theory::TimerPacket::State:
    {
      const auto l_state = theory::decodeJson<theory::TimerState>(packet.data, error);
      if (error)
      {
        return;
      }

      l_timer->setState(l_state);
      break;
    }

  case theory::TimerPacket::Tick:
    {
      const qint64 l_remaining = theory::decodeJson<qint64>(packet.data, error);
      if (error)
      {
        return;
      }

      l_timer->setRemainingMs(l_remaining);
      break;
    }

  case theory::TimerPacket::Visibility:
    {
      const bool l_visible = theory::decodeJson<bool>(packet.data, error);
      if (error)
      {
        return;
      }

      l_timer->setVisible(l_visible);
      break;
    }
  }
}

void spritechat::AOApplication::process(const theory::IcMessagePacket &packet)
{
  w_courtroom->unpack_chatmessage(packet);
}

void spritechat::AOApplication::process(const theory::OocMessagePacket &packet)
{
  w_courtroom->append_server_chatmessage(packet.name, packet.message, QStringLiteral("0"));
}

void spritechat::AOApplication::process(const theory::ServerMessagePacket &packet)
{
  w_courtroom->append_server_chatmessage(tr("SERVER"), packet.message, QStringLiteral("1"));
  if (packet.level >= theory::ServerMessagePacket::Level::Notice)
  {
    call_notice(packet.message);
  }
}

void spritechat::AOApplication::process(const theory::MusicChangedPacket &packet)
{
  w_courtroom->handle_song(packet);
}

void spritechat::AOApplication::process(const theory::PenaltyPacket &packet)
{
  w_courtroom->set_hp_bar(packet.bar, packet.value);
}

void spritechat::AOApplication::process(const theory::SplashPacket &packet)
{
  w_courtroom->handle_wtce(packet);
}

void spritechat::AOApplication::process(const theory::PlayerRecordPacket &packet)
{
  switch (packet.action)
  {
  default:
    return;

  case theory::PlayerRecordPacket::Action::Add:
    if (packet.playerId < 0)
    {
      zWarning(log::protocol) << QStringLiteral("player record with an invalid player id: %1").arg(packet.playerId);
      return;
    }

    m_player_registry.add(packet.playerId);
    if (auto player = m_player_registry.player(packet.playerId))
    {
      player->inventoryId = packet.inventoryId;
      m_player_registry.update(packet.playerId, player.value());
    }

    break;

  case theory::PlayerRecordPacket::Action::Remove:
    m_player_registry.remove(packet.playerId);
    break;
  }
}

void spritechat::AOApplication::process(const theory::PlayerUpdatePacket &packet)
{
  const auto maybe_player = m_player_registry.player(packet.playerId);
  if (!maybe_player)
  {
    return;
  }

  PlayerInfo player = maybe_player.value();

  std::optional<theory::JsonCodecError> error;
  switch (packet.property)
  {
  default:
    return;

  case theory::PlayerUpdatePacket::Property::Name:
    error = theory::decodeJson(packet.data, player.name);
    break;

  case theory::PlayerUpdatePacket::Property::Character:
    error = theory::decodeJson(packet.data, player.character);
    break;

  case theory::PlayerUpdatePacket::Property::CharacterName:
    error = theory::decodeJson(packet.data, player.characterName);
    break;

  case theory::PlayerUpdatePacket::Property::AreaId:
    error = theory::decodeJson(packet.data, player.areaId);
    break;

  case theory::PlayerUpdatePacket::Property::Status:
    error = theory::decodeJson(packet.data, player.status);
    break;
  }

  if (error)
  {
    return;
  }

  m_player_registry.update(packet.playerId, player);
}

void spritechat::AOApplication::process(const theory::InventoryRecordPacket &packet)
{
  switch (packet.action)
  {
  default:
    return;

  case theory::InventoryRecordPacket::Action::Add:
    if (packet.inventoryId < 0)
    {
      zWarning(log::protocol) << QStringLiteral("inventory record with an invalid inventory id: %1").arg(packet.inventoryId);
      return;
    }

    m_inventory_registry.add(packet.inventoryId);
    break;

  case theory::InventoryRecordPacket::Action::Remove:
    for (const EvidenceInfo &item : m_evidence_registry.evidenceIf([&packet](const EvidenceInfo &candidate) { return candidate.inventoryId == packet.inventoryId; }))
    {
      m_evidence_registry.remove(item.id);
    }

    m_inventory_registry.remove(packet.inventoryId);
    break;
  }
}

void spritechat::AOApplication::process(const theory::InventoryUpdatePacket &packet)
{
  const auto maybe_inventory = m_inventory_registry.inventory(packet.inventoryId);
  if (!maybe_inventory)
  {
    zWarning(log::protocol) << QStringLiteral("inventory update for an unknown inventory: %1").arg(packet.inventoryId);
    return;
  }

  InventoryInfo inventory = maybe_inventory.value();

  std::optional<theory::JsonCodecError> error;
  switch (packet.property)
  {
  default:
    return;

  case theory::InventoryUpdatePacket::Property::Permission:
    error = theory::decodeJson(packet.data, inventory.permission);
    break;
  }

  if (error)
  {
    zWarning(log::protocol) << QStringLiteral("inventory update for %1: %2").arg(QString::number(packet.inventoryId), error->toString());
    return;
  }

  m_inventory_registry.update(packet.inventoryId, inventory);
}

void spritechat::AOApplication::process(const theory::EvidenceRecordPacket &packet)
{
  switch (packet.action)
  {
  default:
    return;

  case theory::EvidenceRecordPacket::Action::Add:
    if (packet.evidenceId < 0)
    {
      zWarning(log::protocol) << QStringLiteral("evidence record with an invalid evidence id: %1").arg(packet.evidenceId);
      return;
    }

    if (!m_inventory_registry.inventory(packet.inventoryId))
    {
      zWarning(log::protocol) << QStringLiteral("evidence roster names an unknown inventory: %1").arg(packet.inventoryId);
      return;
    }

    m_evidence_registry.add(packet.evidenceId);
    m_evidence_registry.update(packet.evidenceId, EvidenceInfo{.id = packet.evidenceId, .inventoryId = packet.inventoryId});
    break;

  case theory::EvidenceRecordPacket::Action::Remove:
    m_evidence_registry.remove(packet.evidenceId);
    break;
  }
}

void spritechat::AOApplication::process(const theory::EvidenceUpdatePacket &packet)
{
  const auto maybe_item = m_evidence_registry.evidence(packet.evidenceId);
  if (!maybe_item)
  {
    zWarning(log::protocol) << QStringLiteral("evidence update for an unknown item: %1").arg(packet.evidenceId);
    return;
  }

  EvidenceInfo item = maybe_item.value();

  std::optional<theory::JsonCodecError> error;
  switch (packet.property)
  {
  default:
    return;

  case theory::EvidenceUpdatePacket::Property::Snapshot:
    error = theory::decodeJson(packet.data, item.evidence);
    break;
  }

  if (error)
  {
    zWarning(log::protocol) << QStringLiteral("evidence update for %1: %2").arg(QString::number(packet.evidenceId), error->toString());
    return;
  }

  m_evidence_registry.update(packet.evidenceId, item);
}

void spritechat::AOApplication::process(const theory::ModCallNoticePacket &packet)
{
  QString notice = tr("!!!MODCALL!!!\nArea: %1\nCaller: [%2]%3\n").arg(packet.area, QString::number(packet.callerPlayerId), packet.callerName);
  if (!packet.targetName.isEmpty())
  {
    notice.append(tr("Regarding: %1\n").arg(packet.targetName));
  }

  notice.append(tr("Reason: %1").arg(packet.reason));

  w_courtroom->mod_called(notice);
}

void spritechat::AOApplication::process(const theory::AuthStatePacket &packet)
{
  switch (packet.state)
  {
  default:
  case theory::AuthStatePacket::State::LoggedOut:
    w_courtroom->on_authentication_state_received(-1);
    break;

  case theory::AuthStatePacket::State::LoginFailed:
    w_courtroom->on_authentication_state_received(0);
    break;

  case theory::AuthStatePacket::State::LoggedIn:
    w_courtroom->on_authentication_state_received(1);
    break;
  }
}

void spritechat::AOApplication::process(const theory::GameErrorPacket &packet)
{
  w_courtroom->append_server_chatmessage(tr("SERVER"), packet.error.toString(), QStringLiteral("1"));
}

void spritechat::AOApplication::process(const theory::ErrorPacket &packet)
{
  switch (packet.code)
  {
  default:
  case theory::ErrorPacket::ProtocolError:
    {
      QString message = tr("You have been dropped from the server.");
      if (!packet.what.isEmpty())
      {
        message.append(tr("\n\nReason: %1").arg(packet.what));
      }

      call_warning(message);
      break;
    }

  case theory::ErrorPacket::Banned:
    {
      QString message = tr("You have been banned from the server.");
      if (!packet.what.isEmpty())
      {
        message.append(tr("\n\nReason: %1").arg(packet.what));
      }

      call_warning(message);
      break;
    }

  case theory::ErrorPacket::ServerFull:
    {
      QString message = tr("The server is full.");
      if (!packet.what.isEmpty())
      {
        message.append(tr("\n\nReason: %1").arg(packet.what));
      }

      call_warning(message);
      break;
    }

  case theory::ErrorPacket::SessionTransfered:
    {
      QString message = tr("Your session has been resumed from another connection.");
      if (!packet.what.isEmpty())
      {
        message.append(tr("\n\nReason: %1").arg(packet.what));
      }

      call_warning(message);
      break;
    }

  case theory::ErrorPacket::Unauthorized:
    {
      QString message = tr("The server refused to sign you in.");
      if (!packet.what.isEmpty())
      {
        message.append(tr("\n\nReason: %1").arg(packet.what));
      }

      call_warning(message);
      break;
    }
  }

  drop_session();
}
