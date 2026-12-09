#include "background_dialog.h"

#include "asset_lookup.h"
#include "core/logging.h"
#include "options.h"
#include "spritechat_defs.h"

#include <QAbstractItemView>
#include <QColor>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QIcon>
#include <QJsonArray>
#include <QKeySequence>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSet>
#include <QShortcut>
#include <QStackedWidget>
#include <QTabWidget>
#include <QUiLoader>
#include <QVBoxLayout>

namespace
{
constexpr int PreviewWidth = 312;
constexpr int PreviewHeight = 234;

QPixmap positionImage(spritechat::AssetLookup &assets, const QString &position)
{
  const spritechat::BackgroundPosition resolved = assets.get_pos_path(position);
  QPixmap image(assets.get_image_suffix(assets.get_background_path(resolved.background)));
  if (!image.isNull() && resolved.origin)
  {
    const int cropWidth = qMin(image.width(), image.height() * 4 / 3);
    const int left = qBound(0, *resolved.origin - cropWidth / 2, image.width() - cropWidth);
    image = image.copy(left, 0, cropWidth, image.height());
  }
  return image;
}

QPixmap missingPreview()
{
  QPixmap result(PreviewWidth, PreviewHeight);
  result.fill(QColor(70, 70, 70));
  QPainter painter(&result);
  painter.setPen(Qt::white);
  QFont font = painter.font();
  font.setPixelSize(120);
  painter.setFont(font);
  painter.drawText(result.rect(), Qt::AlignCenter, QStringLiteral("?"));
  return result;
}

QIcon backgroundIcon(spritechat::AssetLookup &assets, const QString &background)
{
  QPixmap result(PreviewWidth, PreviewHeight);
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
    QPixmap image = positionImage(assets, position);
    if (image.isNull())
    {
      continue;
    }
    images.append(image);
    if (images.size() == 4)
    {
      break;
    }
  }
  if (images.isEmpty())
  {
    return QIcon(missingPreview());
  }
  const int columns = images.size() == 1 ? 1 : 2;
  const int rows = (images.size() + columns - 1) / columns;
  for (int i = 0; i < images.size(); ++i)
  {
    const QRect cell(i % columns * PreviewWidth / columns, i / columns * PreviewHeight / rows,
                     PreviewWidth / columns, PreviewHeight / rows);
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
  previewSize->setCurrentIndex(Options::getInstance().backgroundPreviewSize());
  const QSize initialSize = previewSize->currentData().toSize();
  _backgrounds->setIconSize(initialSize);
  _backgrounds->setGridSize(initialSize + QSize(22, 39));
  _positions->setIconSize(initialSize);
  _positions->setGridSize(initialSize + QSize(22, 39));
  _pages->setCurrentWidget(_browsePage);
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
    Options::getInstance().setBackgroundPreviewSize(previewSize->currentIndex());
    const QSize size = previewSize->currentData().toSize();
    _backgrounds->setIconSize(size);
    _backgrounds->setGridSize(size + QSize(22, 39));
    _positions->setIconSize(size);
    _positions->setGridSize(size + QSize(22, 39));
  });
  auto *back = _positionsPage->findChild<QPushButton *>(QStringLiteral("background_positions_back"));
  _backShortcut = new QShortcut(QKeySequence(Qt::Key_Backspace), this);
  _backShortcut->setContext(Qt::WidgetWithChildrenShortcut);
  _backShortcut->setEnabled(false);
  connect(back, &QPushButton::clicked, this, &BackgroundDialog::showBackgrounds);
  connect(_backShortcut, &QShortcut::activated, this, &BackgroundDialog::showBackgrounds);
  connect(_backgrounds, &QListWidget::itemSelectionChanged, this, &BackgroundDialog::updateSubmit);
  connect(_backgrounds, &QListWidget::itemDoubleClicked, this, &BackgroundDialog::showPositions);
  auto *openPositions = new QShortcut(_backgrounds);
  openPositions->setKeys({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)});
  openPositions->setContext(Qt::WidgetWithChildrenShortcut);
  connect(openPositions, &QShortcut::activated, this, [this] {
    const QListWidgetItem *item = _backgrounds->currentItem();
    if (item && item->isSelected())
    {
      showPositions(item);
    }
  });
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

