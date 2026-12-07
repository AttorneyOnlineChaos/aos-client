#include "advert_dialog.h"

#include "asset_lookup.h"
#include "core/logging.h"
#include "options.h"
#include "spritechat_defs.h"

#include <QAbstractButton>
#include <QComboBox>
#include <QCompleter>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMargins>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QUiLoader>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

spritechat::AdvertDialog::AdvertDialog(const theory::AdvertDialogPacket &packet, const QString &themeForm, QWidget *parent)
    : QDialog(parent)
{
  setWindowTitle(tr("Advertise"));
  const QString fallback = QStringLiteral(":/data/ui/advert_dialog.ui");
  const QString path = themeForm.isEmpty() ? Options::getInstance().getUIAsset(QStringLiteral("advert_dialog.ui")) : themeForm;
  if (!loadForm(path) && (path == fallback || !loadForm(fallback)))
  {
    return;
  }

  auto *layout = new QVBoxLayout(this);
  layout->addWidget(_form);
  _area->setEditable(true);
  _area->setInsertPolicy(QComboBox::NoInsert);
  _area->lineEdit()->setAlignment(Qt::AlignCenter);
  auto *completer = new QCompleter(_area->model(), _area);
  completer->setCompletionMode(QCompleter::PopupCompletion);
  completer->setFilterMode(Qt::MatchContains);
  completer->setCaseSensitivity(Qt::CaseInsensitive);
  _area->setCompleter(completer);
  connect(completer, QOverload<const QModelIndex &>::of(&QCompleter::activated), this, [this](const QModelIndex &index) {
    const int selected = _area->findData(index.data(Qt::UserRole));
    if (selected >= 0)
    {
      _area->setCurrentIndex(selected);
    }
  });
  const QIcon sourceIcon = _discord->icon().isNull()
                               ? QIcon(QStringLiteral(":/data/ui/advert-discord.svg"))
                               : _discord->icon();
  QImage image = sourceIcon.pixmap(_discord->iconSize() * 2).toImage();
  if (image.isNull())
  {
    zWarning(log::ui) << "Unable to load the Discord advert icon.";
    delete _form;
    _form = nullptr;
    return;
  }
  const QIcon onIcon(QPixmap::fromImage(image));
  image = image.convertToFormat(QImage::Format_ARGB32);
  for (int y = 0; y < image.height(); ++y)
  {
    auto *pixels = reinterpret_cast<QRgb *>(image.scanLine(y));
    for (int x = 0; x < image.width(); ++x)
    {
      const QRgb pixel = pixels[x];
      const int gray = qGray(pixel);
      pixels[x] = qRgba(gray, gray, gray, qAlpha(pixel));
    }
  }
  const QIcon offIcon(QPixmap::fromImage(image));
  _discord->setIcon(offIcon);
  _discord->setCheckable(true);
  connect(_discord, &QAbstractButton::toggled, this, [this, onIcon, offIcon](bool checked) {
    _discord->setIcon(checked ? onIcon : offIcon);
  });
  connect(_discord, &QAbstractButton::toggled, _discordNotice, &QLabel::setVisible);
  _discord->setChecked(packet.discordAvailable);
  _discord->setIcon(_discord->isChecked() ? onIcon : offIcon);
  _discordNotice->setVisible(_discord->isChecked());
  updateAreas(packet);
  updateRoleListHeight();
  connect(_otherRole, &QLineEdit::returnPressed, this, &AdvertDialog::addRole);
  connect(_addRole, &QPushButton::clicked, this, &AdvertDialog::addRole);
  connect(_submit, &QPushButton::clicked, this, &AdvertDialog::submit);
}

