#pragma once

#include "protocol/packets/area_packets.h"

#include <QDialog>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QShortcut;
class QStackedWidget;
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
  void showPositions(const QListWidgetItem *item);
  void showBackgrounds();

  theory::AreaId _areaId;
  QWidget *_form = nullptr;
  QWidget *_serverPage = nullptr;
  QWidget *_browsePage = nullptr;
  QWidget *_positionsPage = nullptr;
  QComboBox *_category = nullptr;
  QLineEdit *_search = nullptr;
  QListWidget *_backgrounds = nullptr;
  QListWidget *_positions = nullptr;
  QLabel *_positionsTitle = nullptr;
  QStackedWidget *_pages = nullptr;
  QShortcut *_backShortcut = nullptr;
  QTabWidget *_tabs = nullptr;
  QPushButton *_submit = nullptr;
};
} // namespace spritechat
