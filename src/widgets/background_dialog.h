#pragma once

#include "protocol/packets/area_packets.h"

#include <QDialog>

class QComboBox;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTabWidget;

namespace spritechat
{
class BackgroundDialog : public QDialog
{
  Q_OBJECT

public:
  BackgroundDialog(const theory::BackgroundDialogPacket &packet, const QString &themeForm, QWidget *parent = nullptr);
  bool isReady() const;

Q_SIGNALS:
  void submitted(const theory::BackgroundSubmitPacket &packet);

private:
  bool loadForm(const QString &path);
  void filter();
  void updateSubmit();

  theory::AreaId _areaId;
  QWidget *_form = nullptr;
  QWidget *_serverPage = nullptr;
  QComboBox *_category = nullptr;
  QLineEdit *_search = nullptr;
  QListWidget *_backgrounds = nullptr;
  QTabWidget *_tabs = nullptr;
  QPushButton *_submit = nullptr;
};
} // namespace spritechat
