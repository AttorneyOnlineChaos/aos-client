#include "background_dialog.h"

#include "asset_lookup.h"
#include "core/logging.h"
#include "options.h"
#include "spritechat_defs.h"

#include <QComboBox>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QIcon>
#include <QJsonArray>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSet>
#include <QTabWidget>
#include <QUiLoader>
#include <QVBoxLayout>

namespace
{
QIcon backgroundIcon(spritechat::AssetLookup &assets, const QString &background)
{
  constexpr int width = 312;
  constexpr int height = 234;
  QPixmap result(width, height);
  result.fill(Qt::transparent);
  QPainter painter(&result);
  assets.setCurrentBackground(background);
  QSet<QString> seen;
  QList<QPixmap> images;
  for (const QString &position : assets.get_background_positions())
  {
    if (seen.contains(position))
    {
      continue;
    }
    seen.insert(position);
    const spritechat::BackgroundPosition resolved = assets.get_pos_path(position);
    QPixmap image(assets.get_image_suffix(assets.get_background_path(resolved.background)));
    if (image.isNull())
    {
      continue;
    }
    if (resolved.origin)
    {
      const int cropWidth = qMin(image.width(), image.height() * 4 / 3);
      const int left = qBound(0, *resolved.origin - cropWidth / 2, image.width() - cropWidth);
      image = image.copy(left, 0, cropWidth, image.height());
    }
    images.append(image);
    if (images.size() == 4)
    {
      break;
    }
  }
  if (images.isEmpty())
  {
    painter.fillRect(result.rect(), QColor(70, 70, 70));
    painter.setPen(Qt::white);
    QFont font = painter.font();
    font.setPixelSize(120);
    painter.setFont(font);
    painter.drawText(result.rect(), Qt::AlignCenter, QStringLiteral("?"));
    return QIcon(result);
  }
  const int columns = images.size() == 1 ? 1 : 2;
  const int rows = (images.size() + columns - 1) / columns;
  for (int i = 0; i < images.size(); ++i)
  {
    const QRect cell(i % columns * width / columns, i / columns * height / rows, width / columns, height / rows);
    painter.fillRect(cell, Qt::black);
    const QPixmap scaled = images.at(i).scaled(cell.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
    painter.drawPixmap(cell.center() - QPoint(scaled.width() / 2, scaled.height() / 2), scaled);
  }
  return QIcon(result);
}
} // namespace

spritechat::BackgroundDialog::BackgroundDialog(const theory::BackgroundDialogPacket &packet, const QString &themeForm, QWidget *parent)
    : QDialog(parent)
    , _areaId(packet.areaId)
{
  setWindowTitle(tr("Change background"));
  const QString fallback = QStringLiteral(":/data/ui/background_dialog.ui");
  const QString path = themeForm.isEmpty() ? Options::getInstance().getUIAsset(QStringLiteral("background_dialog.ui")) : themeForm;
  if (!loadForm(path) && (path == fallback || !loadForm(fallback)))
  {
    return;
  }
  resize(_form->size());
  auto *layout = new QVBoxLayout(this);
  layout->addWidget(_form);
  _category->clear();
  _category->addItem(tr("All categories"), QString());
  auto *previewSize = _form->findChild<QComboBox *>(QStringLiteral("background_preview_size"));
  previewSize->clear();
  previewSize->addItem(tr("Tiny"), QSize(104, 78));
  previewSize->addItem(tr("Small"), QSize(156, 117));
  previewSize->addItem(tr("Medium"), QSize(208, 156));
  previewSize->addItem(tr("Large"), QSize(312, 234));
  previewSize->setCurrentIndex(2);
  _backgrounds->setIconSize(QSize(208, 156));
  _backgrounds->setGridSize(QSize(230, 195));
  _submit->setEnabled(false);

  AssetLookup assets;
  for (auto it = packet.categories.constBegin(); it != packet.categories.constEnd(); ++it)
  {
    _category->addItem(it.key(), it.key());
    for (const QJsonValue &value : it.value().toArray())
    {
      const QString name = value.toString();
      auto *item = new QListWidgetItem(backgroundIcon(assets, name), name, _backgrounds);
      item->setData(Qt::UserRole, name);
      item->setData(Qt::UserRole + 1, it.key());
    }
  }
  connect(_category, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &BackgroundDialog::filter);
  connect(_search, &QLineEdit::textChanged, this, &BackgroundDialog::filter);
  connect(previewSize, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, previewSize] {
    const QSize size = previewSize->currentData().toSize();
    _backgrounds->setIconSize(size);
    _backgrounds->setGridSize(size + QSize(22, 39));
  });
  connect(_backgrounds, &QListWidget::itemSelectionChanged, this, &BackgroundDialog::updateSubmit);
  connect(_tabs, &QTabWidget::currentChanged, this, &BackgroundDialog::updateSubmit);
  connect(_submit, &QPushButton::clicked, this, [this] {
    const QListWidgetItem *item = _backgrounds->currentItem();
    if (!item || item->isHidden() || _tabs->currentWidget() != _serverPage)
    {
      return;
    }
    theory::BackgroundSubmitPacket packet;
    packet.areaId = _areaId;
    packet.background = item->data(Qt::UserRole).toString();
    Q_EMIT submitted(packet);
    accept();
  });
}