void spritechat::AdvertDialog::updateAreas(const theory::AdvertDialogPacket &packet)
{
  const bool wasAvailable = _discord->isEnabled();
  _discord->setEnabled(packet.discordAvailable);
  if (!packet.discordAvailable)
  {
    _discord->setChecked(false);
  }
  else if (!wasAvailable)
  {
    _discord->setChecked(true);
  }
  _discord->setToolTip(packet.discordAvailable ? tr("Also send to Discord") : tr("Discord adverts are not enabled on this server."));
  if (!packet.activity.isEmpty())
  {
    _activity->setText(packet.activity);
  }
  const int selectedId = _area->currentIndex() >= 0 && _area->currentText() == _area->itemText(_area->currentIndex())
                             ? _area->currentData().toInt()
                             : packet.areaId;
  _area->clear();
  AssetLookup assets;
  for (const theory::AdvertArea &area : packet.areas)
  {
    assets.setCurrentBackground(area.background);
    const QString imagePath = assets.get_image_suffix(assets.get_background_path(assets.get_pos_path(QStringLiteral("wit")).background));
    QPixmap image(imagePath);
    if (!image.isNull())
    {
      image = image.scaled(_area->iconSize(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    _area->addItem(QIcon(image), area.name, area.id);
  }
  int current = _area->findData(selectedId);
  if (current < 0)
  {
    current = _area->findData(packet.areaId);
  }
  _area->setCurrentIndex(current >= 0 ? current : 0);
}

bool spritechat::AdvertDialog::loadForm(const QString &path)
{
  QFile file(path);
  if (!file.open(QFile::ReadOnly))
  {
    zWarning(log::ui) << "Unable to open advert dialog" << path << file.errorString();
    return false;
  }
  QUiLoader loader;
  loader.setWorkingDirectory(QFileInfo(path).dir());
  QWidget *form = loader.load(&file, this);
  if (!form)
  {
    zWarning(log::ui) << "Unable to load advert dialog" << path << loader.errorString();
    return false;
  }

  auto *area = form->findChild<QComboBox *>(QStringLiteral("advert_area"));
  auto *status = form->findChild<QLabel *>(QStringLiteral("advert_status"));
  auto *activity = form->findChild<QLineEdit *>(QStringLiteral("advert_activity"));
  auto *url = form->findChild<QLineEdit *>(QStringLiteral("advert_url"));
  auto *submit = form->findChild<QPushButton *>(QStringLiteral("advert_submit"));
  auto *discord = form->findChild<QAbstractButton *>(QStringLiteral("advert_discord"));
  auto *discordNotice = form->findChild<QLabel *>(QStringLiteral("advert_discord_notice"));
  auto *otherRole = form->findChild<QLineEdit *>(QStringLiteral("advert_other_role"));
  auto *addRole = form->findChild<QPushButton *>(QStringLiteral("advert_add_role"));
  auto *rolesScroll = form->findChild<QScrollArea *>(QStringLiteral("advert_roles_scroll"));
  auto *rolesLayout = form->findChild<QVBoxLayout *>(QStringLiteral("advert_roles_layout"));
  QList<QPair<QString, QPushButton *>> positions;
  for (const QString &position : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C"),
                                  QStringLiteral("D"), QStringLiteral("E"), QStringLiteral("G")})
  {
    auto *button = form->findChild<QPushButton *>(QStringLiteral("advert_") + position.toLower());
    positions.append(qMakePair(position, button));
  }
  bool valid = area && status && activity && url && submit && discord && discordNotice && otherRole && addRole && rolesScroll && rolesLayout;
  for (const auto &position : positions)
  {
    valid = valid && position.second;
  }
  if (!valid)
  {
    zWarning(log::ui) << "Advert dialog is missing required widgets or layout:" << path;
    delete form;
    return false;
  }
  _form = form;
  _area = area;
  _status = status;
  _activity = activity;
  _url = url;
  _submit = submit;
  _discord = discord;
  _discordNotice = discordNotice;
  _otherRole = otherRole;
  _addRole = addRole;
  _rolesScroll = rolesScroll;
  _rolesLayout = rolesLayout;
  _positions = positions;
  for (const auto &position : _positions)
  {
    position.second->setCheckable(true);
    position.second->setAutoExclusive(false);
    position.second->setAutoDefault(false);
    position.second->setDefault(false);
  }
  _addRole->setAutoDefault(false);
  _addRole->setDefault(false);
  _submit->setAutoDefault(false);
  _submit->setDefault(false);
  if (auto *button = qobject_cast<QPushButton *>(_discord))
  {
    button->setAutoDefault(false);
    button->setDefault(false);
  }
  return true;
}

bool spritechat::AdvertDialog::isReady() const
{
  return _form != nullptr;
}

void spritechat::AdvertDialog::addRole()
{
  const QString role = _otherRole->text().trimmed();
  if (role.isEmpty() || role.size() > 100)
  {
    _status->setText(tr("Enter a role of up to 100 characters."));
    return;
  }
  if (_roles.size() >= 20)
  {
    _status->setText(tr("You can add up to 20 other roles."));
    return;
  }
  auto *row = new QWidget;
  auto *layout = new QHBoxLayout(row);
  layout->setContentsMargins(0, 0, 0, 0);
  auto *edit = new QLineEdit(role, row);
  edit->setMaxLength(100);
  auto *remove = new QPushButton(QStringLiteral("X"), row);
  remove->setToolTip(tr("Remove role"));
  remove->setAutoDefault(false);
  layout->addWidget(edit);
  layout->addWidget(remove);
  _roles.append(edit);
  _rolesLayout->addWidget(row);
  connect(remove, &QPushButton::clicked, this, [this, row, edit] {
    _roles.removeAll(edit);
    row->hide();
    row->deleteLater();
    updateRoleListHeight();
  });
  updateRoleListHeight();
  _otherRole->clear();
  _status->clear();
  _otherRole->setFocus();
}

void spritechat::AdvertDialog::updateRoleListHeight()
{
  const QMargins margins = _rolesLayout->contentsMargins();
  int height = 2 * _rolesScroll->frameWidth() + margins.top() + margins.bottom();
  for (const QLineEdit *role : _roles)
  {
    height += role->parentWidget()->sizeHint().height();
  }
  if (_roles.size() > 1)
  {
    height += (_roles.size() - 1) * _rolesLayout->spacing();
  }
  _rolesScroll->setMinimumHeight(qMin(height, _rolesScroll->maximumHeight()));
  _rolesScroll->setVisible(!_roles.isEmpty());
}

void spritechat::AdvertDialog::submit()
{
  const QString activity = _activity->text().trimmed();
  const QString url = _url->text().trimmed();
  const int index = _area->currentIndex();
  if (index < 0 || _area->currentText() != _area->itemText(index))
  {
    _status->setText(tr("Select an area from the list."));
    return;
  }
  if (activity.isEmpty() || activity.size() > 256)
  {
    _status->setText(tr("Enter an activity of up to 256 characters."));
    return;
  }
  if (!url.isEmpty())
  {
    const QUrl parsed(url, QUrl::StrictMode);
    if (url.size() > 500 || !parsed.isValid() || parsed.host().isEmpty()
        || (parsed.scheme() != QStringLiteral("http") && parsed.scheme() != QStringLiteral("https"))
        || !parsed.userInfo().isEmpty())
    {
      _status->setText(tr("Enter a valid HTTP or HTTPS URL."));
      return;
    }
  }

  theory::AdvertSubmitPacket packet;
  packet.areaId = _area->itemData(index).toInt();
  packet.requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
  packet.activity = activity;
  packet.url = url;
  packet.sendToDiscord = _discord->isChecked();
  for (const auto &position : _positions)
  {
    if (position.second->isChecked())
    {
      packet.positions.append(position.first);
    }
  }
  for (const QLineEdit *role : _roles)
  {
    const QString text = role->text().trimmed();
    if (text.isEmpty() || text.size() > 100)
    {
      _status->setText(tr("Each other role must contain up to 100 characters."));
      return;
    }
    packet.otherRoles.append(text);
  }
  _requestId = packet.requestId;
  _submit->setEnabled(false);
  _status->setText(tr("Sending advert..."));
  Q_EMIT submitted(packet);
}

void spritechat::AdvertDialog::showResult(const theory::AdvertResultPacket &result)
{
  if (result.requestId != _requestId)
  {
    return;
  }
  _requestId.clear();
  if (result.success)
  {
    _status->setText(result.message);
    QTimer::singleShot(1500, this, &QDialog::accept);
    return;
  }
  _status->setText(result.message);
  _submit->setEnabled(true);
}