void spritechat::BackgroundDialog::showPositions(const QListWidgetItem *item)
{
  if (!item || item->isHidden() || _tabs->currentWidget() != _serverPage)
  {
    return;
  }
  const QString background = item->data(Qt::UserRole).toString();
  _positionsTitle->setText(tr("%1 positions").arg(background));
  _positions->clear();
  AssetLookup assets;
  assets.setCurrentBackground(background);
  QSet<QString> seen;
  for (const QString &position : assets.get_background_positions())
  {
    if (seen.contains(position))
    {
      continue;
    }
    seen.insert(position);
    QPixmap image = positionImage(assets, position);
    if (image.isNull())
    {
      image = missingPreview();
    }
    else
    {
      image = image.scaled(PreviewWidth, PreviewHeight, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    new QListWidgetItem(QIcon(image), position, _positions);
  }
  if (_positions->count() == 0)
  {
    new QListWidgetItem(QIcon(missingPreview()), tr("No positions available"), _positions);
  }
  _category->setEnabled(false);
  _search->setEnabled(false);
  _pages->setCurrentWidget(_positionsPage);
  _positionsPage->findChild<QPushButton *>(QStringLiteral("background_positions_back"))->setFocus();
  updateSubmit();
}

void spritechat::BackgroundDialog::showBackgrounds()
{
  if (_tabs->currentWidget() != _serverPage || _pages->currentWidget() != _positionsPage)
  {
    return;
  }
  _pages->setCurrentWidget(_browsePage);
  _category->setEnabled(true);
  _search->setEnabled(true);
  _backgrounds->setFocus();
  updateSubmit();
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
  auto *pages = form->findChild<QStackedWidget *>(QStringLiteral("background_pages"));
  QWidget *browsePage = nullptr;
  QWidget *positionsPage = nullptr;
  QListWidget *positions = nullptr;
  QLabel *positionsTitle = nullptr;
  if (pages)
  {
    browsePage = pages->findChild<QWidget *>(QStringLiteral("background_browse_page"));
    positionsPage = pages->findChild<QWidget *>(QStringLiteral("background_positions_page"));
    positions = pages->findChild<QListWidget *>(QStringLiteral("background_positions_list"));
    positionsTitle = pages->findChild<QLabel *>(QStringLiteral("background_positions_title"));
    if (!browsePage || !positionsPage || pages->indexOf(browsePage) < 0 || pages->indexOf(positionsPage) < 0
        || !browsePage->isAncestorOf(backgrounds) || !positions || !positionsPage->isAncestorOf(positions)
        || !positionsTitle || !positionsPage->isAncestorOf(positionsTitle)
        || !positionsPage->findChild<QPushButton *>(QStringLiteral("background_positions_back")))
    {
      zWarning(log::ui) << "Background dialog has invalid position preview widgets:" << path;
      delete form;
      return false;
    }
  }
  else
  {
    QWidget *parent = backgrounds->parentWidget();
    pages = new QStackedWidget(parent);
    pages->setObjectName(QStringLiteral("background_pages"));
    pages->setGeometry(backgrounds->geometry());
    pages->setSizePolicy(backgrounds->sizePolicy());
    if (QLayout *parentLayout = parent->layout())
    {
      QLayoutItem *item = parentLayout->replaceWidget(backgrounds, pages);
      if (!item)
      {
        zWarning(log::ui) << "Unable to place position preview in background dialog:" << path;
        delete form;
        return false;
      }
      delete item;
    }
    browsePage = backgrounds;
    pages->addWidget(browsePage);
    positionsPage = new QWidget(pages);
    positionsPage->setObjectName(QStringLiteral("background_positions_page"));
    auto *layout = new QVBoxLayout(positionsPage);
    positionsTitle = new QLabel(positionsPage);
    positionsTitle->setObjectName(QStringLiteral("background_positions_title"));
    layout->addWidget(positionsTitle);
    positions = new QListWidget(positionsPage);
    positions->setObjectName(QStringLiteral("background_positions_list"));
    positions->setViewMode(QListView::IconMode);
    positions->setResizeMode(QListView::Adjust);
    positions->setMovement(QListView::Static);
    positions->setSelectionMode(QAbstractItemView::NoSelection);
    positions->setWordWrap(true);
    layout->addWidget(positions);
    auto *back = new QPushButton(tr("Back"), positionsPage);
    back->setObjectName(QStringLiteral("background_positions_back"));
    layout->addWidget(back);
    pages->addWidget(positionsPage);
  }
  _form = form;
  _tabs = tabs;
  _serverPage = serverPage;
  _category = category;
  _search = search;
  _backgrounds = backgrounds;
  _pages = pages;
  _browsePage = browsePage;
  _positionsPage = positionsPage;
  _positions = positions;
  _positionsTitle = positionsTitle;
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
  _backShortcut->setEnabled(_tabs->currentWidget() == _serverPage && _pages->currentWidget() == _positionsPage);
}