bool spritechat::BackgroundDialog::loadForm(const QString &path)
{
  QFile file(path);
  if (!file.open(QFile::ReadOnly))
  {
    zWarning(log::ui) << "Unable to open background dialog" << path << file.errorString();
    return false;
  }
  QUiLoader loader;
  loader.setWorkingDirectory(QFileInfo(path).dir());
  QWidget *form = loader.load(&file, this);
  if (!form)
  {
    zWarning(log::ui) << "Unable to load background dialog" << path << loader.errorString();
    return false;
  }
  auto *tabs = form->findChild<QTabWidget *>(QStringLiteral("background_tabs"));
  auto *serverPage = form->findChild<QWidget *>(QStringLiteral("background_server"));
  auto *localPage = form->findChild<QWidget *>(QStringLiteral("background_local"));
  auto *category = form->findChild<QComboBox *>(QStringLiteral("background_category"));
  auto *search = form->findChild<QLineEdit *>(QStringLiteral("background_search"));
  auto *previewSize = form->findChild<QComboBox *>(QStringLiteral("background_preview_size"));
  auto *backgrounds = form->findChild<QListWidget *>(QStringLiteral("background_list"));
  auto *submit = form->findChild<QPushButton *>(QStringLiteral("background_submit"));
  if (!tabs || !serverPage || !localPage || tabs->indexOf(serverPage) < 0 || tabs->indexOf(localPage) < 0
      || !category || !search || !previewSize || !backgrounds || !submit)
  {
    zWarning(log::ui) << "Background dialog is missing required widgets:" << path;
    delete form;
    return false;
  }
  _form = form;
  _tabs = tabs;
  _serverPage = serverPage;
  _category = category;
  _search = search;
  _backgrounds = backgrounds;
  _submit = submit;
  return true;
}

bool spritechat::BackgroundDialog::isReady() const
{
  return _form != nullptr;
}

void spritechat::BackgroundDialog::filter()
{
  const QString category = _category->currentData().toString();
  for (int i = 0; i < _backgrounds->count(); ++i)
  {
    QListWidgetItem *item = _backgrounds->item(i);
    const bool matchesCategory = category.isEmpty() || item->data(Qt::UserRole + 1).toString() == category;
    const bool matchesSearch = item->text().contains(_search->text(), Qt::CaseInsensitive);
    item->setHidden(!matchesCategory || !matchesSearch);
  }
  updateSubmit();
}

void spritechat::BackgroundDialog::updateSubmit()
{
  const QListWidgetItem *item = _backgrounds->currentItem();
  _submit->setEnabled(_tabs->currentWidget() == _serverPage && item && item->isSelected() && !item->isHidden());
}
