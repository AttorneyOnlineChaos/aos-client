#pragma once

#include "protocol/packets/chat_packets.h"

#include <QDialog>
#include <QList>
#include <QPair>

class QLabel;
class QLineEdit;
class QComboBox;
class QAbstractButton;
class QPushButton;
class QScrollArea;
class QVBoxLayout;

namespace spritechat
{
class AdvertDialog : public QDialog
{
  Q_OBJECT

public:
  AdvertDialog(const theory::AdvertDialogPacket &packet, const QString &themeForm, QWidget *parent = nullptr);
  bool isReady() const;
  void updateAreas(const theory::AdvertDialogPacket &packet);
  void showResult(const theory::AdvertResultPacket &result);

Q_SIGNALS:
  void submitted(const theory::AdvertSubmitPacket &packet);

private:
  bool loadForm(const QString &path);
  void addRole();
  void updateRoleListHeight();
  void submit();

  QWidget *_form = nullptr;
  QComboBox *_area = nullptr;
  QLabel *_status = nullptr;
  QLabel *_discordNotice = nullptr;
  QLineEdit *_activity = nullptr;
  QLineEdit *_url = nullptr;
  QLineEdit *_otherRole = nullptr;
  QPushButton *_addRole = nullptr;
  QScrollArea *_rolesScroll = nullptr;
  QVBoxLayout *_rolesLayout = nullptr;
  QList<QLineEdit *> _roles;
  QPushButton *_submit = nullptr;
  QAbstractButton *_discord = nullptr;
  QList<QPair<QString, QPushButton *>> _positions;
  QString _requestId;
};
} // namespace spritechat
