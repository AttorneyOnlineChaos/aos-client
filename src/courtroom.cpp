#include "courtroom.h"

#include "core/logging.h"
#include "datatypes.h"
#include "game/game_defs.h"
#include "moderation_functions.h"
#include "network_manager.h"
#include "options.h"
#include "protocol/packets/area_packets.h"
#include "protocol/packets/chat_packets.h"
#include "protocol/packets/court_packets.h"
#include "protocol/packets/evidence_packets.h"
#include "protocol/packets/ic_packets.h"
#include "protocol/packets/moderation_packets.h"
#include "protocol/packets/session_packets.h"
#include "spritechat_defs.h"

#include <QActionGroup>
#include <QAbstractItemView>
#include <QHBoxLayout>
#include <QApplication>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QTextCursor>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrent>

#include <cmath>

// #define DEBUG_TRANSITION

namespace
{
constexpr int StatusScrollWidth = 15;
constexpr int StatusScrollInterval = 150;
constexpr double StatusScrollStep = 0.02; // fraction of the text width moved per tick
constexpr double StatusViewportFraction = 0.8;
constexpr int ExtraStatusRole = Qt::UserRole + 1;
constexpr int ScrollOffsetRole = Qt::UserRole + 2;

int statusScrollCycleWidth(const QFontMetrics &fm, const QString &text)
{
  return fm.horizontalAdvance(text) + qMax(1, fm.averageCharWidth() * 3);
}

// Draws the extra status in a clipped window, shifted by a pixel offset.
class AreaStatusDelegate : public QStyledItemDelegate
{
public:
  using QStyledItemDelegate::QStyledItemDelegate;

  void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
  {
    const QString extra = index.data(ExtraStatusRole).toString();
    if (extra.size() <= StatusScrollWidth)
    {
      QStyledItemDelegate::paint(painter, option, index);
      return;
    }

    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);
    // Qt converts newlines to U+2028 in the display text.
    const QStringList lines = opt.text.replace(QChar::LineSeparator, QLatin1Char('\n')).split(QLatin1Char('\n'));
    const QWidget *widget = opt.widget;
    QStyle *style = widget ? widget->style() : QApplication::style();
    const int textMargin = style->pixelMetric(QStyle::PM_FocusFrameHMargin, &opt, widget) + 1;
    const QRect rect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, widget).adjusted(textMargin, 0, -textMargin, 0);
    opt.text.clear();
    style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);

    const QFontMetrics fm(opt.font);
    const int lineHeight = fm.lineSpacing();
    int y = rect.top() + (rect.height() - lineHeight * static_cast<int>(lines.size())) / 2;

    painter->save();
    painter->setFont(opt.font);
    painter->setPen(opt.palette.color(opt.state & QStyle::State_Selected ? QPalette::HighlightedText : QPalette::Text));

    const QString truncated = extra.left(StatusScrollWidth);
    for (int i = 0; i < lines.size(); ++i)
    {
      const QRect lineRect(rect.left(), y, rect.width(), lineHeight);
      const QString &line = lines.at(i);
      const int split = line.indexOf(" - " + truncated);
      if (i != 1 || split < 0)
      {
        painter->drawText(lineRect, Qt::AlignLeft | Qt::AlignVCenter, line);
        y += lineHeight;
        continue;
      }

      const QString prefix = line.left(split + 3);
      const QString suffix = line.mid(split + 3 + truncated.size());
      const int prefixWidth = fm.horizontalAdvance(prefix);
      const auto *view = qobject_cast<const QAbstractItemView *>(widget);
      const int rightEdge = view ? qMin(lineRect.right(), view->viewport()->rect().right()) : lineRect.right();
      const int availableWidth = qMax(0, rightEdge + 1 - lineRect.left() - prefixWidth - fm.horizontalAdvance(suffix));
      const int windowWidth = static_cast<int>(availableWidth * StatusViewportFraction);
      painter->drawText(lineRect, Qt::AlignLeft | Qt::AlignVCenter, prefix);

      painter->save();
      painter->setClipRect(QRect(lineRect.left() + prefixWidth, y, windowWidth, lineHeight), Qt::IntersectClip);
      const double offset = index.data(ScrollOffsetRole).toDouble();
      const int cycleWidth = statusScrollCycleWidth(fm, extra);
      for (double x = lineRect.left() + prefixWidth - offset; x < lineRect.left() + prefixWidth + windowWidth; x += cycleWidth)
      {
        painter->drawText(QPointF(x, y + fm.ascent()), extra);
      }
      painter->restore();

      painter->drawText(QPoint(lineRect.left() + prefixWidth + windowWidth, y + fm.ascent()), suffix);
      y += lineHeight;
    }
    painter->restore();
  }
};
} // namespace

spritechat::Courtroom::Courtroom(AOApplication *p_ao_app, AreaRegistry &p_area_registry, PlayerRegistry &p_player_registry, InventoryRegistry &p_inventory_registry, EvidenceRegistry &p_evidence_registry, ServerSettingsHandle &p_server_settings, const QList<Timer *> &p_timers, theory::PacketTransmitter &p_transport, const AOTrackLibrary &p_track_library)
    : QWidget{}
    , ao_app{p_ao_app}
    , area_registry{p_area_registry}
    , player_registry{p_player_registry}
    , inventory_registry{p_inventory_registry}
    , evidence_registry{p_evidence_registry}
    , server_settings{p_server_settings}
    , timers{p_timers}
    , transport{p_transport}
    , track_library{p_track_library}
{
  setObjectName("courtroom");
  setAttribute(Qt::WA_StyledBackground);

  ao_app->initBASS();

  chat_tick_timer = new QTimer(this);

  sfx_delay_timer = new QTimer(this);
  sfx_delay_timer->setSingleShot(true);

  music_player = new AOMusicPlayer;
  music_player->setMuted(true);

  ambient_player = new AOMusicPlayer;
  ambient_player->setMuted(true);

  sfx_player = new AOSfxPlayer(ao_app);
  sfx_player->setMuted(true);

  objection_player = new AOSfxPlayer(ao_app);
  objection_player->setMuted(true);

  blip_player = new AOBlipPlayer(ao_app);
  blip_player->setMuted(true);

  modcall_player = new AOSfxPlayer(ao_app);
  modcall_player->setVolume(50);

  ui_background = new AOImage(ao_app, this);
  ui_background->setObjectName("ui_background");

  ui_viewport = new QWidget(this);
  ui_viewport->setObjectName("ui_viewport");
  ui_vp_background = new BackgroundAnimationLayer(ao_app, ui_viewport);
  ui_vp_background->setObjectName("ui_vp_background");
  ui_vp_speedlines = new SplashAnimationLayer(ao_app, ui_viewport);
  ui_vp_speedlines->setObjectName("ui_vp_speedlines");
  ui_vp_speedlines->setStretchToFit(true);
  ui_vp_player_char = new CharacterAnimationLayer(ao_app, ui_viewport);
  ui_vp_player_char->setObjectName("ui_vp_player_char");
  ui_vp_sideplayer_char = new CharacterAnimationLayer(ao_app, ui_viewport);
  ui_vp_sideplayer_char->setObjectName("ui_vp_sideplayer_char");
  ui_vp_sideplayer_char->hide();
  ui_vp_dummy_char = new CharacterAnimationLayer(ao_app, ui_viewport);
  ui_vp_dummy_char->setObjectName("ui_vp_dummy_char");
  ui_vp_dummy_char->setResetCacheWhenStopped(true);
  ui_vp_dummy_char->hide();
  ui_vp_sidedummy_char = new CharacterAnimationLayer(ao_app, ui_viewport);
  ui_vp_sidedummy_char->setObjectName("ui_vp_sidedummy_char");
  ui_vp_sidedummy_char->setResetCacheWhenStopped(true);
  ui_vp_sidedummy_char->hide();
  ui_vp_char_list = QList{ui_vp_player_char, ui_vp_sideplayer_char, ui_vp_dummy_char, ui_vp_sidedummy_char};
  ui_vp_desk = new BackgroundAnimationLayer(ao_app, ui_viewport);
  ui_vp_desk->setObjectName("ui_vp_desk");

  ui_vp_effect = new EffectAnimationLayer(ao_app, this);
  ui_vp_effect->setAttribute(Qt::WA_TransparentForMouseEvents);
  ui_vp_effect->setObjectName("ui_vp_effect");

  ui_vp_evidence_display = new AOEvidenceDisplay(ao_app, ui_viewport);
  ui_vp_evidence_display->setObjectName("ui_vp_evidence_display");

  ui_vp_chatbox = new AOImage(ao_app, this);
  ui_vp_chatbox->setObjectName("ui_vp_chatbox");

  ui_vp_sticker = new StickerAnimationLayer(ao_app, this);
  ui_vp_sticker->setAttribute(Qt::WA_TransparentForMouseEvents);
  ui_vp_sticker->setObjectName("ui_vp_sticker");

  ui_vp_showname = new AOChatboxLabel(ui_vp_chatbox);
  ui_vp_showname->setObjectName("ui_vp_showname");
  ui_vp_showname->setAlignment(Qt::AlignLeft);
  ui_vp_chat_arrow = new InterfaceAnimationLayer(ao_app, this);
  ui_vp_chat_arrow->setObjectName("ui_vp_chat_arrow");

  ui_vp_message = new QTextEdit(this);
  ui_vp_message->setFrameStyle(QFrame::NoFrame);
  ui_vp_message->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  ui_vp_message->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  ui_vp_message->setReadOnly(true);
  ui_vp_message->setObjectName("ui_vp_message");

  ui_vp_testimony = new SplashAnimationLayer(ao_app, this);
  ui_vp_testimony->setAttribute(Qt::WA_TransparentForMouseEvents);
  ui_vp_testimony->setObjectName("ui_vp_testimony");
  ui_vp_wtce = new SplashAnimationLayer(ao_app, this);
  ui_vp_wtce->setAttribute(Qt::WA_TransparentForMouseEvents);
  ui_vp_wtce->setObjectName("ui_vp_wtce");
  ui_vp_wtce->setPlayOnce(true);
  ui_vp_objection = new SplashAnimationLayer(ao_app, this);
  ui_vp_objection->setPlayOnce(true);
  ui_vp_objection->setAttribute(Qt::WA_TransparentForMouseEvents);
  ui_vp_objection->setObjectName("ui_vp_objection");

  m_screenshake_anim_group = new QParallelAnimationGroup(this);

  m_screenslide_timer = new ScreenSlideTimer(this);

  ui_ic_chatlog = new QTextEdit(this);
  ui_ic_chatlog->setReadOnly(true);
  ui_ic_chatlog->setObjectName("ui_ic_chatlog");

  log_maximum_blocks = Options::getInstance().maxLogSize();
  log_goes_downwards = Options::getInstance().logDirectionDownwards();
  log_colors = Options::getInstance().colorLogEnabled();
  log_newline = Options::getInstance().logNewline();
  log_ic_actions = Options::getInstance().logIcActions();
  log_margin = Options::getInstance().logMargin();
  log_timestamp = Options::getInstance().logTimestampEnabled();
  log_timestamp_format = Options::getInstance().logTimestampFormat();

  custom_shownames = Options::getInstance().customShownameEnabled();

  ui_debug_log = new AOTextArea(Options::getInstance().maxLogSize(), this);
  ui_debug_log->setReadOnly(true);
  ui_debug_log->setOpenExternalLinks(true);
  ui_debug_log->hide();
  ui_debug_log->setObjectName("ui_debug_log");
  connect(&ao_app->console_logger, &ConsoleLogger::messageLogged, this, &Courtroom::debug_message_handler);

  ui_server_chatlog = new AOTextArea(this);
  ui_server_chatlog->setReadOnly(true);
  ui_server_chatlog->setOpenExternalLinks(true);
  ui_server_chatlog->setObjectName("ui_server_chatlog");

  ui_area_list = new QTreeWidget(this);
  ui_area_list->setColumnCount(2);
  ui_area_list->hideColumn(0);
  ui_area_list->setHeaderHidden(true);
  ui_area_list->header()->setStretchLastSection(false);
  ui_area_list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
  ui_area_list->hide();
  ui_area_list->setObjectName("ui_area_list");
  ui_area_list->setItemDelegateForColumn(1, new AreaStatusDelegate(ui_area_list));

  ui_music_list = new QTreeWidget(this);
  ui_music_list->setColumnCount(3);
  ui_music_list->hideColumn(1);
  ui_music_list->hideColumn(2);
  ui_music_list->setHeaderHidden(true);
  ui_music_list->header()->setStretchLastSection(false);
  ui_music_list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
  ui_music_list->setContextMenuPolicy(Qt::CustomContextMenu);
  ui_music_list->setUniformRowHeights(true);
  ui_music_list->setObjectName("ui_music_list");

  ui_music_display = new InterfaceAnimationLayer(ao_app, this);
  ui_music_display->setResizeMode(SMOOTH_RESIZE_MODE);
  ui_music_display->setAttribute(Qt::WA_TransparentForMouseEvents);
  ui_music_display->setObjectName("ui_music_display");

  ui_music_name = new ScrollText(ui_music_display);
  ui_music_name->setText(tr("None"));
  ui_music_name->setAttribute(Qt::WA_TransparentForMouseEvents);
  ui_music_name->setObjectName("ui_music_name");

  ui_player_list_box = new QWidget{this};
  ui_player_list_box->setObjectName("ui_player_list_box");
  QVBoxLayout *player_list_layout = new QVBoxLayout{ui_player_list_box};
  player_list_layout->setContentsMargins(0, 0, 0, 0);
  player_list_layout->setSpacing(0);

  ui_player_list_area = new QComboBox{ui_player_list_box};
  ui_player_list_area->setObjectName("ui_player_list_area");
  ui_player_list_area->hide();
  player_list_layout->addWidget(ui_player_list_area);

  ui_player_list = new PlayerListWidget{ao_app, player_registry, transport, ui_player_list_box};
  ui_player_list->setObjectName("ui_player_list");
  player_list_layout->addWidget(ui_player_list);
  listPlayerListAreas();

  for (int i = 0; i < MAX_CLOCKS; i++)
  {
    ui_clock[i] = new AOClockLabel(this);
    ui_clock[i]->setAttribute(Qt::WA_TransparentForMouseEvents);
    ui_clock[i]->hide();
    ui_clock[i]->setObjectName("ui_clock" + QString::number(i));
  }

  ui_ic_chat_name = new QLineEdit(this);
  ui_ic_chat_name->setFrame(false);
  ui_ic_chat_name->setPlaceholderText(tr("Showname"));
  ui_ic_chat_name->setText(Options::getInstance().shownameOnJoin());
  ui_ic_chat_name->setObjectName("ui_ic_chat_name");
  ui_ic_chat_name_box = new theory::TextOverflowMonitor(ui_ic_chat_name, this);
  ui_ic_chat_name_box->setObjectName("ui_ic_chat_name_box");
  ui_ic_chat_name_box->counter()->setObjectName("ui_ic_chat_name_counter");

  ui_ic_chat_message = new AOPlainTextEdit(this);
  ui_ic_chat_message->setFrameShape(QFrame::NoFrame);
  ui_ic_chat_message->setPlaceholderText(tr("Message in-character"));
  ui_ic_chat_message->setObjectName("ui_ic_chat_message");
  ui_ic_chat_message_highlighter = new AOSyntaxHighlighter(ui_ic_chat_message->document());
  ui_ic_chat_message_box = new theory::TextOverflowMonitor(ui_ic_chat_message, this);
  ui_ic_chat_message_box->setObjectName("ui_ic_chat_message_box");
  ui_ic_chat_message_box->counter()->setObjectName("ui_ic_chat_message_counter");

  ui_ooc_chat_message = new AOLineEdit(this);
  ui_ooc_chat_message->setFrame(false);
  ui_ooc_chat_message->setObjectName("ui_ooc_chat_message");
  ui_ooc_chat_message->setPlaceholderText(tr("Message out-of-character"));
  ui_ooc_chat_message_box = new theory::TextOverflowMonitor(ui_ooc_chat_message, this);
  ui_ooc_chat_message_box->setObjectName("ui_ooc_chat_message_box");
  ui_ooc_chat_message_box->counter()->setObjectName("ui_ooc_chat_message_counter");

  ui_ooc_chat_name = new QLineEdit(this);
  ui_ooc_chat_name->setFrame(false);
  ui_ooc_chat_name->setPlaceholderText(tr("Name"));
  ui_ooc_chat_name->setText(Options::getInstance().username());
  ui_ooc_chat_name->setObjectName("ui_ooc_chat_name");
  ui_ooc_chat_name_box = new theory::TextOverflowMonitor(ui_ooc_chat_name, this);
  ui_ooc_chat_name_box->setObjectName("ui_ooc_chat_name_box");
  ui_ooc_chat_name_box->counter()->setObjectName("ui_ooc_chat_name_counter");

  ui_music_search = new QLineEdit(this);
  ui_music_search->setFrame(false);
  ui_music_search->setPlaceholderText(tr("Search"));
  ui_music_search->setObjectName("ui_music_search");

  ui_pos_dropdown = new QComboBox(this);
  ui_pos_dropdown->setContextMenuPolicy(Qt::CustomContextMenu);
  ui_pos_dropdown->view()->setTextElideMode(Qt::ElideLeft);
  ui_pos_dropdown->setObjectName("ui_pos_dropdown");

  ui_pos_remove = new AOButton(ao_app, this);
  ui_pos_remove->setObjectName("ui_pos_remove");

  ui_iniswap_dropdown = new QComboBox(this);
  ui_iniswap_dropdown->setContextMenuPolicy(Qt::CustomContextMenu);
  ui_iniswap_dropdown->view()->setTextElideMode(Qt::ElideLeft);
  ui_iniswap_dropdown->setObjectName("ui_iniswap_dropdown");

  ui_iniswap_remove = new AOButton(ao_app, this);
  ui_iniswap_remove->setObjectName("ui_iniswap_remove");

  ui_sfx_dropdown = new QComboBox(this);
  ui_sfx_dropdown->setContextMenuPolicy(Qt::CustomContextMenu);
  ui_sfx_dropdown->view()->setTextElideMode(Qt::ElideLeft);
  ui_sfx_dropdown->setObjectName("ui_sfx_dropdown");

  ui_sfx_remove = new AOButton(ao_app, this);
  ui_sfx_remove->setObjectName("ui_sfx_remove");

  ui_effects_dropdown = new QComboBox(this);
  ui_effects_dropdown->view()->setTextElideMode(Qt::ElideLeft);
  ui_effects_dropdown->setContextMenuPolicy(Qt::CustomContextMenu);
  ui_effects_dropdown->setObjectName("ui_effects_dropdown");

  ui_defense_bar = new AOImage(ao_app, this);
  ui_defense_bar->setObjectName("ui_defense_bar");

  ui_prosecution_bar = new AOImage(ao_app, this);
  ui_prosecution_bar->setObjectName("ui_prosecution_bar");

  ui_music_label = new QLabel(this);
  ui_music_label->setObjectName("ui_music_label");

  ui_sfx_label = new QLabel(this);
  ui_sfx_label->setObjectName("ui_sfx_label");

  ui_blip_label = new QLabel(this);
  ui_blip_label->setObjectName("ui_blip_label");

  ui_hold_it = new AOButton(ao_app, this);
  ui_hold_it->setObjectName("ui_hold_it");

  ui_objection = new AOButton(ao_app, this);
  ui_objection->setObjectName("ui_objection");

  ui_take_that = new AOButton(ao_app, this);
  ui_take_that->setObjectName("ui_take_that");

  ui_ooc_toggle = new AOButton(ao_app, this);
  ui_ooc_toggle->setObjectName("ui_ooc_toggle");

  ui_witness_testimony = new AOButton(ao_app, this);
  ui_witness_testimony->setObjectName("ui_witness_testimony");

  ui_cross_examination = new AOButton(ao_app, this);
  ui_cross_examination->setObjectName("ui_cross_examination");

  ui_guilty = new AOButton(ao_app, this);
  ui_guilty->setObjectName("ui_guilty");

  ui_not_guilty = new AOButton(ao_app, this);
  ui_not_guilty->setObjectName("ui_not_guilty");

  ui_change_character = new AOButton(ao_app, this);
  ui_change_character->setObjectName("ui_change_character");

  ui_reload_theme = new AOButton(ao_app, this);
  ui_reload_theme->setObjectName("ui_reload_theme");

  ui_call_mod = new AOButton(ao_app, this);
  ui_call_mod->setObjectName("ui_call_mod");

  ui_settings = new AOButton(ao_app, this);
  ui_settings->setObjectName("ui_settings");

  ui_switch_area_music = new AOButton(ao_app, this);
  ui_switch_area_music->setObjectName("ui_switch_area_music");

  ui_pre = new QCheckBox(this);
  ui_pre->setText(tr("Pre"));
  ui_pre->setObjectName("ui_pre");

  ui_flip = new QCheckBox(this);
  ui_flip->setText(tr("Flip"));
  ui_flip->hide();
  ui_flip->setObjectName("ui_flip");

  ui_guard = new QCheckBox(this);
  ui_guard->setText(tr("Guard"));
  ui_guard->hide();
  ui_guard->setObjectName("ui_guard");

  ui_additive = new QCheckBox(this);
  ui_additive->setText(tr("Additive"));
  ui_additive->hide();
  ui_additive->setObjectName("ui_additive");

  ui_slide_enable = new QCheckBox(this);
  ui_slide_enable->setChecked(false);
  ui_slide_enable->setText(tr("Slide"));
  ui_slide_enable->setObjectName("ui_slide_enable");

  ui_immediate = new QCheckBox(this);
  ui_immediate->setText(tr("Immediate"));
  ui_immediate->hide();
  ui_immediate->setObjectName("ui_immediate");

  ui_custom_objection = new AOButton(ao_app, this);
  ui_custom_objection->setContextMenuPolicy(Qt::CustomContextMenu);
  ui_custom_objection->setObjectName("ui_custom_objection");

  custom_obj_menu = new QMenu(this);
  custom_obj_menu->setObjectName("ui_custom_obj_menu");

  ui_realization = new AOButton(ao_app, this);
  ui_realization->setObjectName("ui_realization");

  ui_screenshake = new AOButton(ao_app, this);
  ui_screenshake->setObjectName("ui_screenshake");

  ui_mute = new AOButton(ao_app, this);
  ui_mute->setObjectName("ui_mute");

  ui_defense_plus = new AOButton(ao_app, this);
  ui_defense_plus->setObjectName("ui_defense_plus");

  ui_defense_minus = new AOButton(ao_app, this);
  ui_defense_minus->setObjectName("ui_defense_minus");

  ui_prosecution_plus = new AOButton(ao_app, this);
  ui_prosecution_plus->setObjectName("ui_prosecution_plus");

  ui_prosecution_minus = new AOButton(ao_app, this);
  ui_prosecution_minus->setObjectName("ui_prosecution_minus");

  ui_text_color_box = new QWidget(this);
  ui_text_color_box->setAttribute(Qt::WA_StyledBackground);
  ui_text_color_box->setObjectName("ui_text_color_box");

  ui_text_color = new QComboBox(ui_text_color_box);
  ui_text_color->setContextMenuPolicy(Qt::CustomContextMenu);
  ui_text_color->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  ui_text_color->setObjectName("ui_text_color");

  ui_text_color_apply = new AOButton(ao_app, ui_text_color_box);
  ui_text_color_apply->setEnabled(false);
  ui_text_color_apply->setObjectName("ui_text_color_apply");

  QHBoxLayout *text_color_row = new QHBoxLayout(ui_text_color_box);
  text_color_row->setContentsMargins(0, 0, 0, 0);
  text_color_row->setSpacing(0);
  text_color_row->addWidget(ui_text_color, 1);
  text_color_row->addWidget(ui_text_color_apply);

  ui_music_slider = new QSlider(Qt::Horizontal, this);
  ui_music_slider->setRange(0, 100);
  ui_music_slider->setValue(Options::getInstance().musicVolume());
  ui_music_slider->setObjectName("ui_music_slider");

  ui_sfx_slider = new QSlider(Qt::Horizontal, this);
  ui_sfx_slider->setRange(0, 100);
  ui_sfx_slider->setValue(Options::getInstance().sfxVolume());
  ui_sfx_slider->setObjectName("ui_sfx_slider");

  ui_blip_slider = new QSlider(Qt::Horizontal, this);
  ui_blip_slider->setRange(0, 100);
  ui_blip_slider->setValue(Options::getInstance().blipVolume());
  ui_blip_slider->setObjectName("ui_blip_slider");

  ui_mute_list = new QListWidget(this);
  ui_mute_list->setObjectName("ui_mute_list");

  ui_pair_list = new QListWidget(this);
  ui_pair_list->setObjectName("ui_pair_list");

  ui_pair_offset_spinbox = new QSpinBox(this);
  ui_pair_offset_spinbox->setRange(-100, 100);
  ui_pair_offset_spinbox->setSuffix("% x");
  ui_pair_offset_spinbox->setObjectName("ui_pair_offset_spinbox");

  ui_pair_vert_offset_spinbox = new QSpinBox(this);
  ui_pair_vert_offset_spinbox->setRange(-100, 100);
  ui_pair_vert_offset_spinbox->setSuffix("% y");
  ui_pair_vert_offset_spinbox->setObjectName("ui_pair_vert_offset_spinbox");

  ui_pair_order_dropdown = new QComboBox(this);
  ui_pair_order_dropdown->addItem(tr("To front"));
  ui_pair_order_dropdown->addItem(tr("To behind"));
  ui_pair_order_dropdown->setObjectName("ui_pair_order_dropdown");

  ui_pair_button = new AOButton(ao_app, this);
  ui_pair_button->setObjectName("ui_pair_button");

  ui_evidence_button = new AOButton(ao_app, this);
  ui_evidence_button->setContextMenuPolicy(Qt::CustomContextMenu);
  ui_evidence_button->setObjectName("ui_evidence_button");

  initialize_emotes();
  initialize_evidence();

  // TODO : Properly handle widget creation order.
  ui_mute_list->raise();
  ui_pair_list->raise();

  construct_char_select();

  connect(ui_vp_objection, &SplashAnimationLayer::finishedPlayback, this, &Courtroom::objection_done);
  connect(ui_vp_player_char, &CharacterAnimationLayer::finishedPreOrPostEmotePlayback, this, &Courtroom::preanim_done);
  connect(ui_vp_player_char, &CharacterAnimationLayer::shakeEffect, this, &Courtroom::do_screenshake);
  connect(ui_vp_player_char, &CharacterAnimationLayer::flashEffect, this, &Courtroom::do_flash);
  connect(ui_vp_player_char, &CharacterAnimationLayer::soundEffect, this, &Courtroom::play_char_sfx);

  connect(sfx_delay_timer, &QTimer::timeout, this, &Courtroom::play_sfx);

  connect(chat_tick_timer, &QTimer::timeout, this, &Courtroom::chat_tick);

  connect(ui_pos_dropdown, &QComboBox::currentTextChanged, this, &Courtroom::on_pos_dropdown_changed);
  connect(ui_pos_dropdown, &QComboBox::customContextMenuRequested, this, &Courtroom::on_pos_dropdown_context_menu_requested);
  connect(ui_pos_remove, &AOButton::clicked, this, &Courtroom::on_pos_remove_clicked);

  connect(ui_iniswap_dropdown, &QComboBox::currentIndexChanged, this, &Courtroom::on_iniswap_dropdown_changed);
  connect(ui_iniswap_dropdown, &QComboBox::customContextMenuRequested, this, &Courtroom::on_iniswap_context_menu_requested);
  connect(ui_iniswap_remove, &AOButton::clicked, this, &Courtroom::on_iniswap_remove_clicked);

  connect(ui_sfx_dropdown, &QComboBox::currentIndexChanged, this, &Courtroom::on_sfx_dropdown_changed);
  connect(ui_sfx_dropdown, &QComboBox::editTextChanged, this, &Courtroom::on_sfx_dropdown_custom);
  connect(ui_sfx_dropdown, &QComboBox::customContextMenuRequested, this, &Courtroom::on_sfx_context_menu_requested);
  connect(ui_sfx_remove, &AOButton::clicked, this, &Courtroom::on_sfx_remove_clicked);

  connect(ui_effects_dropdown, &QComboBox::currentIndexChanged, this, &Courtroom::on_effects_dropdown_changed);
  connect(ui_effects_dropdown, &QComboBox::customContextMenuRequested, this, &Courtroom::on_effects_context_menu_requested);

  connect(ui_music_search, &QLineEdit::returnPressed, this, &Courtroom::on_music_search_return_pressed);
  connect(ui_mute_list, &QListWidget::clicked, this, &Courtroom::on_mute_list_clicked);

  connect(ui_ic_chat_message, &AOPlainTextEdit::returnPressed, this, &Courtroom::on_chat_return_pressed);

  connect(ui_ooc_chat_message, &QLineEdit::returnPressed, this, &Courtroom::on_ooc_return_pressed);

  connect(ui_music_list, &QTreeWidget::itemDoubleClicked, this, &Courtroom::on_music_list_double_clicked);
  connect(ui_music_list, &QTreeWidget::customContextMenuRequested, this, &Courtroom::on_music_list_context_menu_requested);

  connect(ui_area_list, &QTreeWidget::itemDoubleClicked, this, &Courtroom::on_area_list_double_clicked);
  connect(ui_player_list_area, &QComboBox::currentIndexChanged, this, &Courtroom::filterPlayerList);

  connect(ui_hold_it, &AOButton::clicked, this, &Courtroom::on_hold_it_clicked);
  connect(ui_objection, &AOButton::clicked, this, &Courtroom::on_objection_clicked);
  connect(ui_take_that, &AOButton::clicked, this, &Courtroom::on_take_that_clicked);
  connect(ui_custom_objection, &AOButton::clicked, this, &Courtroom::on_custom_objection_clicked);
  connect(ui_custom_objection, &AOButton::customContextMenuRequested, this, &Courtroom::show_custom_objection_menu);

  connect(ui_realization, &AOButton::clicked, this, &Courtroom::on_realization_clicked);
  connect(ui_screenshake, &AOButton::clicked, this, &Courtroom::on_screenshake_clicked);

  connect(ui_mute, &AOButton::clicked, this, &Courtroom::on_mute_clicked);

  connect(ui_defense_minus, &AOButton::clicked, this, &Courtroom::on_defense_minus_clicked);
  connect(ui_defense_plus, &AOButton::clicked, this, &Courtroom::on_defense_plus_clicked);
  connect(ui_prosecution_minus, &AOButton::clicked, this, &Courtroom::on_prosecution_minus_clicked);
  connect(ui_prosecution_plus, &AOButton::clicked, this, &Courtroom::on_prosecution_plus_clicked);

  connect(ui_text_color, &QComboBox::currentIndexChanged, this, &Courtroom::on_text_color_changed);
  connect(ui_text_color, &QComboBox::customContextMenuRequested, this, &Courtroom::on_text_color_context_menu_requested);
  connect(ui_ic_chat_message, &AOPlainTextEdit::copyAvailable, this, &Courtroom::refresh_text_color_apply);
  connect(ui_text_color_apply, &AOButton::clicked, this, &Courtroom::on_text_color_apply_clicked);

  connect(ui_music_slider, &QSlider::valueChanged, this, &Courtroom::on_music_slider_moved);
  connect(ui_sfx_slider, &QSlider::valueChanged, this, &Courtroom::on_sfx_slider_moved);
  connect(ui_blip_slider, &QSlider::valueChanged, this, &Courtroom::on_blip_slider_moved);

  connect(ui_ooc_toggle, &AOButton::clicked, this, &Courtroom::on_ooc_toggle_clicked);

  connect(ui_music_search, &QLineEdit::textChanged, this, &Courtroom::on_music_search_edited);

  connect(ui_witness_testimony, &AOButton::clicked, this, &Courtroom::on_witness_testimony_clicked);
  connect(ui_cross_examination, &AOButton::clicked, this, &Courtroom::on_cross_examination_clicked);
  connect(ui_guilty, &AOButton::clicked, this, &Courtroom::on_guilty_clicked);
  connect(ui_not_guilty, &AOButton::clicked, this, &Courtroom::on_not_guilty_clicked);

  connect(ui_change_character, &AOButton::clicked, this, &Courtroom::on_change_character_clicked);
  connect(ui_reload_theme, &AOButton::clicked, this, &Courtroom::on_reload_theme_clicked);
  connect(ui_call_mod, &AOButton::clicked, this, &Courtroom::on_call_mod_clicked);
  connect(ui_settings, &AOButton::clicked, this, &Courtroom::on_settings_clicked);
  connect(ui_switch_area_music, &AOButton::clicked, this, &Courtroom::on_switch_area_music_clicked);

  connect(ui_pre, &AOButton::clicked, this, &Courtroom::focus_ic_input);
  connect(ui_flip, &AOButton::clicked, this, &Courtroom::focus_ic_input);
  connect(ui_additive, &AOButton::clicked, this, &Courtroom::on_additive_clicked);
  connect(ui_guard, &AOButton::clicked, this, &Courtroom::focus_ic_input);
  connect(ui_slide_enable, &AOButton::clicked, this, &Courtroom::focus_ic_input);

  connect(ui_pair_button, &AOButton::clicked, this, &Courtroom::on_pair_clicked);
  connect(ui_pair_list, &QListWidget::clicked, this, &Courtroom::on_pair_list_clicked);
  connect(ui_pair_offset_spinbox, &QSpinBox::valueChanged, this, &Courtroom::on_pair_offset_changed);
  connect(ui_pair_vert_offset_spinbox, &QSpinBox::valueChanged, this, &Courtroom::on_pair_vert_offset_changed);
  connect(ui_pair_order_dropdown, &QComboBox::currentIndexChanged, this, &Courtroom::on_pair_order_dropdown_changed);

  connect(ui_evidence_button, &AOButton::clicked, this, &Courtroom::on_evidence_button_clicked);
  connect(ui_evidence_button, &QComboBox::customContextMenuRequested, this, &Courtroom::on_evidence_context_menu_requested);

  connect(qApp, &QApplication::applicationStateChanged, this, &Courtroom::on_application_state_changed);

  connect(ui_vp_evidence_display, &AOEvidenceDisplay::show_evidence_details, this, &Courtroom::show_evidence);

  connect(m_screenslide_timer, &ScreenSlideTimer::finished, this, &Courtroom::post_transition_cleanup);

  connect(&server_settings, &ServerSettingsHandle::settingsChanged, this, &Courtroom::apply_server_settings);

  m_status_scroll_timer = new QTimer(this);
  m_status_scroll_timer->setInterval(StatusScrollInterval);
  connect(m_status_scroll_timer, &QTimer::timeout, this, &Courtroom::status_scroll);
  m_status_scroll_timer->start();

  connect(&area_registry, &AreaRegistry::added, this, &Courtroom::list_areas);
  connect(&area_registry, &AreaRegistry::removed, this, &Courtroom::list_areas);
  connect(&area_registry, &AreaRegistry::updated, this, &Courtroom::refresh_area);
  connect(&area_registry, &AreaRegistry::added, this, &Courtroom::listPlayerListAreas);
  connect(&area_registry, &AreaRegistry::removed, this, &Courtroom::listPlayerListAreas);
  connect(&area_registry, &AreaRegistry::updated, this, &Courtroom::listPlayerListAreas);

  connect(&player_registry, &PlayerRegistry::added, this, &Courtroom::refresh_taken_chars);
  connect(&player_registry, &PlayerRegistry::removed, this, &Courtroom::refresh_taken_chars);
  connect(&player_registry, &PlayerRegistry::updated, this, &Courtroom::refresh_taken_chars);

  connect(&player_registry, &PlayerRegistry::added, this, &Courtroom::set_pair_list);
  connect(&player_registry, &PlayerRegistry::removed, this, &Courtroom::set_pair_list);
  connect(&player_registry, &PlayerRegistry::updated, this, &Courtroom::set_pair_list);
  connect(&player_registry, &PlayerRegistry::cleared, this, &Courtroom::set_pair_list);

  connect(&player_registry, &PlayerRegistry::added, this, &Courtroom::set_mute_list);
  connect(&player_registry, &PlayerRegistry::updated, this, &Courtroom::set_mute_list);
  connect(&player_registry, &PlayerRegistry::cleared, this, &Courtroom::set_mute_list);
  connect(&player_registry, &PlayerRegistry::removed, this, [this](theory::PlayerId id) {
    muted_players.remove(id);
    set_mute_list();
  });

  connect(&player_registry, &PlayerRegistry::added, this, &Courtroom::list_areas);
  connect(&player_registry, &PlayerRegistry::removed, this, &Courtroom::list_areas);
  connect(&player_registry, &PlayerRegistry::updated, this, &Courtroom::list_areas);

  for (Timer *l_timer : timers)
  {
    if (l_timer->id() < 0 || l_timer->id() >= MAX_CLOCKS)
    {
      continue;
    }

    connect(l_timer, &Timer::stateChanged, this, [this, l_timer] { refresh_clock(l_timer); });
    connect(l_timer, &Timer::remainingMsChanged, this, [this, l_timer] { refresh_clock(l_timer); });
    connect(l_timer, &Timer::visibilityChanged, this, [this, l_timer] { refresh_clock(l_timer); });
    refresh_clock(l_timer);
  }

  connect(&player_registry, &PlayerRegistry::updated, this, [this](theory::PlayerId id) {
    if (id != ao_app->m_player_id)
    {
      return;
    }

    if (const auto me = player_registry.player(id))
    {
      _currentArea = me->areaId;
      filterPlayerList();
    }
  });

  set_widgets();

  set_char_select();

  apply_client_settings();
}

spritechat::Courtroom::~Courtroom()
{
  // save sound settings
  Options::getInstance().setMusicVolume(ui_music_slider->value());
  Options::getInstance().setSfxVolume(ui_sfx_slider->value());
  Options::getInstance().setBlipVolume(ui_blip_slider->value());

  delete music_player;
  delete ambient_player;
  delete sfx_player;
  delete objection_player;
  delete blip_player;
}

void spritechat::Courtroom::on_application_state_changed(Qt::ApplicationState state)
{
  // Unsuppressed
  suppress_audio = 0;
  if (state != Qt::ApplicationActive)
  {
    // Suppressed audio setting
    suppress_audio = Options::getInstance().defaultSuppressAudio();
  }

  update_audio_volume();
}

void spritechat::Courtroom::update_audio_volume()
{
  float remaining_percent = 1.0f - static_cast<float>(suppress_audio / 100.0f);
  if (remaining_percent > 1)
  {
    remaining_percent = 1;
  }

  if (remaining_percent < 0)
  {
    remaining_percent = 0;
  }

  music_player->setVolume(ui_music_slider->value() * remaining_percent); // set music
  // Set the ambience and other misc. music layers
  ambient_player->setVolume(ui_sfx_slider->value() * remaining_percent);
  sfx_player->setVolume(ui_sfx_slider->value() * remaining_percent);
  objection_player->setVolume(ui_sfx_slider->value() * remaining_percent);
  blip_player->setVolume(ui_blip_slider->value() * remaining_percent);
}

void spritechat::Courtroom::set_characters(const QList<theory::CharacterId> &characters)
{
  char_list = characters;
  taken_chars.clear();
}

void spritechat::Courtroom::set_music(const QList<theory::MusicPlaylist> &f_playlists)
{
  music_list = f_playlists;
}

std::optional<theory::MusicTrack> spritechat::Courtroom::find_track(const QString &f_file_name) const
{
  for (const theory::MusicPlaylist &i_playlist : music_list)
  {
    for (const theory::MusicTrack &i_track : i_playlist.tracks)
    {
      if (i_track.fileName == f_file_name)
      {
        return i_track;
      }
    }
  }

  return std::nullopt;
}

spritechat::PlayerListWidget *spritechat::Courtroom::playerList()
{
  return ui_player_list;
}

void spritechat::Courtroom::apply_server_settings()
{
  ui_ooc_chat_name_box->setMaxLength(server_settings->maxNameLength);
  ui_ic_chat_name_box->setMaxLength(server_settings->maxCharacterNameLength);
  ui_ooc_chat_message_box->setMaxLength(server_settings->maxMessageLength);
  ui_ic_chat_message_box->setMaxLength(server_settings->maxIcMessageLength);

  if (server_settings->messageOfTheDay != shown_motd)
  {
    shown_motd = server_settings->messageOfTheDay;
    append_server_chatmessage(tr("SERVER"), QStringLiteral("=== MOTD ===\r\n%1\r\n=============").arg(shown_motd), QStringLiteral("1"));
  }
}

void spritechat::Courtroom::apply_client_settings()
{
  playerList()->reloadPlayers();

  const int capacity = Options::getInstance().messageCapacity();
  ui_ic_chat_message->setCapacity(capacity);
  ui_ooc_chat_message->setCapacity(capacity);

  const theory::MousewheelGridNavigator::Direction direction = Options::getInstance().mousewheelGridNavigationReversed() ? theory::MousewheelGridNavigator::Reversed : theory::MousewheelGridNavigator::Normal;
  char_button_navigator->setDirection(direction);
  emote_navigator->setDirection(direction);
  ui_evidence_public->setMousewheelDirection(direction);
  ui_evidence_private->setMousewheelDirection(direction);

  const double threshold = Options::getInstance().overflowWarningThreshold() / 100.0;
  ui_ic_chat_name_box->setThreshold(threshold);
  ui_ic_chat_message_box->setThreshold(threshold);
  ui_ooc_chat_message_box->setThreshold(threshold);
  ui_ooc_chat_name_box->setThreshold(threshold);
  ui_evidence_public->updateOverflowWarning();
  ui_evidence_private->updateOverflowWarning();
}

void spritechat::Courtroom::set_courtroom_size()
{
  QString filename = "courtroom_design.ini";
  pos_size_type f_courtroom = ao_app->get_element_dimensions("courtroom", filename);

  if (f_courtroom.width < 0 || f_courtroom.height < 0)
  {
    zWarning(log::ui) << "did not find courtroom width or height in " << filename;

    this->setFixedSize(714, 668);
  }
  else
  {
    m_courtroom_width = f_courtroom.width;
    m_courtroom_height = f_courtroom.height;

    this->setFixedSize(m_courtroom_width, m_courtroom_height);
  }

  ui_background->move(0, 0);
  ui_background->resize(m_courtroom_width, m_courtroom_height);
  ui_background->setImage("courtroombackground");
}

void spritechat::Courtroom::set_mute_list()
{
  ui_mute_list->clear();

  const auto me = player_registry.player(ao_app->m_player_id);
  if (!me)
  {
    return;
  }

  const theory::AreaId my_area = me->areaId;
  const QList<PlayerInfo> others = player_registry.playersIf([this, my_area](const PlayerInfo &player) { return player.id != ao_app->m_player_id && (player.areaId == my_area || muted_players.contains(player.id)) && player.character != theory::NoCharacterId; });

  for (const PlayerInfo &player : others)
  {
    QString label = "[" + QString::number(player.id) + "] " + player.character.toString();
    if (muted_players.contains(player.id))
    {
      label.append(" [x]");
    }

    QListWidgetItem *item = new QListWidgetItem(label, ui_mute_list);
    item->setData(Qt::UserRole, player.id);
  }
}

void spritechat::Courtroom::set_pair_list()
{
  ui_pair_list->clear();

  const auto me = player_registry.player(ao_app->m_player_id);
  if (!me)
  {
    other_player_id = theory::NoPlayerId;
    return;
  }

  const theory::AreaId my_area = me->areaId;
  const QList<PlayerInfo> partners = player_registry.playersIf([this, my_area](const PlayerInfo &player) { return player.id != ao_app->m_player_id && (player.areaId == my_area || player.id == other_player_id) && player.character != theory::NoCharacterId; });

  bool partner_listed = false;
  for (const PlayerInfo &player : partners)
  {
    QString label = "[" + QString::number(player.id) + "] " + player.character.toString();
    if (player.id == other_player_id)
    {
      label.append(" [x]");
      partner_listed = true;
    }

    QListWidgetItem *item = new QListWidgetItem(label, ui_pair_list);
    item->setData(Qt::UserRole, player.id);
  }

  if (!partner_listed)
  {
    other_player_id = theory::NoPlayerId;
  }
}

void spritechat::Courtroom::set_widgets()
{
  QString filename = "courtroom_design.ini";

  set_fonts();
  set_size_and_pos(ui_viewport, "viewport");

  // Show all CCCC features.
  // We also do this this soon so that set_size_and_pos can hide them all later,
  // if needed.
  ui_pair_button->show();
  ui_immediate->show();
  ui_ic_chat_name->show();
  ui_ic_chat_name->setEnabled(true);

  // We also show the non-server-dependent client additions.
  // Once again, if the theme can't display it, set_move_and_pos will catch
  // them.
  ui_settings->show();

  // make the BG's reload
  ui_vp_background->restartPlayback();
  ui_vp_desk->restartPlayback();

  ui_vp_background->move(0, 0);
  ui_vp_background->resize(ui_viewport->width(), ui_viewport->height());

  ui_vp_speedlines->move(0, 0);
  ui_vp_speedlines->resize(ui_viewport->width(), ui_viewport->height());

  ui_vp_player_char->move(0, 0);
  ui_vp_player_char->resize(ui_viewport->width(), ui_viewport->height());

  ui_vp_sideplayer_char->move(0, 0);
  ui_vp_sideplayer_char->resize(ui_viewport->width(), ui_viewport->height());

  ui_vp_dummy_char->move(0, 0);
  ui_vp_dummy_char->resize(ui_viewport->width(), ui_viewport->height());
  ui_vp_sidedummy_char->move(0, 0);
  ui_vp_sidedummy_char->resize(ui_viewport->width(), ui_viewport->height());

  // the AO2 desk element
  ui_vp_desk->move(0, 0);
  ui_vp_desk->resize(ui_viewport->width(), ui_viewport->height());

  ui_vp_evidence_display->move(0, 0);
  ui_vp_evidence_display->combo_resize(ui_viewport->width(), ui_viewport->height());

  // layering shenanigans with ui_vp_chatbox prevent us from doing the sensible
  // thing, which is to parent these to ui_viewport. instead, AOLayer handles
  // masking so we don't overlap parts of the UI, and they become free floating
  // widgets.
  ui_vp_testimony->move(ui_viewport->x(), ui_viewport->y());
  ui_vp_testimony->resize(ui_viewport->width(), ui_viewport->height());

  ui_vp_effect->move(ui_viewport->x(), ui_viewport->y());
  ui_vp_effect->resize(ui_viewport->width(), ui_viewport->height());

  ui_vp_wtce->move(ui_viewport->x(), ui_viewport->y());
  ui_vp_wtce->resize(ui_viewport->width(), ui_viewport->height());

  ui_vp_objection->move(ui_viewport->x(), ui_viewport->y());
  ui_vp_objection->resize(ui_viewport->width(), ui_viewport->height());

  log_maximum_blocks = Options::getInstance().maxLogSize();

  bool regenerate = log_goes_downwards != Options::getInstance().logDirectionDownwards() || log_colors != Options::getInstance().colorLogEnabled() || log_newline != Options::getInstance().logNewline() || log_ic_actions != Options::getInstance().logIcActions() || log_margin != Options::getInstance().logMargin() || log_timestamp != Options::getInstance().logTimestampEnabled() || log_timestamp_format != Options::getInstance().logTimestampFormat() ||
                    custom_shownames != Options::getInstance().customShownameEnabled();
  log_goes_downwards = Options::getInstance().logDirectionDownwards();
  log_colors = Options::getInstance().colorLogEnabled();
  log_newline = Options::getInstance().logNewline();
  log_ic_actions = Options::getInstance().logIcActions();
  log_margin = Options::getInstance().logMargin();
  log_timestamp = Options::getInstance().logTimestampEnabled();
  log_timestamp_format = Options::getInstance().logTimestampFormat();

  custom_shownames = Options::getInstance().customShownameEnabled();
  if (regenerate)
  {
    regenerate_ic_chatlog();
  }

  set_size_and_pos(ui_ic_chatlog, "ic_chatlog");
  ui_ic_chatlog->setFrameShape(QFrame::NoFrame);
  ui_ic_chatlog->setPlaceholderText(log_goes_downwards ? "▼ " + tr("Log goes down") + " ▼" : "▲ " + tr("Log goes up") + " ▲");

  set_size_and_pos(ui_debug_log, "ms_chatlog"); // Old name, still use it to not break compatibility
  ui_debug_log->setFrameShape(QFrame::NoFrame);

  set_size_and_pos(ui_server_chatlog, "server_chatlog");
  ui_server_chatlog->setFrameShape(QFrame::NoFrame);

  set_size_and_pos(ui_mute_list, "mute_list");
  ui_mute_list->hide();

  set_size_and_pos(ui_pair_list, "pair_list");
  ui_pair_list->hide();
  ui_pair_list->setToolTip(tr("Select a player you wish to pair with."));

  set_size_and_pos(ui_pair_offset_spinbox, "pair_offset_spinbox");
  ui_pair_offset_spinbox->hide();
  ui_pair_offset_spinbox->setToolTip(tr("Change the horizontal percentage offset of your character's position "
                                        "from the "
                                        "center of the screen."));

  set_size_and_pos(ui_pair_vert_offset_spinbox, "pair_vert_offset_spinbox");
  ui_pair_vert_offset_spinbox->hide();
  ui_pair_vert_offset_spinbox->setToolTip(tr("Change the vertical percentage offset of your character's position "
                                             "from the "
                                             "center of the screen."));

  ui_pair_order_dropdown->hide();
  set_size_and_pos(ui_pair_order_dropdown, "pair_order_dropdown");
  ui_pair_order_dropdown->setToolTip(tr("Change the order of appearance for your character."));

  set_size_and_pos(ui_pair_button, "pair_button");
  ui_pair_button->setImage("pair_button");
  ui_pair_button->setToolTip(tr("Display the list of players to pair with."));

  set_size_and_pos(ui_area_list, "music_list");
  ui_area_list->header()->setMinimumSectionSize(ui_area_list->width());

  set_size_and_pos(ui_music_list, "music_list");
  ui_music_list->header()->setMinimumSectionSize(ui_music_list->width());
  QString music_list_indentation = ao_app->get_design_element("music_list_indent", "courtroom_design.ini");
  if (music_list_indentation == "")
  {
    ui_music_list->resetIndentation();
  }
  else
  {
    ui_music_list->setIndentation(music_list_indentation.toInt());
  }

  set_size_and_pos(ui_player_list_box, "player_list");
  ui_player_list_box->show();

  QString music_list_animated = ao_app->get_design_element("music_list_animated", "courtroom_design.ini");
  ui_music_list->setAnimated(music_list_animated == "1" || music_list_animated.startsWith("true"));

  set_size_and_pos(ui_music_name, "music_name");

  ui_music_display->move(0, 0);
  pos_size_type design_ini_result = ao_app->get_element_dimensions("music_display", "courtroom_design.ini");

  if (design_ini_result.width < 0 || design_ini_result.height < 0)
  {
    zWarning(log::ui) << "could not find \"music_display\" in courtroom_design.ini";
    ui_music_display->hide();
  }
  else
  {
    ui_music_display->move(design_ini_result.x, design_ini_result.y);
    ui_music_display->resize(design_ini_result.width, design_ini_result.height);
  }

  ui_music_display->loadAndPlayAnimation("music_display", "");

  for (int i = 0; i < MAX_CLOCKS; i++)
  {
    set_size_and_pos(ui_clock[i], "clock_" + QString::number(i));
  }

  set_size_and_pos(ui_ic_chat_message_box, "ao2_ic_chat_message");
  set_size_and_pos(ui_ic_chat_name_box, "ao2_ic_chat_name");

  initialize_chatbox();

  ui_vp_sticker->move(ui_viewport->x(), ui_viewport->y());
  ui_vp_sticker->resize(ui_viewport->width(), ui_viewport->height());

  set_size_and_pos(ui_ooc_chat_message_box, "ooc_chat_message");

  set_size_and_pos(ui_ooc_chat_name_box, "ooc_chat_name");

  set_size_and_pos(ui_music_search, "music_search");

  set_size_and_pos(ui_emote_dropdown, "emote_dropdown");
  ui_emote_dropdown->setToolTip(tr("Set your character's emote to play on your next message."));

  set_size_and_pos(ui_pos_dropdown, "pos_dropdown");
  ui_pos_dropdown->setToolTip(tr("Set your character's supplementary background."));

  set_size_and_pos(ui_pos_remove, "pos_remove");
  ui_pos_remove->setText("X");
  ui_pos_remove->setImage("evidencex");
  ui_pos_remove->setToolTip(tr("Reset your character's supplementary background to its default."));
  ui_pos_remove->hide();

  set_size_and_pos(ui_iniswap_dropdown, "iniswap_dropdown");
  ui_iniswap_dropdown->setEditable(true);
  ui_iniswap_dropdown->setInsertPolicy(QComboBox::InsertAtBottom);
  ui_iniswap_dropdown->setToolTip(tr("Set an 'iniswap', or an alternative character folder to refer to "
                                     "from your current character.\n"
                                     "Edit by typing and pressing Enter, [X] to remove. This saves to your "
                                     "base/iniswaps.ini"));

  set_size_and_pos(ui_iniswap_remove, "iniswap_remove");
  ui_iniswap_remove->setText("X");
  ui_iniswap_remove->setImage("evidencex");
  ui_iniswap_remove->setToolTip(tr("Remove the currently selected iniswap from the list and return to "
                                   "the original character folder."));
  ui_iniswap_remove->hide();

  set_size_and_pos(ui_sfx_dropdown, "sfx_dropdown");
  ui_sfx_dropdown->setEditable(true);
  ui_sfx_dropdown->setInsertPolicy(QComboBox::NoInsert);
  ui_sfx_dropdown->setToolTip(tr("Set a sound effect to play on your next 'Preanim'. Leaving it on "
                                 "Default will use the emote-defined sound (if any).\n"
                                 "Edit by typing and pressing Enter, [X] to remove. This saves to your "
                                 "base/characters/<charname>/soundlist.ini"));

  set_size_and_pos(ui_sfx_remove, "sfx_remove");
  ui_sfx_remove->setText("X");
  ui_sfx_remove->setImage("evidencex");
  ui_sfx_remove->setToolTip(tr("Remove the currently selected sound effect."));
  ui_sfx_remove->hide();

  set_iniswap_dropdown();

  set_size_and_pos(ui_effects_dropdown, "effects_dropdown");
  ui_effects_dropdown->setInsertPolicy(QComboBox::InsertAtBottom);
  ui_effects_dropdown->setToolTip(tr("Choose an effect to play on your next spoken message.\n"
                                     "The effects are defined in your theme/effects/effects.ini. Your "
                                     "character can define custom effects by\n"
                                     "char.ini [Options] category, effects = 'miscname' where it refers "
                                     "to misc/<miscname>/effects.ini to read the effects."));
  // Todo: recode this entire fucking system with these dumbass goddamn ini's
  // why is everything so specifically coded for all these purposes is ABSTRACT
  // CODING not a thing now huh what the FUCK why do I gotta do this pleASE FOR
  // THE LOVE OF GOD SPARE ME FROM THIS FRESH HELL btw i still love coding.
  QPoint p_point = ao_app->get_button_spacing("effects_icon_size", filename);
  ui_effects_dropdown->setIconSize(QSize(p_point.x(), p_point.y()));

  set_size_and_pos(ui_defense_bar, "defense_bar");
  ui_defense_bar->setImage("defensebar" + QString::number(defense_bar_state));

  set_size_and_pos(ui_prosecution_bar, "prosecution_bar");
  ui_prosecution_bar->setImage("prosecutionbar" + QString::number(prosecution_bar_state));

  set_size_and_pos(ui_music_label, "music_label");
  ui_music_label->setText(tr("Music"));
  set_size_and_pos(ui_sfx_label, "sfx_label");
  ui_sfx_label->setText(tr("Sfx"));
  set_size_and_pos(ui_blip_label, "blip_label");
  ui_blip_label->setText(tr("Blips"));

  set_size_and_pos(ui_hold_it, "hold_it");
  ui_hold_it->setText(tr("Hold It!"));
  ui_hold_it->setToolTip(tr("When this is turned on, your next in-character "
                            "message will be a shout!"));
  ui_hold_it->setImage("holdit");

  set_size_and_pos(ui_objection, "objection");
  ui_objection->setText(tr("Objection!"));
  ui_objection->setToolTip(tr("When this is turned on, your next in-character "
                              "message will be a shout!"));
  ui_objection->setImage("objection");

  set_size_and_pos(ui_take_that, "take_that");
  ui_take_that->setText(tr("Take That!"));
  ui_take_that->setToolTip(tr("When this is turned on, your next in-character "
                              "message will be a shout!"));
  ui_take_that->setImage("takethat");

  set_size_and_pos(ui_ooc_toggle, "ooc_toggle");
  ui_ooc_toggle->setText(tr("Server"));
  ui_ooc_toggle->setToolTip(tr("Toggle between server chat and global AO2 chat."));

  set_size_and_pos(ui_witness_testimony, "witness_testimony");
  ui_witness_testimony->setImage("witnesstestimony");
  ui_witness_testimony->setToolTip(tr("This will display the animation in the "
                                      "viewport as soon as it is pressed."));
  set_size_and_pos(ui_cross_examination, "cross_examination");
  ui_cross_examination->setImage("crossexamination");
  ui_cross_examination->setToolTip(tr("This will display the animation in the "
                                      "viewport as soon as it is pressed."));

  set_size_and_pos(ui_guilty, "guilty");
  ui_guilty->setText(tr("Guilty!"));
  ui_guilty->setImage("guilty");
  ui_guilty->setToolTip(tr("This will display the animation in the viewport as "
                           "soon as it is pressed."));
  set_size_and_pos(ui_not_guilty, "not_guilty");
  ui_not_guilty->setImage("notguilty");
  ui_not_guilty->setToolTip(tr("This will display the animation in the "
                               "viewport as soon as it is pressed."));

  set_size_and_pos(ui_change_character, "change_character");
  ui_change_character->setText(tr("Change Character"));
  ui_change_character->setImage("change_character");
  ui_change_character->setToolTip(tr("Bring up the Character Select Screen and change your character."));

  set_size_and_pos(ui_reload_theme, "reload_theme");
  ui_reload_theme->setText(tr("Reload Theme"));
  ui_reload_theme->setImage("reload_theme");
  ui_reload_theme->setToolTip(tr("Refresh the theme and update all of the ui elements to match."));

  set_size_and_pos(ui_call_mod, "call_mod");
  ui_call_mod->setText(tr("Call Mod"));
  ui_call_mod->setImage("call_mod");
  ui_call_mod->setToolTip(tr("Request the attention of the current server's moderator."));

  set_size_and_pos(ui_settings, "settings");
  ui_settings->setText(tr("Settings"));
  ui_settings->setImage("courtroom_settings");
  if (ui_settings->icon().isNull())
  {
    ui_settings->setImage("settings"); // pre-2.10 filename
  }

  ui_settings->setToolTip(tr("Allows you to change various aspects of the client."));

  set_size_and_pos(ui_switch_area_music, "switch_area_music");
  ui_switch_area_music->setText(tr("A/M"));
  ui_switch_area_music->setImage("switch_area_music");
  ui_switch_area_music->setToolTip(tr("Switch between Areas and Music lists"));

  set_size_and_pos(ui_pre, "pre");
  ui_pre->setText(tr("Preanim"));
  ui_pre->setToolTip(tr("Play a single-shot animation as defined by the emote when checked."));

  ui_immediate->setToolTip(tr("If preanim is checked, display the input text immediately as the "
                              "animation plays concurrently."));

  design_ini_result = ao_app->get_element_dimensions("immediate", "courtroom_design.ini");

  // If we don't have new-style naming, fall back to the old method
  if (design_ini_result.width < 0 || design_ini_result.height < 0)
  {
    set_size_and_pos(ui_immediate, "pre_no_interrupt");
    truncate_label_text(ui_immediate, "pre_no_interrupt");
  }
  else
  { // Adopt the based new method instead
    set_size_and_pos(ui_immediate, "immediate");
    truncate_label_text(ui_immediate, "immediate");
  }

  set_size_and_pos(ui_flip, "flip");
  ui_flip->setToolTip(tr("Mirror your character's emotes when checked."));

  set_size_and_pos(ui_additive, "additive");
  ui_additive->setToolTip(tr("Add text to your last spoken message when checked."));

  set_size_and_pos(ui_guard, "guard");
  ui_guard->setToolTip(tr("Do not listen to mod calls when checked, preventing them from "
                          "playing sounds or focusing attention on the window."));

  set_size_and_pos(ui_slide_enable, "slide_enable");
  ui_slide_enable->setToolTip(tr("Allow your messages to trigger slide animations when checked."));
  ui_slide_enable->show();

  set_size_and_pos(ui_custom_objection, "custom_objection");
  ui_custom_objection->setText(tr("Custom Shout!"));
  ui_custom_objection->setImage("custom");
  ui_custom_objection->setToolTip(tr("This will display the custom character-defined animation in the "
                                     "viewport as soon as it is pressed.\n"
                                     "To make one, your character's folder must contain "
                                     "custom.[webp/apng/gif/png] and custom.[wav/ogg/opus] sound effect"));

  set_size_and_pos(ui_realization, "realization");
  ui_realization->setImage("realization");
  ui_realization->setToolTip(tr("Play realization sound and animation in the viewport on the next "
                                "spoken message when checked."));

  set_size_and_pos(ui_screenshake, "screenshake");
  ui_screenshake->setImage("screenshake");
  ui_screenshake->setToolTip(tr("Shake the screen on next spoken message when checked."));

  set_size_and_pos(ui_mute, "mute_button");
  ui_mute->setText("Mute");
  ui_mute->setImage("mute");
  ui_mute->setToolTip(tr("Display the list of character folders you wish to mute."));

  set_size_and_pos(ui_defense_plus, "defense_plus");
  ui_defense_plus->setImage("defplus");
  ui_defense_plus->setToolTip(tr("Increase the health bar."));

  set_size_and_pos(ui_defense_minus, "defense_minus");
  ui_defense_minus->setImage("defminus");
  ui_defense_minus->setToolTip(tr("Decrease the health bar."));

  set_size_and_pos(ui_prosecution_plus, "prosecution_plus");
  ui_prosecution_plus->setImage("proplus");
  ui_prosecution_plus->setToolTip(tr("Increase the health bar."));

  set_size_and_pos(ui_prosecution_minus, "prosecution_minus");
  ui_prosecution_minus->setImage("prominus");
  ui_prosecution_minus->setToolTip(tr("Decrease the health bar."));

  set_size_and_pos(ui_text_color_box, "text_color");
  ui_text_color->setToolTip(tr("Change the text color of the spoken message."));
  ui_text_color_apply->setFixedSize(ui_text_color_box->height(), ui_text_color_box->height());
  ui_text_color_apply->setImage("text_color_apply");
  ui_text_color_apply->setToolTip(tr("Apply the color markup to the highlighted text."));
  set_text_color_dropdown();

  set_size_and_pos(ui_music_slider, "music_slider");
  set_size_and_pos(ui_sfx_slider, "sfx_slider");
  set_size_and_pos(ui_blip_slider, "blip_slider");

  set_size_and_pos(ui_back_to_lobby, "back_to_lobby");
  ui_back_to_lobby->setText(tr("Back to Lobby"));
  ui_back_to_lobby->setToolTip(tr("Return back to the server list."));

  set_char_buttons();

  set_size_and_pos(ui_char_select_left, "char_select_left");
  ui_char_select_left->setImage("arrow_left");

  set_size_and_pos(ui_char_select_right, "char_select_right");
  ui_char_select_right->setImage("arrow_right");

  set_size_and_pos(ui_spectator, "spectator");
  ui_spectator->setToolTip(tr("Become a spectator. You won't be able to "
                              "interact with the in-character screen."));

  // QCheckBox
  truncate_label_text(ui_guard, "guard");
  truncate_label_text(ui_pre, "pre");
  truncate_label_text(ui_flip, "flip");
  truncate_label_text(ui_slide_enable, "slide_enable");

  // QLabel
  truncate_label_text(ui_music_label, "music_label");
  truncate_label_text(ui_sfx_label, "sfx_label");
  truncate_label_text(ui_blip_label, "blip_label");

  free_brush = QBrush(ao_app->get_color("area_free_color", "courtroom_design.ini"));
  lfp_brush = QBrush(ao_app->get_color("area_lfp_color", "courtroom_design.ini"));
  casing_brush = QBrush(ao_app->get_color("area_casing_color", "courtroom_design.ini"));
  recess_brush = QBrush(ao_app->get_color("area_recess_color", "courtroom_design.ini"));
  rp_brush = QBrush(ao_app->get_color("area_rp_color", "courtroom_design.ini"));
  gaming_brush = QBrush(ao_app->get_color("area_gaming_color", "courtroom_design.ini"));
  building_brush = QBrush(ao_app->get_color("area_building_color", "courtroom_design.ini"));
  starting_brush = QBrush(ao_app->get_color("area_starting_color", "courtroom_design.ini"));
  locked_brush = QBrush(ao_app->get_color("area_locked_color", "courtroom_design.ini"));

  refresh_evidence();
}

void spritechat::Courtroom::set_fonts(const QString &p_char)
{
  QFont new_font = ao_app->default_font;
  int new_font_size = new_font.pointSize() * Options::getInstance().themeScalingFactor();
  new_font.setPointSize(new_font_size);
  QApplication::setFont(new_font);

  set_font(ui_vp_showname, "", "showname", p_char);
  set_font(ui_vp_message, "", "message", p_char);
  set_font(ui_ic_chatlog, "", "ic_chatlog", p_char);
  set_font(ui_debug_log, "", "debug_log", p_char);
  set_font(ui_server_chatlog, "", "server_chatlog", p_char);
  set_font(ui_music_list, "", "music_list", p_char);
  set_font(ui_area_list, "", "area_list", p_char);
  set_font(ui_music_name, "", "music_name", p_char);

  for (int i = 0; i < MAX_CLOCKS; i++)
  {
    set_font(ui_clock[i], "", "clock_" + QString::number(i), p_char);
  }

  set_stylesheets();
}

void spritechat::Courtroom::set_font(QWidget *widget, const QString &class_name, const QString &p_identifier, const QString &p_char, QString font_name, int f_pointsize)
{
  QString design_file = "courtroom_fonts.ini";
  if (f_pointsize <= 0)
  {
    f_pointsize = ao_app->get_design_element(p_identifier, design_file, ao_app->get_chat(p_char)).toInt() * Options::getInstance().themeScalingFactor();
  }

  if (font_name == "")
  {
    font_name = ao_app->get_design_element(p_identifier + "_font", design_file, ao_app->get_chat(p_char));
  }

  QString f_color_result = ao_app->get_design_element(p_identifier + "_color", design_file, ao_app->get_chat(p_char));
  QColor f_color(0, 0, 0);
  if (f_color_result != "")
  {
    QStringList color_list = f_color_result.split(",");

    if (color_list.size() >= 3)
    {
      f_color.setRed(color_list.at(0).toInt());
      f_color.setGreen(color_list.at(1).toInt());
      f_color.setBlue(color_list.at(2).toInt());
    }
  }

  bool bold = ao_app->get_design_element(p_identifier + "_bold", design_file, ao_app->get_chat(p_char)) == "1";       // is the font bold or not?
  bool antialias = ao_app->get_design_element(p_identifier + "_sharp", design_file, ao_app->get_chat(p_char)) != "1"; // is the font anti-aliased or not?

  bool outlined = ao_app->get_design_element(p_identifier + "_outlined", design_file, ao_app->get_chat(p_char)) == "1";
  QColor outline_color;
  int outline_width = 1;
  if (outlined)
  {
    QString outline_color_result = ao_app->get_design_element(p_identifier + "_outline_color", design_file, ao_app->get_chat(p_char));
    outline_color = QColor(0, 0, 0);
    if (outline_color_result != "")
    {
      QStringList o_color_list = outline_color_result.split(",");

      if (o_color_list.size() >= 3)
      {
        outline_color.setRed(o_color_list.at(0).toInt());
        outline_color.setGreen(o_color_list.at(1).toInt());
        outline_color.setBlue(o_color_list.at(2).toInt());
      }
    }

    outline_width = ao_app->get_design_element(p_identifier + "_outline_width", design_file, ao_app->get_chat(p_char)).toInt() * Options::getInstance().themeScalingFactor();
  }

  this->set_qfont(widget, class_name, get_qfont(font_name, f_pointsize, antialias), f_color, bold, outlined, outline_color, outline_width);
}

QFont spritechat::Courtroom::get_qfont(QString font_name, int f_pointsize, bool antialias)
{
  QFont font;
  if (font_name.isEmpty())
  {
    font_name = "Arial";
  }

  QFont::StyleStrategy style_strategy = QFont::PreferDefault;
  if (!antialias)
  {
    style_strategy = QFont::NoAntialias;
  }

  font = QFont(font_name, f_pointsize);
  font.setStyleHint(QFont::SansSerif, style_strategy);
  return font;
}

void spritechat::Courtroom::set_qfont(QWidget *widget, QString class_name, QFont font, QColor f_color, bool bold, bool outlined, QColor outline_color, int outline_width)
{
  if (class_name.isEmpty())
  {
    class_name = widget->metaObject()->className();
  }

  if (class_name == "AOChatboxLabel")
  { // Only shownames can be outlined
    ui_vp_showname->setIsOutlined(outlined);
    ui_vp_showname->setBrush(QBrush(f_color));
    ui_vp_showname->setPen(QPen(outline_color));
    ui_vp_showname->setOutlineThickness(outline_width);
  }

  font.setBold(bold);
  widget->setFont(font);

  QString style_sheet_string = class_name + " { color: rgba(" + QString::number(f_color.red()) + ", " + QString::number(f_color.green()) + ", " + QString::number(f_color.blue()) + ", 255);}";
  widget->setStyleSheet(style_sheet_string);
}

void spritechat::Courtroom::set_stylesheet(QWidget *widget)
{
  QString f_file = "courtroom_stylesheets.css";
  QString style_sheet_string = ao_app->get_stylesheet(f_file);
  if (style_sheet_string != "")
  {
    widget->setStyleSheet(style_sheet_string);
  }
}

void spritechat::Courtroom::set_stylesheets()
{
  set_stylesheet(this);
  this->setStyleSheet("QFrame { background-color:transparent; } "
                      "QAbstractItemView { background-color: transparent; color: black; } "
                      "QLineEdit { background-color:transparent; } "
                      "QPlainTextEdit { background-color:transparent; }" +
                      this->styleSheet());
}

bool spritechat::Courtroom::set_size_and_pos(QWidget *p_widget, const QString &p_identifier, const QString &p_misc)
{
  QString filename = "courtroom_design.ini";

  pos_size_type design_ini_result = ao_app->get_element_dimensions(p_identifier, filename, p_misc);

  if (design_ini_result.width < 0 || design_ini_result.height < 0)
  {
    zWarning(log::ui) << "could not find" << p_identifier << "in" << filename;
    p_widget->hide();
    return false;
  }

  p_widget->move(design_ini_result.x, design_ini_result.y);
  p_widget->resize(design_ini_result.width, design_ini_result.height);
  return true;
}

void spritechat::Courtroom::refresh_taken_chars()
{
  const auto me = player_registry.player(ao_app->m_player_id);
  const theory::AreaId my_area = me ? me->areaId : 0;
  const QList<PlayerInfo> in_area = player_registry.playersIf([my_area](const PlayerInfo &player) { return player.areaId == my_area && player.character != theory::NoCharacterId; });

  QSet<theory::CharacterId> f_taken;
  for (const PlayerInfo &player : in_area)
  {
    f_taken.insert(player.character);
  }

  if (f_taken == taken_chars)
  {
    return;
  }

  taken_chars = f_taken;
  filter_character_list();
}

void spritechat::Courtroom::enter_char_select()
{
  m_character = theory::NoCharacterId;

  if (char_list.size() > 0)
  {
    set_char_select();
  }
  else
  {
    update_character(m_character);
    enter_courtroom();
    set_courtroom_size();
  }

  set_mute_list();
  set_pair_list();
}

void spritechat::Courtroom::set_background(const QString &p_background, bool display)
{
  ui_vp_testimony->stopPlayback();
  current_background = p_background;
  ao_app->m_asset_lookup.setCurrentBackground(p_background);

  // Modern positions paired to their legacy counterparts for use in dropdown population
  // {"new", "old"}
  static QList<QPair<QString, QString>> legacy_positions = {{"def", "defenseempty"}, {"hld", "helperstand"}, {"pro", "prosecutorempty"}, {"hlp", "prohelperstand"}, {"wit", "witnessempty"}, {"jud", "judgestand"}, {"jur", "jurystand"}, {"sea", "seancestand"}};

  // Populate the dropdown list with all pos that exist on this bg
  QStringList pos_list = {};
  for (const QPair<QString, QString> &pos_pair : std::as_const(legacy_positions))
  {
    if (file_exists(ao_app->get_image_suffix(ao_app->get_background_path(pos_pair.first))) || // if we have 2.8-style positions, e.g. def.png, wit.webp, hld.apng
        file_exists(ao_app->get_image_suffix(ao_app->get_background_path(pos_pair.second))))  // if we have pre-2.8-style positions, e.g. defenseempty.png
    {
      pos_list.append(pos_pair.first); // the dropdown always uses the new style
    }
  }

  if (file_exists(ao_app->get_image_suffix(ao_app->get_background_path("court"))))
  {
    const QStringList overrides = {"def", "wit", "pro"};
    for (const QString &override_pos : overrides)
    {
      if (!ao_app->read_design_ini("court:" + override_pos + "/origin", ao_app->get_background_path("design.ini")).isEmpty())
      {
        pos_list.append(override_pos);
      }
    }
  }

  for (const QString &pos : ao_app->read_design_ini("positions", ao_app->get_background_path("design.ini")).split(","))
  {
    QString real_pos = pos.split(":")[0];
    if ((file_exists(ao_app->get_image_suffix(ao_app->get_background_path(real_pos)))))
    {
      pos_list.append(pos);
    }
  }

  set_pos_dropdown(pos_list);

  if (display)
  {
    ui_vp_speedlines->hide();
    ui_vp_player_char->stopPlayback();
    ui_vp_player_char->hide();
    ui_vp_sideplayer_char->stopPlayback();
    ui_vp_sideplayer_char->hide();
    ui_vp_effect->stopPlayback();
    ui_vp_effect->hide();
    ui_vp_message->hide();
    ui_vp_chatbox->setVisible(chatbox_always_show);
    // Show it if chatbox always shows
    if (Options::getInstance().characterStickerEnabled() && chatbox_always_show)
    {
      ui_vp_sticker->loadAndPlayAnimation(m_chatmessage.character.toString());
    }
    // Hide the face sticker
    else
    {
      ui_vp_sticker->stopPlayback();
    }

    // Stop the chat arrow from animating
    ui_vp_chat_arrow->hide();

    text_state = 2;
    anim_state = 3;
    ui_vp_objection->stopPlayback();
    chat_tick_timer->stop();
    ui_vp_evidence_display->reset();
    set_scene(true, current_or_default_side());
  }
}

void spritechat::Courtroom::set_side(const QString &p_side)
{
  ui_pos_dropdown->setCurrentText(p_side);
}

void spritechat::Courtroom::set_pos_dropdown(const QStringList &pos_dropdowns)
{
  QString current_pos = current_or_default_side();

  ui_pos_dropdown->clear();
  for (int n = 0; n < pos_dropdowns.size(); ++n)
  {
    QString pos = pos_dropdowns.at(n);

    ui_pos_dropdown->addItem(pos);

    QPixmap image = QPixmap(ao_app->get_image_suffix(ao_app->get_background_path(ao_app->get_pos_path(pos).background)));
    if (!image.isNull())
    {
      image = image.scaledToHeight(ui_pos_dropdown->iconSize().height());
    }

    ui_pos_dropdown->setItemIcon(n, image);
  }

  ui_pos_dropdown->setCurrentText(current_pos);
}

void spritechat::Courtroom::update_character(const theory::CharacterId &p_cid)
{
  bool newchar = m_character != p_cid;

  m_character = p_cid;

  set_side(ao_app->get_char_side(m_character.toString()));

  set_text_color_dropdown();

  // If our cid changed or we're being told to reset
  if (newchar)
  {
    ui_emotes->setCurrentPage(0);
    current_emote = 0;
  }

  if (m_character == theory::NoCharacterId)
  {
    ui_emotes->hide();
  }
  else
  {
    ui_emotes->show();
  }

  refresh_emotes();
  set_emote_dropdown();

  set_sfx_dropdown();
  set_effects_dropdown();

  if (newchar) // Avoid infinite loop of death and suffering
  {
    set_iniswap_dropdown();
  }

  ui_custom_objection->hide();
  {
    custom_obj_menu->clear();
    custom_objections_list.clear();
    if (file_exists(ao_app->get_image_suffix(ao_app->get_character_path(m_character.toString(), "custom"))))
    {
      ui_custom_objection->show();
      QString custom_name = ao_app->read_char_ini(m_character.toString(), "custom_name", "Shouts");
      QAction *action;
      if (custom_name != "")
      {
        action = custom_obj_menu->addAction(custom_name);
      }
      else
      {
        action = custom_obj_menu->addAction("Default");
      }

      custom_obj_menu->setDefaultAction(action);
      objection_custom = "";
    }

    QString custom_objection_dir = ao_app->get_real_path(ao_app->get_character_path(m_character.toString(), "custom_objections"));
    if (dir_exists(custom_objection_dir))
    {
      ui_custom_objection->show();
      QDir directory(custom_objection_dir);
      QStringList custom_obj = directory.entryList(QStringList() << "*.png"
                                                                 << "*.gif"
                                                                 << "*.apng"
                                                                 << "*.webp",
                                                   QDir::Files);
      for (const QString &filename : custom_obj)
      {
        CustomObjection custom_objection;
        custom_objection.filename = filename;
        QString custom_name = ao_app->read_char_ini(m_character.toString(), filename.left(filename.lastIndexOf(".")) + "_name", "Shouts");
        QAction *action;
        if (custom_name != "")
        {
          custom_objection.name = custom_name;
          action = custom_obj_menu->addAction(custom_name);
        }
        else
        {
          custom_objection.name = filename.left(filename.lastIndexOf("."));
          action = custom_obj_menu->addAction(custom_objection.name);
        }

        if (custom_obj_menu->defaultAction() == nullptr)
        {
          custom_obj_menu->setDefaultAction(action);
          objection_custom = custom_objection.filename;
        }

        custom_objections_list.append(custom_objection);
      }
    }
  }

  if (m_character != theory::NoCharacterId)
  {
    ui_ic_chat_name->setPlaceholderText(m_character.toString());
  }
  else
  {
    ui_ic_chat_name->setPlaceholderText("Spectator");
  }

  ui_char_select_background->hide();
  ui_ic_chat_message->setEnabled(m_character != theory::NoCharacterId);
  focus_ic_input();
  update_audio_volume();
}

void spritechat::Courtroom::enter_courtroom()
{
  refresh_evidence_inventory();

  ui_flip->show();
  ui_additive->show();

  list_music();
  list_areas();

  switch (objection_state) // no need to reset these as it was done in set_widgets()
  {
  case 1:
    ui_hold_it->setImage("holdit_selected");
    break;
  case 2:
    ui_objection->setImage("objection_selected");
    break;
  case 3:
    ui_take_that->setImage("takethat_selected");
    break;
  case 4:
    ui_custom_objection->setImage("custom_selected");
    break;
  default:
    break;
  }

  // Unmute everything
  music_player->setMuted(false);
  ambient_player->setMuted(false);
  objection_player->setMuted(false);
  sfx_player->setMuted(false);
  blip_player->setMuted(false);

  // Update the audio sliders
  update_audio_volume();

  ui_vp_testimony->stopPlayback();
}

// Todo: multithread this due to some servers having large as hell music list
void spritechat::Courtroom::list_music()
{
  // remember collapsed categories
  QStringList collapsed_categories;
  for (int i = 0; i < ui_music_list->topLevelItemCount(); ++i)
  {
    const auto pCategory = ui_music_list->topLevelItem(i);
    if (!pCategory->isExpanded())
    {
      collapsed_categories.append(pCategory->text(0));
    }
  }

  ui_music_list->clear();

  QString f_file = "courtroom_design.ini";

  QBrush found_brush(ao_app->get_color("found_song_color", f_file));
  QBrush missing_brush(ao_app->get_color("missing_song_color", f_file));
  QBrush remote_brush = found_brush;
  if (!ao_app->get_design_element("remote_song_color", f_file).isEmpty())
  {
    remote_brush = QBrush(ao_app->get_color("remote_song_color", f_file));
  }

  // Handle favorites first so they're at the top of the list
  QSettings favorite_songs_ini(get_base_path() + "favorite_songs.ini", QSettings::IniFormat);
  const QStringList &favorite_songs = favorite_songs_ini.value(ao_app->server_name).toStringList();
  if (!favorite_songs.isEmpty())
  {
    QTreeWidgetItem *favCategory;
    favCategory = new QTreeWidgetItem(ui_music_list);
    favCategory->setText(0, tr("== FAVORITES =="));
    favCategory->setText(2, "1");
    favCategory->setBackground(0, missing_brush);
    for (const QString &song : favorite_songs)
    {
      QTreeWidgetItem *favSong = new QTreeWidgetItem(favCategory);
      QString f_song_listname = find_track(song).value_or(theory::MusicTrack{.fileName = song}).displayName();

      favSong->setText(0, f_song_listname);
      favSong->setText(1, song);
      favSong->setText(2, "1");

      QString song_path = ao_app->get_real_path(ao_app->get_music_path(song));

      if (song.startsWith("http"))
      {
        favSong->setBackground(0, remote_brush);
      }
      else if (file_exists(song_path))
      {
        favSong->setBackground(0, found_brush);
      }
      else
      {
        favSong->setBackground(0, missing_brush);
      }
    }
  }

  for (const theory::MusicPlaylist &i_playlist : std::as_const(music_list))
  {
    QTreeWidgetItem *category = nullptr;
    if (!i_playlist.name.isEmpty())
    {
      category = new QTreeWidgetItem(ui_music_list);
      category->setText(0, i_playlist.name);
      category->setText(2, "0");
    }

    for (const theory::MusicTrack &i_track : i_playlist.tracks)
    {
      QTreeWidgetItem *treeItem;
      if (category != nullptr)
      {
        treeItem = new QTreeWidgetItem(category);
      }
      else
      {
        treeItem = new QTreeWidgetItem(ui_music_list);
      }

      treeItem->setText(0, i_track.displayName());
      treeItem->setText(1, i_track.fileName);
      treeItem->setText(2, "0");

      QString song_path = ao_app->get_real_path(ao_app->get_music_path(i_track.fileName));

      if (i_track.fileName.startsWith("http"))
      {
        treeItem->setBackground(0, remote_brush);
      }
      else if (file_exists(song_path))
      {
        treeItem->setBackground(0, found_brush);
      }
      else
      {
        treeItem->setBackground(0, missing_brush);
      }
    }
  }

  ui_music_list->expandAll();

  // restore expanded state from before the list was reset
  // disable animations while we do this
  bool was_animated = ui_music_list->isAnimated();
  ui_music_list->setAnimated(false);
  for (int i = 0; i < ui_music_list->topLevelItemCount(); ++i)
  {
    const auto pCategory = ui_music_list->topLevelItem(i);
    if (collapsed_categories.contains(pCategory->text(0)))
    {
      pCategory->setExpanded(false);
    }
  }

  // restore animated state
  ui_music_list->setAnimated(was_animated);

  if (ui_music_search->text() != "")
  {
    on_music_search_edited(ui_music_search->text());
  }
}

// Todo: multithread this due to some servers having large as hell area list
void spritechat::Courtroom::list_areas()
{
  for (int i = ui_area_list->topLevelItemCount() - 1; i >= 0; --i)
  {
    if (!area_registry.area(ui_area_list->topLevelItem(i)->data(0, Qt::UserRole).toInt()))
    {
      delete ui_area_list->takeTopLevelItem(i);
    }
  }

  for (const AreaInfo &area : area_registry.areas())
  {
    refresh_area(area.id);
  }

  if (ui_music_search->text() != "")
  {
    on_music_search_edited(ui_music_search->text());
  }
}

void spritechat::Courtroom::status_scroll()
{
  const QFontMetrics fm(ui_area_list->font());
  QList<theory::AreaId> changed;
  for (auto it = m_status_scroll.begin(); it != m_status_scroll.end(); ++it)
  {
    StatusScrollState &scroll = it.value();
    if (scroll.text.size() <= StatusScrollWidth)
    {
      continue;
    }

    const double textWidth = fm.horizontalAdvance(scroll.text);
    const int cycleWidth = statusScrollCycleWidth(fm, scroll.text);
    scroll.offset = std::fmod(scroll.offset + textWidth * StatusScrollStep, cycleWidth);
    changed.append(it.key());
  }

  for (int i = 0; i < ui_area_list->topLevelItemCount(); ++i)
  {
    QTreeWidgetItem *item = ui_area_list->topLevelItem(i);
    const theory::AreaId id = item->data(0, Qt::UserRole).toInt();
    if (changed.contains(id))
    {
      item->setData(1, ScrollOffsetRole, m_status_scroll.value(id).offset);
    }
  }
}

void spritechat::Courtroom::refresh_area(theory::AreaId n_area)
{
  const auto maybe_area = area_registry.area(n_area);
  if (!maybe_area)
  {
    return;
  }

  const AreaInfo area = maybe_area.value();

  QString i_area;
  i_area.append(area.displayName());

  i_area.append("\n  ");
  if (area.status == theory::AreaStatus::LookingForPlayers && !area.extraStatus.isEmpty())
  {
    i_area.append("LFP");
  }
  else
  {
    i_area.append(theory::encodeString(area.status).toUpper());
  }
  if (!area.extraStatus.isEmpty())
  {
    StatusScrollState &scroll = m_status_scroll[n_area];
    if (scroll.text != area.extraStatus)
    {
      scroll = StatusScrollState{area.extraStatus, 0};
    }

    i_area.append(" - ");
    i_area.append(area.extraStatus.left(StatusScrollWidth));
  }
  else
  {
    m_status_scroll.remove(n_area);
  }

  if (!area.owners.isEmpty())
  {
    QStringList owner_labels;
    for (theory::PlayerId owner_id : area.owners)
    {
      const auto owner = player_registry.player(owner_id);
      owner_labels.append("[" + QString::number(owner_id) + "] " + (owner ? owner->character.toString() : QString()));
    }

    i_area.append(" | CM: ");
    i_area.append(owner_labels.join(", "));
  }

  i_area.append("\n  ");
  i_area.append(QString::number(player_registry.playersIf([n_area](const PlayerInfo &player) { return player.areaId == n_area; }).size()));
  i_area.append(" users | ");
  i_area.append(theory::encodeString(area.lock).toUpper());

  QTreeWidgetItem *treeItem = nullptr;
  for (int i = 0; i < ui_area_list->topLevelItemCount(); ++i)
  {
    QTreeWidgetItem *item = ui_area_list->topLevelItem(i);
    if (item->data(0, Qt::UserRole).toInt() == n_area)
    {
      treeItem = item;
      break;
    }
  }

  if (treeItem == nullptr)
  {
    treeItem = new QTreeWidgetItem(ui_area_list);
    treeItem->setData(0, Qt::UserRole, n_area);
  }

  treeItem->setText(0, area.displayName());
  treeItem->setText(1, i_area);
  treeItem->setData(1, ExtraStatusRole, area.extraStatus);
  treeItem->setData(1, ScrollOffsetRole, m_status_scroll.value(n_area).offset);

  // Coloring logic here.
  if (area.lock == theory::AreaLockStatus::Locked)
  {
    treeItem->setBackground(1, locked_brush);
  }
  else
  {
    switch (area.status)
    {
    default:
      treeItem->setBackground(1, free_brush);
      break;
    case theory::AreaStatus::LookingForPlayers:
      treeItem->setBackground(1, lfp_brush);
      break;
    case theory::AreaStatus::Casing:
      treeItem->setBackground(1, casing_brush);
      break;
    case theory::AreaStatus::Recess:
      treeItem->setBackground(1, recess_brush);
      break;
    case theory::AreaStatus::Roleplay:
      treeItem->setBackground(1, rp_brush);
      break;
    case theory::AreaStatus::Gaming:
      treeItem->setBackground(1, gaming_brush);
      break;
    case theory::AreaStatus::Building:
      treeItem->setBackground(1, building_brush);
      break;
    case theory::AreaStatus::Starting:
      treeItem->setBackground(1, starting_brush);
      break;
    }
  }
}

void spritechat::Courtroom::debug_message_handler(QtMsgType type, const QString &msg)
{
#ifdef QT_DEBUG
  return;
#endif
  const QMap<QtMsgType, QString> colors = {{QtDebugMsg, "debug"}, {QtInfoMsg, "info"}, {QtWarningMsg, "warn"}, {QtCriticalMsg, "critical"}, {QtFatalMsg, "fatal"}};
  const QString color_id = QString("debug_log_%1_color").arg(colors.value(type, "info"));
  ui_debug_log->addMessage(colors.value(type, "info"), msg, QString(), ao_app->get_color(color_id, "courtroom_fonts.ini").name());
}

void spritechat::Courtroom::append_server_chatmessage(const QString &p_name, const QString &p_message, const QString &p_color)
{
  QString color = "#000000";

  if (p_color == "0")
  {
    color = ao_app->get_color("ms_chatlog_sender_color", "courtroom_fonts.ini").name();
  }

  if (p_color == "1")
  {
    color = ao_app->get_color("server_chatlog_sender_color", "courtroom_fonts.ini").name();
  }

  QString timestamp;
  if (log_timestamp)
  {
    timestamp = QDateTime::currentDateTimeUtc().toString(log_timestamp_format);
  }

  ui_server_chatlog->addMessage(p_name, p_message, color, QString(), timestamp);

  if (Options::getInstance().logToTextFileEnabled() && !ao_app->log_filename.isEmpty())
  {
    QString full = "[OOC][" + QDateTime::currentDateTimeUtc().toString() + "] " + p_name + ": " + p_message;
    ao_app->append_to_file(full, ao_app->log_filename, true);
  }
}

void spritechat::Courtroom::on_authentication_state_received(int p_state)
{
  if (p_state >= 1)
  {
    ui_guard->show();
    ui_player_list_area->show();
    ui_player_list->setAuthenticated(true);
    append_server_chatmessage(tr("CLIENT"), tr("You were granted the Disable Modcalls button."), "1");
  }
  else if (p_state == 0)
  {
    append_server_chatmessage(tr("CLIENT"), tr("Login unsuccessful."), "1");
  }
  else if (p_state < 0)
  {
    ui_guard->hide();
    ui_player_list_area->hide();
    ui_player_list_area->setCurrentIndex(ui_player_list_area->findData(theory::NoAreaId));
    ui_player_list->setAuthenticated(false);
    append_server_chatmessage(tr("CLIENT"), tr("You were logged out."), "1");
  }
}

void spritechat::Courtroom::set_judge_buttons()
{
  show_judge_controls(ao_app->get_pos_is_judge(current_or_default_side()));
}

void spritechat::Courtroom::on_chat_return_pressed()
{
  if (ui_ic_chat_message_box->isOverflowing() || ui_ic_chat_name_box->isOverflowing())
  {
    return;
  }

  ui_ic_chat_message->blockSignals(true);
  QTimer::singleShot(Options::getInstance().chatRateLimitMs(), this, [this] { ui_ic_chat_message->blockSignals(false); });

  theory::IcMessagePacket packet;

  // have to fetch this early for a workaround. i hate this system, but i am stuck with it for now
  int f_emote_mod = ao_app->get_emote_mod(m_character.toString(), current_emote);

  int f_desk_mod = ao_app->get_desk_mod(m_character.toString(), current_emote);
  if (f_desk_mod == -1 && (f_emote_mod == 5 || f_emote_mod == 6)) // workaround for inis that broke after deprecating "chat"
  {
    f_desk_mod = DESK_HIDE;
  }
  else if (f_desk_mod == -1)
  {
    f_desk_mod = DESK_SHOW;
  }

  packet.deskMod = static_cast<theory::DeskMod>(f_desk_mod);

  QString f_pre = ao_app->get_pre_emote(m_character.toString(), current_emote);
  QString f_sfx;
  int f_sfx_delay = get_char_sfx_delay();

  // EMOTE MOD OVERRIDES:
  // Emote_mod 2 is only used by objection check later, having it in the char.ini does nothing
  if (f_emote_mod == 2)
  {
    f_emote_mod = PREANIM;
  }

  // No clue what emote_mod 3 is even supposed to be.
  if (f_emote_mod == 3)
  {
    f_emote_mod = IDLE;
  }

  // Emote_mod 4 seems to be a legacy bugfix that just refers it to emote_mod 5 which is zoom emote
  if (f_emote_mod == 4)
  {
    f_emote_mod = ZOOM;
  }

  // If we have "pre" on, and immediate is not checked
  if (ui_pre->isChecked() && !ui_immediate->isChecked())
  {
    // Turn idle into preanim
    if (f_emote_mod == IDLE)
    {
      f_emote_mod = PREANIM;
    }
    // Turn zoom into preanim zoom
    else if (f_emote_mod == ZOOM)
    {
      f_emote_mod = PREANIM_ZOOM;
    }

    // Play the sfx
    f_sfx = get_char_sfx();
  }
  // If we have "pre" off, or immediate is checked
  else
  {
    // Turn preanim into idle
    if (f_emote_mod == PREANIM)
    {
      f_emote_mod = IDLE;
    }
    // Turn preanim zoom into zoom
    else if (f_emote_mod == PREANIM_ZOOM)
    {
      f_emote_mod = ZOOM;
    }

    // Play the sfx if pre is checked
    if (ui_pre->isChecked())
    {
      f_sfx = get_char_sfx();
    }
  }

  // Custom sfx override via sound list dropdown.
  if (!custom_sfx.isEmpty() || ui_sfx_dropdown->currentIndex() != 0)
  {
    f_sfx = get_char_sfx();
    // We have a custom sfx but we're on idle emotes.
    // Turn them into pre so the sound plays if client setting sfx_on_idle is enabled.
    if (Options::getInstance().playSelectedSFXOnIdle() && (f_emote_mod == IDLE || f_emote_mod == ZOOM))
    {
      // We turn idle into preanim, but make it not send a pre animation
      f_pre = "";
      // Set sfx delay to 0 so the sfx plays immediately
      f_sfx_delay = 0;
      // Set the emote mod to preanim so the sound plays
      f_emote_mod = f_emote_mod == IDLE ? PREANIM : PREANIM_ZOOM;
    }
  }

  if (!f_pre.isEmpty())
  {
    packet.preAnimation = f_pre;
  }

  packet.character = m_character;
  packet.emote = ao_app->get_emote(m_character.toString(), current_emote);
  packet.message = ui_ic_chat_message->toPlainText();
  packet.side = current_or_default_side();

  if (f_sfx == "1")
  {
    f_sfx.clear();
  }

  if (!f_sfx.isEmpty())
  {
    packet.sound = theory::IcMessagePacket::Sound{.name = f_sfx, .delayMs = f_sfx_delay, .loop = ao_app->get_sfx_looping(m_character.toString(), current_emote) == "1"};
  }

  switch (f_emote_mod)
  {
  default:
  case IDLE:
    packet.emoteMode = theory::EmoteMode::Idle;
    break;

  case PREANIM:
    packet.emoteMode = theory::EmoteMode::PreAnimation;
    break;

  case ZOOM:
    packet.emoteMode = theory::EmoteMode::Zoom;
    break;

  case PREANIM_ZOOM:
    packet.emoteMode = theory::EmoteMode::PreAnimationZoom;
    break;
  }

  if (objection_state >= static_cast<int>(theory::ShoutType::None) && objection_state <= static_cast<int>(theory::ShoutType::Custom))
  {
    packet.shout.type = static_cast<theory::ShoutType>(objection_state);
  }

  if (packet.shout.type == theory::ShoutType::Custom)
  {
    packet.shout.custom = objection_custom;
  }

  // We're doing an Objection (custom objections not yet supported)
  if (objection_state == 2 && Options::getInstance().objectionStopMusic())
  {
    music_stop(true);
  }

  if (const auto presented = ui_evidence_current->presentedEvidence())
  {
    packet.evidenceId = presented.value();
  }

  packet.flip = ui_flip->isChecked();
  packet.realization = realization_state != 0;

  if (_currentColor.isValid())
  {
    packet.textColor = _currentColor.index;
  }

  // If there is a showname entered, use that -- else, just send the
  // character's own.
  QString f_showname;
  if (!ui_ic_chat_name->text().isEmpty())
  {
    f_showname = ui_ic_chat_name->text();
  }
  else
  {
    f_showname = ao_app->get_showname(m_character.toString(), current_emote);
  }

  if (!f_showname.isEmpty())
  {
    packet.characterName = f_showname;
  }

  // Similarly, we send over whom we're paired with, if anyone.
  if (other_player_id != theory::NoPlayerId)
  {
    packet.pair = theory::IcMessagePacket::Pair{.playerId = other_player_id, .order = pair_order == 0 ? theory::PairOrder::InFront : theory::PairOrder::Behind};
  }

  packet.offsetX = char_offset;
  packet.offsetY = char_vert_offset;

  // Finally, we send over if we want our pres to not interrupt.
  packet.immediate = ui_immediate->isChecked() && ui_pre->isChecked();

  packet.screenshake = screenshake_state != 0;

  if (Options::getInstance().networkedFrameSfxEnabled())
  {
    QString pre_emote = ao_app->get_pre_emote(m_character.toString(), current_emote);
    QString emote = ao_app->get_emote(m_character.toString(), current_emote);
    QStringList emotes_to_check = {pre_emote, "(b)" + emote, "(a)" + emote};
    for (const QString &f_emote : std::as_const(emotes_to_check))
    {
      packet.cues += ao_app->get_emote_cues(m_character.toString(), f_emote);
    }
  }

  packet.additive = ui_additive->isChecked();

  if (!effect.isEmpty())
  {
    QString p_effect_folder = ao_app->read_char_ini(m_character.toString(), "effects", "Options");
    QString fx_sound = ao_app->get_effect_property(effect, m_character.toString(), p_effect_folder, "sound");

    // Don't overlap the two sfx
    if (!ui_pre->isChecked() && (!custom_sfx.isEmpty() || ui_sfx_dropdown->currentIndex() == 1))
    {
      fx_sound = "0";
    }

    packet.effect = theory::IcMessagePacket::Effect{.name = effect, .folder = p_effect_folder, .sound = fx_sound};
  }

  packet.blips = ao_app->get_blipname(m_character.toString(), current_emote);
  packet.slide = ui_slide_enable->isChecked();

  transport.shipPacket(packet);
}

void spritechat::Courtroom::reset_ui()
{
  ui_ic_chat_message->record();
  ui_ic_chat_message->clear();
  if (ui_additive->isChecked())
  {
    ui_ic_chat_message->insertPlainText(" ");
  }

  objection_state = 0;
  realization_state = 0;
  screenshake_state = 0;
  ui_hold_it->setImage("holdit");
  ui_objection->setImage("objection");
  ui_take_that->setImage("takethat");
  ui_custom_objection->setImage("custom");
  ui_realization->setImage("realization");
  ui_screenshake->setImage("screenshake");
  ui_evidence_current->stopPresenting();

  // If sticky sounds is disabled and we either have SFX on Idle enabled, or our Preanim checkbox is checked
  if (!Options::getInstance().clearSoundsDropdownOnPlayEnabled() && (Options::getInstance().playSelectedSFXOnIdle() || ui_pre->isChecked()))
  {
    // Reset the SFX Dropdown to "Default"
    ui_sfx_dropdown->setCurrentIndex(0);
    ui_sfx_remove->hide();
    custom_sfx = "";
  }

  // Why was this in the IC enter key handler before...? Whatever. Hopefully putting it here instead doesn't break anything.
  if (!Options::getInstance().clearEffectsDropdownOnPlayEnabled() && !ao_app->get_effect_property(effect, m_character.toString(), ao_app->read_char_ini(m_character.toString(), "effects", "Options"), "sticky").startsWith("true"))
  {
    ui_effects_dropdown->blockSignals(true);
    ui_effects_dropdown->setCurrentIndex(0);
    ui_effects_dropdown->blockSignals(false);
    effect = "";
  }

  // If sticky preanims is disabled
  if (!Options::getInstance().clearPreOnPlayEnabled())
  {
    // Turn off our Preanim checkbox
    ui_pre->setChecked(false);
  }

  // Slides can't be sticky for nausea reasons.
  ui_slide_enable->setChecked(false);
}

void spritechat::Courtroom::unpack_chatmessage(theory::IcMessagePacket packet)
{
  if (muted_players.contains(packet.playerId))
  {
    return;
  }

  // User-created blankpost
  if (packet.message.trimmed().isEmpty())
  {
    // Turn it into true blankpost
    packet.message = "";
  }

  // If we determine we sent this message
  if (packet.playerId == ao_app->m_player_id)
  {
    // Reset input UI elements, clear input box, etc.
    reset_ui();
  }

  m_previous_chatmessage = m_chatmessage;
  if (packet.textColor < 0 || packet.textColor >= chat_colors.length())
  {
    packet.textColor = int(theory::ChatColor::White);
  }

  m_chatmessage = packet;

  log_chatmessage();

  // Process the callwords for this message
  handle_callwords();

  // Reset the interface to make room for objection handling
  ui_vp_chat_arrow->hide();
  text_state = 0;
  anim_state = 0;
  ui_vp_objection->stopPlayback();
  m_screenslide_timer->stop();
  chat_tick_timer->stop();
  ui_vp_evidence_display->reset();
  // This chat msg is not objection so we're not waiting on the objection animation to finish to display the character.
  if (!handle_objection())
  {
    handle_ic_message();
  }
}

void spritechat::Courtroom::log_chatmessage()
{
  QString f_displayname = current_showname();
  QString f_char = m_chatmessage.character.toString();
  bool selfname = m_chatmessage.playerId == ao_app->m_player_id;

  // Detect if we're trying to log a blankpost
  bool blankpost = (m_chatmessage.message.isEmpty() &&                                          // our current message is a blankpost,
                    !ic_chatlog_history.isEmpty() &&                                            // the chat log isn't empty,
                    last_ic_message == f_displayname + ":" &&                                   // the chat log's last message is a blank post, and
                    last_ic_message.mid(0, last_ic_message.lastIndexOf(":")) == f_displayname); // the blankpost's showname is the same as ours

  if (log_ic_actions)
  {
    if (m_chatmessage.shout.type != theory::ShoutType::None)
    {
      blankpost = false;
      QString shout_text;
      switch (m_chatmessage.shout.type)
      {
      default:
        break;
      case theory::ShoutType::HoldIt:
        shout_text = tr("HOLD IT!");
        break;
      case theory::ShoutType::Objection:
        shout_text = tr("OBJECTION!");
        break;
      case theory::ShoutType::TakeThat:
        shout_text = tr("TAKE THAT!");
        break;
      case theory::ShoutType::Custom:
        if (!m_chatmessage.shout.custom.isEmpty())
        {
          shout_text = m_chatmessage.shout.custom.left(m_chatmessage.shout.custom.lastIndexOf("."));
        }
        else
        {
          shout_text = "custom";
        }

        break;
      }

      log_ic_text(f_char, f_displayname, shout_text, tr("shouts"), 0, selfname);
      append_ic_text(shout_text, f_displayname, f_char, tr("shouts"), 0, selfname);
    }

    if (const auto item = evidence_registry.evidence(m_chatmessage.evidenceId))
    {
      blankpost = false;
      log_ic_text(f_char, f_displayname, item->evidence.name, tr("has presented evidence"), 0, selfname);
      append_ic_text(item->evidence.name, f_displayname, f_char, tr("has presented evidence"), 0, selfname);
    }
  }

  log_ic_text(f_char, f_displayname, m_chatmessage.message, "", m_chatmessage.textColor, selfname);

  // Do not display anything on a repeated blankpost
  if (blankpost)
  {
    return;
  }

  append_ic_text(m_chatmessage.message, f_displayname, f_char, "", m_chatmessage.textColor, selfname);
}

QString spritechat::Courtroom::current_showname()
{
  if (Options::getInstance().customShownameEnabled() && m_chatmessage.characterName && !m_chatmessage.characterName->trimmed().isEmpty())
  {
    return m_chatmessage.characterName.value();
  }

  if (m_chatmessage.character != theory::NoCharacterId)
  {
    return ao_app->get_showname(m_chatmessage.character.toString());
  }

  return m_chatmessage.characterName.value_or(QString());
}

bool spritechat::Courtroom::handle_objection()
{
  // if an objection is used
  if (m_chatmessage.shout.type != theory::ShoutType::None)
  {
    ui_vp_chatbox->setVisible(chatbox_always_show);
    ui_vp_message->setVisible(chatbox_always_show);
    ui_vp_chat_arrow->setVisible(chatbox_always_show);
    ui_vp_showname->setVisible(chatbox_always_show);
    ui_vp_objection->setMaximumDurationPerFrame(SHOUT_MAX_TIME_MS);
    QString filename;
    switch (m_chatmessage.shout.type)
    {
    default:
      break;

    case theory::ShoutType::HoldIt:
      filename = "holdit_bubble";
      objection_player->findAndPlayCharacterShout("holdit", m_chatmessage.character.toString(), ao_app->get_chat(m_chatmessage.character.toString()));
      break;

    case theory::ShoutType::Objection:
      filename = "objection_bubble";
      objection_player->findAndPlayCharacterShout("objection", m_chatmessage.character.toString(), ao_app->get_chat(m_chatmessage.character.toString()));
      break;

    case theory::ShoutType::TakeThat:
      filename = "takethat_bubble";
      objection_player->findAndPlayCharacterShout("takethat", m_chatmessage.character.toString(), ao_app->get_chat(m_chatmessage.character.toString()));
      break;

    case theory::ShoutType::Custom:
      if (!m_chatmessage.shout.custom.isEmpty())
      {
        filename = "custom_objections/" + m_chatmessage.shout.custom.left(m_chatmessage.shout.custom.lastIndexOf("."));
        objection_player->findAndPlayCharacterShout(filename, m_chatmessage.character.toString(), ao_app->get_chat(m_chatmessage.character.toString()));
      }
      else
      {
        filename = "custom";
        objection_player->findAndPlayCharacterShout("custom", m_chatmessage.character.toString(), ao_app->get_chat(m_chatmessage.character.toString()));
      }

      break;
    }

    ui_vp_objection->loadAndPlayAnimation(filename, m_chatmessage.character.toString(), ao_app->get_chat(m_chatmessage.character.toString()));
    sfx_player->stopAll(); // Objection played! Cut all sfx.
    ui_vp_player_char->setPlayOnce(true);
    return true;
  }

  if (!m_chatmessage.emote.isEmpty())
  {
    display_character();
  }

  return false;
}

void spritechat::Courtroom::display_character()
{
  // Stop all previously playing animations, effects etc.
  ui_vp_speedlines->hide();
  ui_vp_player_char->stopPlayback();
  ui_vp_effect->stopPlayback();
  ui_vp_effect->hide();
  // Clear all looping sfx to prevent obnoxiousness
  sfx_player->stopAllLoopingStream();
  // Hide the message and chatbox and handle the emotes
  ui_vp_message->hide();
  ui_vp_chatbox->setVisible(chatbox_always_show);
  // Show it if chatbox always shows
  if (Options::getInstance().characterStickerEnabled() && chatbox_always_show)
  {
    ui_vp_sticker->loadAndPlayAnimation(m_chatmessage.character.toString());
  }
  // Hide the face sticker
  else
  {
    ui_vp_sticker->stopPlayback();
  }

  if (!m_chatmessage.cues.isEmpty() && Options::getInstance().networkedFrameSfxEnabled())
  {
    ui_vp_player_char->setFrameEffects(m_chatmessage.cues);
  }
  else
  {
    ui_vp_player_char->setFrameEffects({});
  }

  // Determine if we should flip the character or not
  ui_vp_player_char->setFlipped(m_chatmessage.flip);
}

void spritechat::Courtroom::display_pair_character()
{
  // If pair information exists
  if (m_chatmessage.pair && m_chatmessage.pair->character != theory::NoCharacterId)
  {
    const theory::IcMessagePacket::Pair &pair = m_chatmessage.pair.value();
    // Show the pair character
    ui_vp_sideplayer_char->show();
    // Move pair character according to the offsets
    ui_vp_sideplayer_char->move(ui_viewport->width() * pair.offsetX / 100, ui_viewport->height() * pair.offsetY / 100);
    // Change the order of appearance based on the pair order variable
    switch (pair.order)
    {
    default:
    case theory::PairOrder::InFront: // Our character is in front
      ui_vp_sideplayer_char->stackUnder(ui_vp_player_char);
      break;
    case theory::PairOrder::Behind: // Our character is behind
      ui_vp_player_char->stackUnder(ui_vp_sideplayer_char);
      break;
    }

    // Play the other pair character's idle animation
    ui_vp_sideplayer_char->loadCharacterEmote(pair.character.toString(), pair.emote, CharacterAnimationLayer::IdleEmote);
    ui_vp_sideplayer_char->show();
    ui_vp_sideplayer_char->setPlayOnce(false);

    // Flip the pair character
    ui_vp_sideplayer_char->setFlipped(pair.flip);

    ui_vp_sideplayer_char->startPlayback();
  }
}

void spritechat::Courtroom::handle_emote_mod(theory::EmoteMode emote_mode, bool p_immediate)
{
  // Handle the emote mod
  switch (emote_mode)
  {
  case theory::EmoteMode::PreAnimation:
  case theory::EmoteMode::PreAnimationZoom:
    // play preanim that makes the chatbox wait for it to finish.
    play_preanim(false);
    break;
  default:
  case theory::EmoteMode::Idle:
  case theory::EmoteMode::Zoom:
    // If immediate is not ticked on...
    if (!p_immediate)
    {
      // Skip preanim.
      handle_ic_speaking();
    }
    else
    {
      // Idle, Zoom both play preanim alongside the chatbox, not waiting for the animation to finish.
      // This behavior is a bit jank (why is emote mod affected by immediate?) but eh it functions
      play_preanim(true);
    }

    break;
  }
}

void spritechat::Courtroom::objection_done()
{
  handle_ic_message();
}

void spritechat::Courtroom::handle_ic_message()
{
  // Update the chatbox information
  initialize_chatbox();
  if (m_chatmessage.emote != "")
  {
    do_transition(m_chatmessage.deskMod, last_side, m_chatmessage.side);
  }
  else
  {
    play_sfx();
    start_chat_ticking();
  }
}

void spritechat::Courtroom::do_screenshake()
{
  if (!Options::getInstance().shakeEnabled())
  {
    return;
  }

  // This way, the animation is reset in such a way that last played screenshake
  // would return to its "final frame" properly. This properly resets all UI
  // elements without having to bother keeping track of "origin" positions.
  // Works great with the chat text being detached from the chat box!
  m_screenshake_anim_group->setCurrentTime(m_screenshake_anim_group->duration());
  m_screenshake_anim_group->clear();

  const QList<QWidget *> &affected_list = {ui_vp_background, ui_vp_player_char, ui_vp_sideplayer_char, ui_vp_chatbox};

  // I would prefer if this was its own "shake" function to be honest.
  for (QWidget *ui_element : affected_list)
  {
    QPropertyAnimation *screenshake_animation = new QPropertyAnimation(ui_element, "pos", this);
    QPoint pos_default = QPoint(ui_element->x(), ui_element->y());

    int duration_ms = 300; // How long does the screenshake last
    int frequency_ms = 20; // How often in ms is there a "jolt" frame
    // Maximum deviation from the origin position. This is 7 pixels for a 256x192 viewport,
    // so we scale that value in accordance with the current viewport height so the shake
    // is roughly the same intensity regardless of viewport size. Done as a float operation for maximum accuracy.
    int max_deviation = 7 * (float(ui_viewport->height()) / 192);
    int maxframes = 15; // duration_ms / frequency_ms
    screenshake_animation->setDuration(duration_ms);
    for (int frame = 0; frame < maxframes; frame++)
    {
      double fraction = double(frame * frequency_ms) / duration_ms;
      int rand_x = QRandomGenerator::system()->bounded(-max_deviation, max_deviation);
      int rand_y = QRandomGenerator::system()->bounded(-max_deviation, max_deviation);
      screenshake_animation->setKeyValueAt(fraction, QPoint(pos_default.x() + rand_x, pos_default.y() + rand_y));
    }

    screenshake_animation->setEndValue(pos_default);
    screenshake_animation->setEasingCurve(QEasingCurve::Linear);
    m_screenshake_anim_group->addAnimation(screenshake_animation);
  }

  m_screenshake_anim_group->start();
}

void spritechat::Courtroom::do_transition(theory::DeskMod p_desk_mod, const QString &oldPosId, const QString &newPosId)
{
  display_character();

  const QStringList legacy_pos = {"def", "wit", "pro"};
  QString t_old_pos = oldPosId;
  QString t_new_pos = newPosId;
  if (file_exists(ao_app->get_image_suffix(ao_app->get_background_path("court"))))
  {
    if (legacy_pos.contains(oldPosId))
    {
      t_old_pos = "court:" + oldPosId;
    }

    if (legacy_pos.contains(newPosId))
    {
      t_new_pos = "court:" + newPosId;
    }
  }

  BackgroundPosition old_pos = ao_app->get_pos_path(t_old_pos);
  BackgroundPosition new_pos = ao_app->get_pos_path(t_new_pos);

  int duration = ao_app->get_pos_transition_duration(t_old_pos, t_new_pos);

  // conditions to stop slide
  if (oldPosId == newPosId || old_pos.background != new_pos.background || !old_pos.origin || !new_pos.origin || !Options::getInstance().slidesEnabled() || !m_chatmessage.slide || duration == -1 || m_chatmessage.emoteMode == theory::EmoteMode::Zoom || m_chatmessage.emoteMode == theory::EmoteMode::PreAnimationZoom)
  {
#ifdef DEBUG_TRANSITION
    zDebug(log::viewport) << "skipping transition - not applicable";
#endif
    post_transition_cleanup();
    return;
  }
#ifdef DEBUG_TRANSITION
  // for debugging animation
  ui_vp_sideplayer_char->setStyleSheet("background-color:rgba(0, 0, 255, 128);");
  ui_vp_dummy_char->setStyleSheet("background-color:rgba(255, 0, 0, 128);");
  ui_vp_sidedummy_char->setStyleSheet("background-color:rgba(0, 255, 0, 128);");

  zDebug(log::viewport) << "STARTING TRANSITION";
#endif

  set_scene(p_desk_mod != theory::DeskMod::Hidden, oldPosId);

  int viewport_width = ui_viewport->width();
  int viewport_height = ui_viewport->height();
  int frame_width = ui_vp_background->frameSize().width();
  int frame_height = ui_vp_background->frameSize().height();
  double scale = double(viewport_height) / double(ui_vp_background->frameSize().height());
  QSize scaled_frame_size = QSize(frame_width * scale, frame_height * scale);
  QPoint scaled_old_pos = QPoint(old_pos.origin.value() * scale - (viewport_width / 2), 0);
  QPoint scaled_new_pos = QPoint(new_pos.origin.value() * scale - (viewport_width / 2), 0);

  QList<AnimationLayer *> affected_list = {ui_vp_background, ui_vp_desk};
  for (AnimationLayer *ui_element : affected_list)
  {
    QPropertyAnimation *transition_animation = new QPropertyAnimation(ui_element, "pos", this);
    transition_animation->setDuration(duration);
    transition_animation->setEasingCurve(QEasingCurve::InOutCubic);
    transition_animation->setStartValue(QPoint(-scaled_old_pos.x(), 0));
    transition_animation->setEndValue(QPoint(-scaled_new_pos.x(), 0));
    m_screenslide_timer->addAnimation(transition_animation);
  }

  auto calculate_offset_and_setup_layer = [&, this](CharacterAnimationLayer *layer, QPoint newPos, int offsetX, int offsetY) {
    QPoint offset;
    offset.setX(viewport_width * offsetX * 0.01);
    offset.setY(viewport_height * offsetY * 0.01);

    layer->setParent(ui_vp_background);
    layer->setPlayOnce(false);
    layer->pausePlayback(true);
    layer->startPlayback();
    layer->move(newPos + offset);
    layer->show();
  };

  ui_vp_player_char->loadCharacterEmote(m_chatmessage.character.toString(), m_chatmessage.emote, CharacterAnimationLayer::IdleEmote);
  ui_vp_player_char->show();
  ui_vp_player_char->setFlipped(m_chatmessage.flip);
  calculate_offset_and_setup_layer(ui_vp_player_char, scaled_new_pos, m_chatmessage.offsetX, m_chatmessage.offsetY);

  auto is_pairing = [](const theory::IcMessagePacket &message) {
    return message.pair && message.pair->character != theory::NoCharacterId;
  };

  ui_vp_dummy_char->loadCharacterEmote(m_previous_chatmessage.character.toString(), m_previous_chatmessage.emote, CharacterAnimationLayer::IdleEmote);
  ui_vp_dummy_char->setFlipped(m_previous_chatmessage.flip);
  calculate_offset_and_setup_layer(ui_vp_dummy_char, scaled_old_pos, m_previous_chatmessage.offsetX, m_previous_chatmessage.offsetY);

  if (is_pairing(m_previous_chatmessage))
  {
    zDebug(log::viewport) << "last message WAS paired";
    const theory::IcMessagePacket::Pair &previous_pair = m_previous_chatmessage.pair.value();
    ui_vp_sidedummy_char->loadCharacterEmote(previous_pair.character.toString(), previous_pair.emote, CharacterAnimationLayer::IdleEmote);
    ui_vp_sidedummy_char->setFlipped(previous_pair.flip);
    calculate_offset_and_setup_layer(ui_vp_sidedummy_char, scaled_old_pos, previous_pair.offsetX, previous_pair.offsetY);
    if (previous_pair.order == theory::PairOrder::Behind)
    {
      ui_vp_dummy_char->stackUnder(ui_vp_sidedummy_char);
    }
    else
    {
      ui_vp_sidedummy_char->stackUnder(ui_vp_dummy_char);
    }
  }

  if (is_pairing(m_chatmessage))
  {
    const theory::IcMessagePacket::Pair &pair = m_chatmessage.pair.value();
    ui_vp_sideplayer_char->loadCharacterEmote(pair.character.toString(), pair.emote, CharacterAnimationLayer::IdleEmote);
    calculate_offset_and_setup_layer(ui_vp_sideplayer_char, scaled_new_pos, pair.offsetX, pair.offsetY);
    if (pair.order == theory::PairOrder::Behind)
    {
      ui_vp_player_char->stackUnder(ui_vp_sideplayer_char);
    }
    else
    {
      ui_vp_sideplayer_char->stackUnder(ui_vp_player_char);
    }
  }
  else
  {
    ui_vp_sideplayer_char->setVisible(false);
    ui_vp_sideplayer_char->hide();
  }

  m_screenslide_timer->start();
}

void spritechat::Courtroom::post_transition_cleanup()
{
  for (CharacterAnimationLayer *layer : std::as_const(ui_vp_char_list))
  {
    bool is_visible = layer->isVisible();
    layer->stopPlayback();
    layer->pausePlayback(false);
    layer->setParent(ui_viewport);
    layer->stackUnder(ui_vp_desk);
    layer->setVisible(is_visible);
  }

  ui_vp_dummy_char->hide();
  ui_vp_sidedummy_char->hide();

  // reset the god damn pair character
  ui_vp_sideplayer_char->hide();
  ui_vp_sideplayer_char->move(0, 0);

  set_scene(m_chatmessage.deskMod != theory::DeskMod::Hidden, m_chatmessage.side);

  // Move the character on the viewport according to the offsets
  set_self_offset(m_chatmessage.offsetX, m_chatmessage.offsetY, ui_vp_player_char);

  // If the emote mode is not zooming
  if (m_chatmessage.emoteMode != theory::EmoteMode::Zoom && m_chatmessage.emoteMode != theory::EmoteMode::PreAnimationZoom)
  {
    // Display the pair character
    display_pair_character();
  }

  // Parse the emote mode part of the chat message
  handle_emote_mod(m_chatmessage.emoteMode, m_chatmessage.immediate);
}

void spritechat::Courtroom::do_flash()
{
  if (!Options::getInstance().effectsEnabled())
  {
    return;
  }

  QString f_char = m_chatmessage.character.toString();
  QString f_custom_theme = ao_app->get_chat(f_char);
  do_effect("realization", "", f_char, f_custom_theme);
}

void spritechat::Courtroom::do_effect(const QString &fx_path, const QString &fx_sound, const QString &p_char, const QString &p_folder)
{
  if (fx_path == "")
  {
    return;
  }

  QString effect = ao_app->get_effect(fx_path, p_char, p_folder);
  if (effect.isEmpty())
  {
    ui_vp_effect->stopPlayback();
    ui_vp_effect->hide();
    return;
  }

  if (fx_sound != "")
  {
    sfx_player->findAndPlaySfx(fx_sound);
  }

  // Only check if effects are disabled after playing the sound if it exists
  if (!Options::getInstance().effectsEnabled())
  {
    return;
  }

  ui_vp_effect->setStretchToFit(ao_app->get_effect_property(fx_path, p_char, p_folder, "stretch").startsWith("true"));
  ui_vp_effect->setResizeMode(ao_app->get_scaling(ao_app->get_effect_property(fx_path, p_char, p_folder, "scaling")));
  ui_vp_effect->setFlipped(ao_app->get_effect_property(fx_path, p_char, p_folder, "respect_flip").startsWith("true") && m_chatmessage.flip);

  bool looping = ao_app->get_effect_property(fx_path, p_char, p_folder, "loop").startsWith("true");

  int max_duration = ao_app->get_effect_property(fx_path, p_char, p_folder, "max_duration").toInt();

  bool cull = ao_app->get_effect_property(fx_path, p_char, p_folder, "cull").startsWith("true");

  // Possible values: "chat", "character", "behind"
  QString layer = ao_app->get_effect_property(fx_path, p_char, p_folder, "layer").toLower();
  if (layer == "behind")
  {
    ui_vp_effect->setParent(ui_viewport);
    ui_vp_effect->stackUnder(ui_vp_player_char);
  }
  else if (layer == "character")
  {
    ui_vp_effect->setParent(ui_viewport);
    ui_vp_effect->stackUnder(ui_vp_desk);
  }
  else if (layer == "over")
  {
    ui_vp_effect->setParent(ui_viewport);
    ui_vp_effect->raise();
  }
  else
  { // if (layer == "chat") {
    ui_vp_effect->setParent(this);
    ui_vp_effect->stackUnder(ui_vp_objection);
  }

  int effect_x = 0;
  int effect_y = 0;
  // The effect is not parented to viewport, meaning we're overlaying ui elements
  if (ui_vp_effect->parentWidget() != ui_viewport)
  {
    // We need to add the viewport as an offset as effects are not bound to it.
    effect_x = ui_viewport->x();
    effect_y = ui_viewport->y();
  }

  // This effect respects the character offset settings
  if (ao_app->get_effect_property(fx_path, p_char, p_folder, "respect_offset") == "true")
  {
    // Move the effects layer to match the position of our character
    const int percent = 100;
    effect_x += ui_viewport->width() * m_chatmessage.offsetX / percent;
    effect_y += ui_viewport->height() * m_chatmessage.offsetY / percent;
  }

  ui_vp_effect->move(effect_x, effect_y);

  ui_vp_effect->setMaximumDurationPerFrame(max_duration);
  ui_vp_effect->loadAndPlayAnimation(effect, looping);
  ui_vp_effect->setHideWhenStopped(cull);
}

void spritechat::Courtroom::play_char_sfx(const QString &sfx_name)
{
  sfx_player->findAndPlaySfx(sfx_name);
}

void spritechat::Courtroom::initialize_chatbox()
{
  ui_vp_showname->setText(current_showname());
  QString customchar;
  if (Options::getInstance().customChatboxEnabled())
  {
    customchar = m_chatmessage.character.toString();
  }

  QString p_misc = ao_app->get_chat(customchar);

  set_size_and_pos(ui_vp_chatbox, "ao2_chatbox", p_misc);
  set_size_and_pos(ui_vp_showname, "showname", p_misc);
  set_size_and_pos(ui_vp_message, "message", p_misc);

  QString result = ao_app->get_design_element("chatbox_always_show", "courtroom_design.ini", p_misc);
  chatbox_always_show = result == "1" || result.startsWith("true");

  // We detached the text as parent from the chatbox so it doesn't get affected
  // by the screenshake.
  ui_vp_message->move(ui_vp_message->x() + ui_vp_chatbox->x(), ui_vp_message->y() + ui_vp_chatbox->y());
  ui_vp_message->setTextInteractionFlags(Qt::NoTextInteraction);

  // For some reason, line spacing is done incorrectly unless we set it here.
  QTextCursor textCursor = ui_vp_message->textCursor();
  QTextBlockFormat linespacingFormat = QTextBlockFormat();
  textCursor.clearSelection();
  textCursor.select(QTextCursor::Document);
  linespacingFormat.setLineHeight(100, QTextBlockFormat::ProportionalHeight);
  textCursor.setBlockFormat(linespacingFormat);

  if (ui_vp_showname->text().trimmed().isEmpty()) // Whitespace showname
  {
    ui_vp_chatbox->setImage("chatblank", p_misc);
  }
  else // Aw yeah dude do some showname magic
  {
    ui_vp_showname->setVisible(true);
    if (!ui_vp_chatbox->setImage("chat", p_misc))
    {
      ui_vp_chatbox->setImage("chatbox", p_misc);
    }

    // Remember to set the showname font before the font metrics check.
    set_font(ui_vp_showname, "", "showname", customchar);

    pos_size_type default_width = ao_app->get_element_dimensions("showname", "courtroom_design.ini", p_misc);
    int extra_width = ao_app->get_design_element("showname_extra_width", "courtroom_design.ini", p_misc).toInt();
    QString align = ao_app->get_design_element("showname_align", "courtroom_design.ini", p_misc).toLower();
    if (align == "right")
    {
      ui_vp_showname->setAlignment(Qt::AlignRight);
    }
    else if (align == "center")
    {
      ui_vp_showname->setAlignment(Qt::AlignHCenter);
    }
    else if (align == "justify")
    {
      ui_vp_showname->setAlignment(Qt::AlignHCenter);
    }
    else
    {
      ui_vp_showname->setAlignment(Qt::AlignLeft);
    }

    QFontMetrics fm(ui_vp_showname->font());

    int fm_width = fm.horizontalAdvance(ui_vp_showname->text());
    if (extra_width > 0)
    {
      QString current_path = ui_vp_chatbox->image().left(ui_vp_chatbox->image().lastIndexOf('.'));
      if (fm_width > default_width.width && ui_vp_chatbox->setImage(current_path + "med")) // This text be big. Let's do some shenanigans.
      {
        ui_vp_showname->resize(default_width.width + extra_width, ui_vp_showname->height());
        if (fm_width > ui_vp_showname->width() && ui_vp_chatbox->setImage(current_path + "big")) // Biggest possible size for us.
        {
          ui_vp_showname->resize(static_cast<int>(default_width.width + (extra_width * 2)), ui_vp_showname->height());
        }
      }
      else
      {
        ui_vp_showname->resize(default_width.width, ui_vp_showname->height());
      }
    }
    else
    {
      ui_vp_showname->resize(default_width.width, ui_vp_showname->height());
    }
  }

  // This should probably be called only if any change from the last chat
  // arrow was actually detected.
  pos_size_type design_ini_result = ao_app->get_element_dimensions("chat_arrow", "courtroom_design.ini", p_misc);
  if (design_ini_result.width < 0 || design_ini_result.height < 0)
  {
    zWarning(log::ui) << "could not find \"chat_arrow\" in courtroom_design.ini";
    ui_vp_chat_arrow->hide();
  }
  else
  {
    ui_vp_chat_arrow->move(design_ini_result.x + ui_vp_chatbox->x(), design_ini_result.y + ui_vp_chatbox->y());
    ui_vp_chat_arrow->resize(design_ini_result.width, design_ini_result.height);
  }

  QString font_name;
  QString chatfont = ao_app->get_chat_font(m_chatmessage.character.toString());
  if (chatfont != "")
  {
    font_name = chatfont;
  }

  int f_pointsize = 0;
  int chatsize = ao_app->get_chat_size(m_chatmessage.character.toString());
  if (chatsize > 0)
  {
    f_pointsize = chatsize;
  }

  set_font(ui_vp_message, "", "message", customchar, font_name, f_pointsize);
}

void spritechat::Courtroom::handle_callwords()
{
  // Quickly check through the message for the word_call (callwords) sfx
  QString f_message = m_chatmessage.message;
  // No more file IO on every message.
  QStringList call_words = Options::getInstance().callwords();
  // Loop through each word in the call words list
  for (const QString &word : std::as_const(call_words))
  {
    // If our message contains that specific call word
    if (f_message.contains(word, Qt::CaseInsensitive))
    {
      // Play the call word sfx on the modcall_player sound container
      QString l_filepath = ao_app->get_sfx(Options::getInstance().callwordSfx());
      if (file_exists(l_filepath))
      {
        modcall_player->play(l_filepath);
      }
      else
      {
        modcall_player->findAndPlaySfx(ao_app->get_court_sfx("word_call"));
      }

      // Make the window flash
      QApplication::alert(this);
      // Break the loop so we don't spam sound effects
      break;
    }
  }
}

void spritechat::Courtroom::display_evidence_image()
{
  QString side = m_chatmessage.side;
  if (const auto item = evidence_registry.evidence(m_chatmessage.evidenceId))
  {
    //  def jud and hlp should display the evidence icon on the RIGHT side
    bool is_left_side = !(side.startsWith("def") || side == "hlp"); // FIXME : Hardcoded
    ui_vp_evidence_display->show_evidence(item->id, item->evidence.image, is_left_side, sfx_player->volume());
  }
  else
  {
    ui_vp_evidence_display->setLastEvidenceId(theory::NoEvidenceId);
  }
}

void spritechat::Courtroom::handle_ic_speaking()
{
  QString side = m_chatmessage.side;
  if (m_chatmessage.emoteMode == theory::EmoteMode::Zoom || m_chatmessage.emoteMode == theory::EmoteMode::PreAnimationZoom)
  {
    // Hide the desks
    ui_vp_desk->hide();

    // Obtain character information for our character
    QString filename;
    // I still hate this hardcoding. If we're on pos pro, hlp and wit, use prosecution_speedlines. Otherwise, defense_speedlines.
    if (side.startsWith("pro") || side == "hlp" || side.startsWith("wit"))
    {
      filename = "prosecution_speedlines";
    }
    else
    {
      filename = "defense_speedlines";
    }

    // We're zooming, so hide the pair character and ignore pair offsets. This ain't about them.
    ui_vp_sideplayer_char->hide();
    ui_vp_player_char->move(0, 0);
    ui_vp_speedlines->loadAndPlayAnimation(filename, m_chatmessage.character.toString(), ao_app->get_chat(m_chatmessage.character.toString()));
  }

  // Check if this is a talking color (white text, etc.)
  color_is_talking = !chat_colors.at(m_chatmessage.textColor).noSpeaker;
  QString filename;
  // If color is talking, and our state isn't already talking
  if (color_is_talking && text_state == 1 && anim_state < 2)
  {
    // Play the talking animation
    anim_state = 2;
    filename = m_chatmessage.emote;
    ui_vp_player_char->loadCharacterEmote(m_chatmessage.character.toString(), m_chatmessage.emote, CharacterAnimationLayer::TalkEmote);
    ui_vp_player_char->setPlayOnce(false);
    ui_vp_player_char->show();
    ui_vp_player_char->startPlayback();
    // Set the anim state accordingly
  }
  else if (anim_state < 3 && anim_state != 3) // Set it to idle as we're not on that already
  {
    // Play the idle animation
    anim_state = 3;
    filename = m_chatmessage.emote;
    ui_vp_player_char->loadCharacterEmote(m_chatmessage.character.toString(), m_chatmessage.emote, CharacterAnimationLayer::IdleEmote);
    ui_vp_player_char->setPlayOnce(false);
    ui_vp_player_char->show();
    ui_vp_player_char->startPlayback();
  }

  // Begin parsing through the chatbox message
  start_chat_ticking();
}

struct PauseInfo
{
  int pauseMs;
  int digit_count;
};

static std::optional<PauseInfo> parse_pause_duration(const QString &text, int start_pos)
{
  int pos = start_pos;
  while (pos < text.length() && text[pos].isDigit())
  {
    pos++;
  }

  if (pos == start_pos)
  {
    return PauseInfo{1000, 0};
  }

  int value = qMin(10000, text.mid(start_pos, pos - start_pos).toInt());
  return std::optional<PauseInfo>{PauseInfo{value, pos - start_pos}};
}

QString spritechat::Courtroom::filter_ic_text(QString p_text, bool html, int target_pos, int default_color)
{
  QString p_text_escaped;

  int check_pos = 0;
  int check_pos_escaped = 0;
  bool parse_escape_seq = false;
  std::stack<int> ic_color_stack;

  // Text alignment shenanigans. Could make a dropdown for this later, too!
  QString align;
  if (p_text.trimmed().startsWith("~~"))
  {
    p_text.remove(p_text.indexOf("~~"), 2);
    if (target_pos != -1)
    {
      target_pos = qMax(0, target_pos - 2);
    }

    align = "center";
  }
  else if (p_text.trimmed().startsWith("~>"))
  {
    p_text.remove(p_text.indexOf("~>"), 2);
    if (target_pos != -1)
    {
      target_pos = qMax(0, target_pos - 2);
    }

    align = "right";
  }
  else if (p_text.trimmed().startsWith("<>"))
  {
    p_text.remove(p_text.indexOf("<>"), 2);
    if (target_pos != -1)
    {
      target_pos = qMax(0, target_pos - 2);
    }

    align = "justify";
  }

  // If html is enabled, prepare this text to be all ready for it.
  if (html)
  {
    ic_color_stack.push(default_color);
    QString appendage = "<font color=\"$c" + QString::number(default_color) + "\">";

    if (!align.isEmpty())
    {
      appendage.prepend("<div align=" + align + ">");
    }

    p_text_escaped.insert(check_pos_escaped, appendage);
    check_pos_escaped += appendage.size();
  }

  // Current issue: does not properly escape html stuff.
  // Solution: probably parse p_text and export into a different string
  // separately, perform some mumbo jumbo to properly adjust string indexes.
  while (check_pos < p_text.size())
  {
    QString f_rest = p_text.right(p_text.size() - check_pos);
    QTextBoundaryFinder tbf(QTextBoundaryFinder::Grapheme, f_rest);
    QString f_character;
    int f_char_length;
    int f_char_bytes;

    tbf.toNextBoundary();

    if (tbf.position() == -1)
    {
      f_character = f_rest;
    }
    else
    {
      f_character = f_rest.left(tbf.position());
    }

    f_char_bytes = f_char_length = f_character.length();

    if (html)
    {
      f_character = f_character.toHtmlEscaped();
      f_char_length = f_character.length();
    }

    bool color_update = false;
    bool is_end = false;
    bool skip = false;

    if (!parse_escape_seq)
    {
      if (f_character == "\\")
      {
        parse_escape_seq = true;
        skip = true;
      }
      // Nothing related to colors here
      else if (f_character == "{" || f_character == "}") //|| f_character == "@" || f_character == "$")
      {
        skip = true;
      }
      // Parse markdown colors
      else
      {
        for (int c = 0; c < chat_colors.length(); ++c)
        {
          // Clear the stored optimization information
          QString markdown_start = chat_colors.at(c).symbolStart;
          QString markdown_end = chat_colors.at(c).symbolEnd;
          if (html)
          {
            markdown_start = markdown_start.toHtmlEscaped();
            markdown_end = markdown_end.toHtmlEscaped();
          }

          bool markdown_remove = chat_colors.at(c).removeSymbols;
          if (markdown_start.isEmpty()) // Not defined
          {
            continue;
          }

          if (markdown_end.isEmpty() || markdown_end == markdown_start) //"toggle switch" type
          {
            if (f_character == markdown_start)
            {
              if (html)
              {
                if (!ic_color_stack.empty() && ic_color_stack.top() == c && default_color != c)
                {
                  ic_color_stack.pop(); // Cease our coloring
                  is_end = true;
                }
                else
                {
                  ic_color_stack.push(c); // Begin our coloring
                }

                color_update = true;
              }

              skip = markdown_remove;
              break; // Prevent it from looping forward for whatever reason
            }
          }
          else if (f_character == markdown_start || (f_character == markdown_end && !ic_color_stack.empty() && ic_color_stack.top() == c))
          {
            if (html)
            {
              if (f_character == markdown_end)
              {
                ic_color_stack.pop(); // Cease our coloring
                is_end = true;
              }
              else if (f_character == markdown_start)
              {
                ic_color_stack.push(c); // Begin our coloring
              }

              color_update = true;
            }

            skip = markdown_remove;
            break; // Prevent it from looping forward for whatever reason
          }
        }

        // Parse the newest color stack
        if (color_update && (target_pos <= -1 || check_pos < target_pos))
        {
          if (!parse_escape_seq)
          {
            QString appendage = "</font>";

            if (!ic_color_stack.empty())
            {
              appendage += "<font color=\"$c" + QString::number(ic_color_stack.top()) + "\">";
            }

            if (is_end && !skip)
            {
              p_text_escaped.insert(check_pos_escaped,
                                    f_character); // Add that char right now
              check_pos_escaped += f_char_length; // So the closing char is captured too
              skip = true;
            }

            p_text_escaped.insert(check_pos_escaped, appendage);
            check_pos_escaped += appendage.size();
          }
        }
      }
    }
    else
    {
      if (f_character == "n") // \n, that's a line break son
      {
        QString appendage = "<br/>";
        if (!html)
        {
          appendage = "\\n "; // visual representation of a newline
        }

        p_text_escaped.insert(check_pos_escaped, appendage);
        check_pos_escaped += appendage.size();
        skip = true;
      }

      if (f_character == "s" || f_character == "f" || f_character == "p") // screenshake/flash/pause
      {
        skip = true;
        if (f_character == "p") // also skip any following digits
        {
          if (auto info = parse_pause_duration(p_text, check_pos + f_char_bytes))
          {
            check_pos += info->digit_count;
          }
        }
      }

      parse_escape_seq = false;
    }

    // Make all chars we're not supposed to see invisible
    if (target_pos > -1 && check_pos == target_pos)
    {
      QString appendage;
      if (!ic_color_stack.empty())
      {
        if (!is_end) // Was our last coloring char ending the color stack or nah
        {
          // God forgive me for my transgressions but I have refactored this
          // whole thing about 25 times and having to refactor it again to more
          // elegantly support this will finally make me go insane.
          color_is_talking = !chat_colors.at(ic_color_stack.top()).noSpeaker;
        }

        // Clean it up, we're done here
        while (!ic_color_stack.empty())
        {
          ic_color_stack.pop();
        }

        appendage += "</font>";
      }

      ic_color_stack.push(-1); // Dummy colorstack push for maximum </font> appendage
      appendage += "<font color=\"#00000000\">";
      p_text_escaped.insert(check_pos_escaped, appendage);
      check_pos_escaped += appendage.size();
    }

    if (!skip)
    {
      p_text_escaped.insert(check_pos_escaped, f_character);
      check_pos_escaped += f_char_length;
    }

    check_pos += f_char_bytes;
  }

  if (!ic_color_stack.empty() && html)
  {
    p_text_escaped.append("</font>");
  }

  if (html)
  {
    // Example: https://regex101.com/r/oL4nM9/37 - this replaces
    // excessive/trailing/etc. whitespace with non-breaking space. I WOULD use
    // white-space: pre; stylesheet tag, but for whataver reason it doesn't work
    // no matter where I try it. If somoene else can get that piece of HTML
    // memery to work, please do.
    static QRegularExpression whitespace("^\\s|(?<=\\s)\\s");
    p_text_escaped.replace(whitespace, "&nbsp;");
    if (!align.isEmpty())
    {
      p_text_escaped.append("</div>");
    }
  }

  return p_text_escaped;
}

void spritechat::Courtroom::log_ic_text(const QString &p_name, const QString &p_showname, const QString &p_message, const QString &p_action, int p_color, bool p_selfname)
{
  ChatLogPiece log_entry;
  log_entry.character = p_name;
  log_entry.character_name = p_showname;
  log_entry.local_player = p_selfname;
  log_entry.message = p_message;
  log_entry.action = p_action;
  log_entry.color = p_color;
  log_entry.timestamp = QDateTime::currentDateTimeUtc();
  ic_chatlog_history.append(log_entry);

  if (Options::getInstance().logToTextFileEnabled() && !ao_app->log_filename.isEmpty())
  {
    ao_app->append_to_file(log_entry.toString(), ao_app->log_filename, true);
  }

  while (ic_chatlog_history.size() > log_maximum_blocks && log_maximum_blocks > 0)
  {
    ic_chatlog_history.removeFirst();
  }
}

void spritechat::Courtroom::append_ic_text(const QString &p_text, const QString &p_name, const QString &p_char, const QString &p_action, int color, bool selfname, const QDateTime &timestamp)
{
  QColor chatlog_color = ao_app->get_color("ic_chatlog_color", "courtroom_fonts.ini");
  QTextCharFormat bold;
  QTextCharFormat normal;
  QTextCharFormat italics;
  QTextCharFormat own_name;
  QTextCharFormat other_name;
  QTextCharFormat timestamp_format;
  QTextCharFormat selftimestamp_format;
  QTextBlockFormat format;
  bold.setFontWeight(QFont::Bold);
  normal.setFontWeight(QFont::Normal);
  italics.setFontItalic(true);
  own_name.setFontWeight(QFont::Bold);
  own_name.setForeground(ao_app->get_color("ic_chatlog_selfname_color", "courtroom_fonts.ini"));
  other_name.setFontWeight(QFont::Bold);
  other_name.setForeground(ao_app->get_color("ic_chatlog_showname_color", "courtroom_fonts.ini"));
  timestamp_format.setForeground(ao_app->get_color("ic_chatlog_timestamp_color", "courtroom_fonts.ini"));
  selftimestamp_format.setForeground(ao_app->get_color("ic_chatlog_selftimestamp_color", "courtroom_fonts.ini"));
  format.setTopMargin(log_margin);
  const QTextCursor old_cursor = ui_ic_chatlog->textCursor();
  const int old_scrollbar_value = ui_ic_chatlog->verticalScrollBar()->value();
  const bool need_newline = !ui_ic_chatlog->document()->isEmpty();
  const int scrollbar_target_value = log_goes_downwards ? ui_ic_chatlog->verticalScrollBar()->maximum() : ui_ic_chatlog->verticalScrollBar()->minimum();

  QString displayname = custom_shownames ? p_name : ao_app->get_showname(p_char);

  last_ic_message = displayname + ":" + p_text;

  ui_ic_chatlog->moveCursor(log_goes_downwards ? QTextCursor::End : QTextCursor::Start);

  // Only prepend with newline if log goes downwards
  if (log_goes_downwards && need_newline)
  {
    ui_ic_chatlog->textCursor().insertBlock(format);
  }

  // Timestamp if we're doing that meme
  if (log_timestamp)
  {
    // Format the timestamp
    QTextCharFormat format = selfname ? selftimestamp_format : timestamp_format;
    if (timestamp.isValid())
    {
      ui_ic_chatlog->textCursor().insertText("[" + timestamp.toString(log_timestamp_format) + "] ", format);
    }
    else
    {
      zCritical(log::ic) << "could not insert invalid timestamp" << timestamp;
    }
  }

  // Format the name of the actor
  QTextCharFormat name_format = selfname ? own_name : other_name;
  ui_ic_chatlog->textCursor().insertText(displayname, name_format);
  // Special case for stopping the music
  if (p_action == tr("has stopped the music"))
  {
    ui_ic_chatlog->textCursor().insertText(" " + p_action + ".", normal);
  }
  // Make shout text bold
  else if (p_action == tr("shouts") && log_ic_actions)
  {
    ui_ic_chatlog->textCursor().insertText(" " + p_action + " ", normal);
    if (log_colors)
    {
      ui_ic_chatlog->textCursor().insertHtml("<b>" + filter_ic_text(p_text, true, -1, 0).replace("$c0", chatlog_color.name(QColor::HexArgb)) + "</b>");
    }
    else
    {
      ui_ic_chatlog->textCursor().insertText(" " + p_text, italics);
    }
  }
  // If action not blank:
  else if (p_action != "" && log_ic_actions)
  {
    // Format the action in normal
    ui_ic_chatlog->textCursor().insertText(" " + p_action, normal);
    if (log_newline)
    {
      // For some reason, we're forced to use <br> instead of the more sensible
      // \n. Why? Because \n is treated as a new Block instead of a soft newline
      // within a paragraph!
      ui_ic_chatlog->textCursor().insertHtml("<br>");
    }
    else
    {
      ui_ic_chatlog->textCursor().insertText(": ", normal);
    }

    // Format the result in italics
    ui_ic_chatlog->textCursor().insertText(p_text + ".", italics);
  }
  else
  {
    if (log_newline)
    {
      // For some reason, we're forced to use <br> instead of the more sensible
      // \n. Why? Because \n is treated as a new Block instead of a soft newline
      // within a paragraph!
      ui_ic_chatlog->textCursor().insertHtml("<br>");
    }
    else
    {
      ui_ic_chatlog->textCursor().insertText(": ", normal);
    }

    // Format the result according to html
    if (log_colors)
    {
      QString p_text_filtered = filter_ic_text(p_text, true, -1, color);
      p_text_filtered = p_text_filtered.replace("$c0", chatlog_color.name(QColor::HexArgb));
      for (int c = 1; c < chat_colors.length(); ++c)
      {
        QColor color_result = default_color_rgb_list.at(c);
        p_text_filtered = p_text_filtered.replace("$c" + QString::number(c), color_result.name(QColor::HexArgb));
      }

      ui_ic_chatlog->textCursor().insertHtml(p_text_filtered);
    }
    else
    {
      ui_ic_chatlog->textCursor().insertText(filter_ic_text(p_text, false), normal);
    }
  }

  // Only append with newline if log goes upwards
  if (!log_goes_downwards && need_newline)
  {
    ui_ic_chatlog->textCursor().insertBlock(format);
  }

  // If we got too many blocks in the current log, delete some.
  while (ui_ic_chatlog->document()->blockCount() > log_maximum_blocks && log_maximum_blocks > 0)
  {
    QTextCursor temp_curs = ui_ic_chatlog->textCursor();
    temp_curs.movePosition(log_goes_downwards ? QTextCursor::Start : QTextCursor::End);
    temp_curs.select(QTextCursor::BlockUnderCursor);
    temp_curs.removeSelectedText();
    if (log_goes_downwards)
    {
      temp_curs.deleteChar();
    }
    else
    {
      temp_curs.deletePreviousChar();
    }
  }

  // Finally, scroll the scrollbar to the correct position.
  if (old_cursor.hasSelection() || old_scrollbar_value != scrollbar_target_value)
  {
    // The user has selected text or scrolled away from the bottom: maintain
    // position.
    ui_ic_chatlog->setTextCursor(old_cursor);
    ui_ic_chatlog->verticalScrollBar()->setValue(old_scrollbar_value);
  }
  else
  {
    ui_ic_chatlog->verticalScrollBar()->setValue(log_goes_downwards ? ui_ic_chatlog->verticalScrollBar()->maximum() : 0);
  }
}

void spritechat::Courtroom::play_preanim(bool immediate)
{
  QString f_char = m_chatmessage.character.toString();
  sfx_delay_timer->start(m_chatmessage.sound ? m_chatmessage.sound->delayMs : 0);

  bool preanim_found = false;
  if (m_chatmessage.preAnimation)
  {
    QString anim_to_find = ao_app->get_image_suffix(ao_app->get_character_path(f_char, m_chatmessage.preAnimation.value()));
    preanim_found = file_exists(anim_to_find);
    if (!preanim_found)
    {
      zWarning(log::ic) << "could not find preanim" << m_chatmessage.preAnimation.value() << "for character" << f_char;
    }
  }

  if (!preanim_found)
  {
    if (immediate)
    {
      anim_state = 4;
    }
    else
    {
      anim_state = 1;
    }

    preanim_done();
    return;
  }

  ui_vp_player_char->loadCharacterEmote(f_char, m_chatmessage.preAnimation.value(), CharacterAnimationLayer::PreEmote);
  ui_vp_player_char->setPlayOnce(true);
  ui_vp_player_char->startPlayback();

  switch (m_chatmessage.deskMod)
  {
  case theory::DeskMod::EmoteOnlyExpanded:
    ui_vp_sideplayer_char->hide();
    ui_vp_player_char->move(0, 0);
    [[fallthrough]];
  case theory::DeskMod::EmoteOnly:
  case theory::DeskMod::Hidden:
    set_scene(false, m_chatmessage.side);
    break;

  default:
  case theory::DeskMod::PreAnimationOnlyExpanded:
  case theory::DeskMod::PreAnimationOnly:
  case theory::DeskMod::Shown:
    set_scene(true, m_chatmessage.side);
    break;
  }

  if (immediate)
  {
    anim_state = 4;
    handle_ic_speaking();
  }
  else
  {
    anim_state = 1;
  }
}

void spritechat::Courtroom::preanim_done()
{
  // Currently, someone's talking over us mid-preanim...
  if (anim_state != 1 && anim_state != 4 && anim_state != 5)
  {
    return;
  }

  anim_state = 1;

  handle_ic_speaking();
}

void spritechat::Courtroom::start_chat_ticking()
{
  // we need to ensure that the text isn't already ticking because this function
  // can be called by two logic paths
  if (text_state != 0)
  {
    return;
  }

  // Display the evidence
  display_evidence_image();

  // handle expanded desk mods
  switch (m_chatmessage.deskMod)
  {
  case theory::DeskMod::EmoteOnlyExpanded:
    set_self_offset(m_chatmessage.offsetX, m_chatmessage.offsetY, ui_vp_player_char);
    [[fallthrough]];
  default:
  case theory::DeskMod::EmoteOnly:
  case theory::DeskMod::Shown:
    set_scene(true, m_chatmessage.side);
    break;

  case theory::DeskMod::PreAnimationOnlyExpanded:
    ui_vp_sideplayer_char->hide();
    ui_vp_player_char->move(0, 0);
    [[fallthrough]];
  case theory::DeskMod::PreAnimationOnly:
  case theory::DeskMod::Hidden:
    set_scene(false, m_chatmessage.side);
    break;
  }

  if (m_chatmessage.effect)
  {
    this->do_effect(m_chatmessage.effect->name, m_chatmessage.effect->sound, m_chatmessage.character.toString(), m_chatmessage.effect->folder);
  }
  else if (m_chatmessage.realization)
  {
    this->do_flash();
    sfx_player->findAndPlaySfx(ao_app->get_custom_realization(m_chatmessage.character.toString()));
  }

  if ((m_chatmessage.emoteMode == theory::EmoteMode::Idle || m_chatmessage.emoteMode == theory::EmoteMode::Zoom) && m_chatmessage.screenshake)
  {
    this->do_screenshake();
  }

  if (m_chatmessage.message.isEmpty())
  {
    // since the message is empty, it's technically done ticking
    text_state = 2;
    if (m_chatmessage.additive)
    {
      // Cool behavior
      ui_vp_chatbox->show();
      ui_vp_message->show();
    }
    else
    {
      ui_vp_chatbox->setVisible(chatbox_always_show);
      ui_vp_message->hide();
      // Show it if chatbox always shows
      if (Options::getInstance().characterStickerEnabled() && chatbox_always_show)
      {
        ui_vp_sticker->loadAndPlayAnimation(m_chatmessage.character.toString());
      }
      // Hide the face sticker
      else
      {
        ui_vp_sticker->stopPlayback();
      }
    }

    return;
  }

  ui_vp_chatbox->show();
  ui_vp_message->show();

  if (Options::getInstance().characterStickerEnabled())
  {
    ui_vp_sticker->loadAndPlayAnimation(m_chatmessage.character.toString());
  }

  if (!m_chatmessage.additive)
  {
    ui_vp_message->clear();
    real_tick_pos = 0;
    additive_previous = "";
  }

  tick_pos = 0;
  blip_ticker = 0;
  text_crawl_ms = Options::getInstance().textCrawlSpeedMs();
  blip_rate = Options::getInstance().blipRate();
  blank_blip = Options::getInstance().blankBlip();

  // At the start of every new message, we set the text speed to the default.
  current_display_speed = 3;
  chat_tick_timer->start(0); // Display the first char right away

  last_misc = current_misc;
  current_misc = ao_app->get_chat(m_chatmessage.character.toString());
  if ((last_misc != current_misc || char_color_rgb_list.size() < chat_colors.length()) && Options::getInstance().customChatboxEnabled())
  {
    gen_char_rgb_list(current_misc);
  }

  QString f_blips = ao_app->get_blipname(m_chatmessage.character.toString());
  f_blips = ao_app->get_blips(f_blips);
  if (!m_chatmessage.blips.isEmpty())
  {
    f_blips = ao_app->get_blips(m_chatmessage.blips);
  }

  blip_player->setBlip(f_blips);

  // means text is currently ticking
  text_state = 1;

  c_played = false;
}

void spritechat::Courtroom::chat_tick()
{
  // note: this is called fairly often
  // do not perform heavy operations here

  QString f_message = m_chatmessage.message;

  // Due to our new text speed system, we always need to stop the timer now.
  chat_tick_timer->stop();

  if (tick_pos >= f_message.size())
  {
    text_state = 2;
    // Check if we're a narrator msg
    if (m_chatmessage.emote != "")
    {
      if (anim_state < 3)
      {
        QStringList c_paths = {ao_app->get_image_suffix(ao_app->get_character_path(m_chatmessage.character.toString(), "(c)" + m_chatmessage.emote)), ao_app->get_image_suffix(ao_app->get_character_path(m_chatmessage.character.toString(), "(c)/" + m_chatmessage.emote))};
        // if there is a (c) animation for this emote and we haven't played it already
        if (file_exists(ao_app->find_image(c_paths)) && (!c_played))
        {
          anim_state = 5;
          c_played = true;
          ui_vp_player_char->loadCharacterEmote(m_chatmessage.character.toString(), m_chatmessage.emote, CharacterAnimationLayer::PostEmote);
          ui_vp_player_char->setPlayOnce(true);
          ui_vp_player_char->startPlayback();
        }
        else
        {
          anim_state = 3;
          ui_vp_player_char->loadCharacterEmote(m_chatmessage.character.toString(), m_chatmessage.emote, CharacterAnimationLayer::IdleEmote);
          ui_vp_player_char->setPlayOnce(false);
          ui_vp_player_char->startPlayback();
        }
      }
    }
    else // We're a narrator msg
    {
      anim_state = 3;
    }

    QString f_char;
    QString f_custom_theme;
    if (Options::getInstance().customChatboxEnabled())
    {
      f_char = m_chatmessage.character.toString();
      f_custom_theme = ao_app->get_chat(f_char);
    }

    ui_vp_chat_arrow->setResizeMode(ao_app->get_misc_scaling(f_custom_theme));
    ui_vp_chat_arrow->loadAndPlayAnimation("chat_arrow", f_custom_theme); // Chat stopped being processed, indicate that.
    QString f_message_filtered = filter_ic_text(f_message, true, -1, m_chatmessage.textColor);
    if (Options::getInstance().customChatboxEnabled())
    { // chatbox colors
      for (int c = 0; c < chat_colors.length(); ++c)
      {
        additive_previous = additive_previous.replace("$c" + QString::number(c), char_color_rgb_list.at(c).name(QColor::HexRgb));
        f_message_filtered = f_message_filtered.replace("$c" + QString::number(c), char_color_rgb_list.at(c).name(QColor::HexRgb));
      }
    }
    else
    { // default colors
      for (int c = 0; c < chat_colors.length(); ++c)
      {
        additive_previous = additive_previous.replace("$c" + QString::number(c), default_color_rgb_list.at(c).name(QColor::HexRgb));
        f_message_filtered = f_message_filtered.replace("$c" + QString::number(c), default_color_rgb_list.at(c).name(QColor::HexRgb));
      }
    }

    additive_previous = additive_previous + f_message_filtered;
    real_tick_pos = ui_vp_message->toPlainText().size();
    return;
  }

  // Stops blips from playing when we have a formatting option.
  bool formatting_char = false;

  QString f_rest = f_message;

  // Alignment characters
  if (tick_pos < 2)
  {
    if (f_rest.startsWith("~~") || f_rest.startsWith("~>") || f_rest.startsWith("<>"))
    {
      tick_pos += 2;
    }
  }

  f_rest.remove(0, tick_pos);
  QTextBoundaryFinder tbf(QTextBoundaryFinder::Grapheme, f_rest);
  QString f_character;
  int f_char_length;
  int msg_delay = 0;

  tbf.toNextBoundary();

  if (tbf.position() == -1)
  {
    f_character = f_rest;
  }
  else
  {
    f_character = f_rest.left(tbf.position());
  }

  f_char_length = f_character.length();
  tick_pos += f_char_length;

  // Escape character.
  if (!next_character_is_not_special)
  {
    if (f_character == "\\")
    {
      next_character_is_not_special = true;
      formatting_char = true;
    }

    // Text speed modifier.
    else if (f_character == "{")
    {
      // ++, because it INCREASES delay!
      current_display_speed++;
      formatting_char = true;
    }
    else if (f_character == "}")
    {
      current_display_speed--;
      formatting_char = true;
    }

    else
    {
      // Parse markdown colors
      for (int c = 0; c < chat_colors.length(); ++c)
      {
        QString markdown_start = chat_colors.at(c).symbolStart;
        QString markdown_end = chat_colors.at(c).symbolEnd;
        bool markdown_remove = chat_colors.at(c).removeSymbols;
        if (markdown_start.isEmpty())
        {
          continue;
        }

        if (f_character == markdown_start || f_character == markdown_end)
        {
          if (markdown_remove)
          {
            formatting_char = true;
          }

          break;
        }
      }
    }
  }
  else
  {
    if (f_character == "n")
    {
      formatting_char = true; // it's a newline
    }

    if (f_character == "s") // Screenshake.
    {
      this->do_screenshake();
      formatting_char = true;
    }

    if (f_character == "f") // Flash.
    {
      this->do_flash();
      formatting_char = true;
    }

    if (f_character == "p")
    {
      formatting_char = true;
      if (auto info = parse_pause_duration(f_message, tick_pos))
      {
        tick_pos += info->digit_count;
        real_tick_pos += f_char_length;
        chat_tick_timer->start(info->pauseMs);
        return;
      }
    }

    next_character_is_not_special = false;
  }

  // Keep the speed at bay.
  if (current_display_speed < 0)
  {
    current_display_speed = 0;
  }
  else if (current_display_speed > 6)
  {
    current_display_speed = 6;
  }

  if (msg_delay == 0)
  {
    msg_delay = text_crawl_ms * message_display_mult[current_display_speed];
  }

  if (!(tick_pos >= f_message.size()) && ((msg_delay <= 0 && tick_pos < f_message.size() - 1) || formatting_char))
  {
    {
      chat_tick_timer->start(0); // Don't bother rendering anything out as we're
                                 // doing the SPEED. (there's latency otherwise)
    }
    if (!formatting_char || f_character == "n" || f_character == "f" || f_character == "s" || f_character == "p")
    {
      real_tick_pos += f_char_length; // Adjust the tick position for the
                                      // scrollbar convenience
    }
  }
  else
  {
    // Do the colors, gradual showing, etc. in here
    QString f_message_filtered = filter_ic_text(f_message, true, tick_pos, m_chatmessage.textColor);
    if (Options::getInstance().customChatboxEnabled())
    { // use chatbox colors
      for (int c = 0; c < chat_colors.length(); ++c)
      {
        additive_previous = additive_previous.replace("$c" + QString::number(c), char_color_rgb_list.at(c).name(QColor::HexRgb));
        f_message_filtered = f_message_filtered.replace("$c" + QString::number(c), char_color_rgb_list.at(c).name(QColor::HexRgb));
      }
    }
    else
    { // just use default colors
      for (int c = 0; c < chat_colors.length(); ++c)
      {
        additive_previous = additive_previous.replace("$c" + QString::number(c), default_color_rgb_list.at(c).name(QColor::HexRgb));
        f_message_filtered = f_message_filtered.replace("$c" + QString::number(c), default_color_rgb_list.at(c).name(QColor::HexRgb));
      }
    }

    ui_vp_message->setHtml(additive_previous + f_message_filtered);

    // This should always be done AFTER setHtml. Scroll the chat window with the
    // text.

    // Make the cursor follow the message
    QTextCursor cursor = ui_vp_message->textCursor();
    cursor.setPosition(real_tick_pos);
    ui_vp_message->setTextCursor(cursor);
    real_tick_pos += f_char_length;

    ui_vp_message->ensureCursorVisible();

    // We blip every "blip rate" letters.
    // Here's an example with blank_blip being false and blip_rate being 2:
    // I am you
    // ! !  ! !
    // where ! is the blip sound
    int b_rate = blip_rate;
    // Overwhelming blip spam prevention, this method is more consistent than timers
    if (msg_delay != 0 && msg_delay <= 25)
    {
      // The default blip speed is 40ms, and if current msg_delay is 25ms,
      // the formula will result in the blip rate of:
      // 40/25 = 1.6 = 2
      // And if it's faster than that:
      // 40/10 = 4
      b_rate = qMax(b_rate, qRound(static_cast<float>(text_crawl_ms) / msg_delay));
    }

    if ((blip_rate <= 0 && blip_ticker < 1) || (b_rate > 0 && blip_ticker % b_rate == 0))
    {
      // ignoring white space unless blank_blip is enabled.
      if (!formatting_char && (f_character != ' ' || blank_blip))
      {
        blip_player->playBlip();
        ++blip_ticker;
      }
    }
    else
    {
      // Don't fully ignore whitespace still, keep ticking until
      // we reached the need to play a blip sound - we also just
      // need to wait for a letter to play it on.
      ++blip_ticker;
    }

    // Punctuation delayer, only kicks in on speed ticks less than }}
    if (current_display_speed > 1 && PUNCTUATION_CHARS.contains(f_character))
    {
      // Making the user have to wait any longer than 1.5 of the slowest speed
      // is downright unreasonable
      int max_delay = text_crawl_ms * message_display_mult[6] * 1.5;
      msg_delay = qMin(max_delay, msg_delay * PUNCTUATION_MODIFIER);
    }

    if (m_chatmessage.emote != "")
    {
      // If this color is talking
      if (color_is_talking && anim_state != 2 && anim_state < 4) // Set it to talking as we're not on that already (though we have
      // to avoid interrupting a non-interrupted preanim)
      {
        anim_state = 2;
        ui_vp_player_char->loadCharacterEmote(m_chatmessage.character.toString(), m_chatmessage.emote, CharacterAnimationLayer::TalkEmote);
        ui_vp_player_char->setPlayOnce(false);
        ui_vp_player_char->startPlayback();
      }
      else if (!color_is_talking && anim_state < 3 && anim_state != 3) // Set it to idle as we're not on that already
      {
        anim_state = 3;
        ui_vp_player_char->loadCharacterEmote(m_chatmessage.character.toString(), m_chatmessage.emote, CharacterAnimationLayer::IdleEmote);
        ui_vp_player_char->setPlayOnce(false);
        ui_vp_player_char->startPlayback();
      }
    }

    // Continue ticking
    chat_tick_timer->start(msg_delay);
  }
}

void spritechat::Courtroom::play_sfx()
{
  if (m_chatmessage.screenshake) // Screenshake dependant on preanim sfx delay meme
  {
    this->do_screenshake();
  }

  if (!m_chatmessage.sound || m_chatmessage.sound->name == "1")
  {
    return;
  }

  sfx_player->findAndPlaySfx(m_chatmessage.sound->name);
  sfx_player->setLooping(m_chatmessage.sound->loop && Options::getInstance().loopingSfx());
}

void spritechat::Courtroom::set_scene(bool show_desk, const QString &f_side)
{
  BackgroundPosition pos = ao_app->get_pos_path(f_side);

  if (file_exists(ao_app->get_image_suffix(ao_app->get_background_path(pos.background))))
  {
    ui_vp_background->show();
    ui_vp_background->loadAndPlayAnimation(pos.background);
  }
  else if (file_exists(ao_app->get_image_suffix(ao_app->get_background_path("wit"))))
  {
    ui_vp_background->show();
    ui_vp_background->loadAndPlayAnimation(ao_app->get_image_suffix(ao_app->get_background_path("wit")));
  }
  else
  {
    ui_vp_background->hide();
  }

  if (file_exists(ao_app->get_image_suffix(ao_app->get_background_path(pos.desk))))
  {
    ui_vp_desk->loadAndPlayAnimation(pos.desk);
  }
  else
  {
    show_desk = false;
  }

  QSize scaled_frame_size = ui_viewport->size();
  QPoint scaled_pos = QPoint(0, 0);
  if (pos.origin)
  {
    int viewport_height = ui_viewport->height();
    int viewport_width = ui_viewport->width();
    QSize frame_size = ui_vp_background->frameSize();
    int frame_height = frame_size.height();

    double scale = double(viewport_height) / double(frame_height);
    scaled_frame_size = frame_size * scale;
    scaled_pos = QPoint(-(pos.origin.value() * scale - viewport_width / 2), 0);
  }

  ui_vp_background->resize(scaled_frame_size);
  ui_vp_background->move(scaled_pos);
  ui_vp_desk->resize(scaled_frame_size);
  ui_vp_desk->move(scaled_pos);

  last_side = f_side;
  if (show_desk)
  {
    ui_vp_desk->show();
  }
  else
  {
    ui_vp_desk->hide();
  }
}

void spritechat::Courtroom::set_self_offset(int offset_x, int offset_y, AnimationLayer *p_layer)
{
  p_layer->move(ui_viewport->width() * offset_x / 100, ui_viewport->height() * offset_y / 100);
}

void spritechat::Courtroom::set_ip_list(QString p_list)
{
  QString f_list = p_list.replace("|", ":").replace("*", "\n");

  ui_server_chatlog->append(f_list);
}

theory::CharacterId spritechat::Courtroom::get_character_id()
{
  return m_character;
}

QString spritechat::Courtroom::get_current_char()
{
  return m_character.toString();
}

QString spritechat::Courtroom::get_current_background()
{
  return current_background;
}

QString spritechat::Courtroom::default_side()
{
  return ao_app->get_char_side(get_current_char());
}

QString spritechat::Courtroom::current_or_default_side()
{
  QString side = ui_pos_dropdown->currentText();

  if (side.isEmpty())
  {
    side = default_side();
  }

  return side;
}

void spritechat::Courtroom::handle_song(const theory::MusicChangedPacket &packet)
{
  const theory::MusicChannel channel = packet.channel;
  const theory::MusicEffects effects = packet.effects;
  const bool looping = packet.loop;

  const bool is_stop = !packet.track || packet.track->trimmed().isEmpty();

  QString f_song;
  QString f_song_clear;
  if (!is_stop)
  {
    f_song = packet.track.value();
    f_song_clear = find_track(f_song).value_or(theory::MusicTrack{.fileName = f_song}).displayName();
  }

  theory::CharacterId n_char = packet.character;

  const QString asset_url = server_settings->assetUrl;
  if (!is_stop && !file_exists(ao_app->get_sfx_suffix(ao_app->get_music_path(f_song))) && !f_song.startsWith("http") && !asset_url.isEmpty())
  {
    f_song = (asset_url + "sounds/music/" + f_song).toLower();
  }

  AOTrack track;
  if (!is_stop)
  {
    track = track_library.track(f_song, packet.sample);
  }

  if (n_char != theory::NoCharacterId)
  {
    QString str_char = n_char.toString();
    QString str_show = ao_app->get_showname(str_char);
    if (packet.characterName)
    {
      str_show = packet.characterName.value();
    }

    if (!muted_players.contains(packet.playerId))
    {
      bool selfname = n_char == m_character;
      if (is_stop)
      {
        log_ic_text(str_char, str_show, "", tr("has stopped the music"), 0, selfname);
        append_ic_text("", str_show, str_char, tr("has stopped the music"), 0, selfname);
      }
      else
      {
        QString f_message = f_song;
        QString f_text = f_song_clear;
        if (track.sample)
        {
          f_message = QStringLiteral("%1 (%2)").arg(f_song, track.sample->title);
          f_text = QStringLiteral("%1 (%2)").arg(f_song_clear, track.sample->title);
        }

        log_ic_text(str_char, str_show, f_message, tr("has played a song"), 0, selfname);
        append_ic_text(f_text, str_show, str_char, tr("has played a song"), 0, selfname);
      }
    }
  }

  // Current song UI only displays the song playing, not other channels.
  // Any other music playing is irrelevant.
  if (channel == theory::MusicChannel::Music)
  {
    if (is_stop)
    {
      ui_music_name->setText(tr("None"));
    }
    else
    {
      ui_music_name->setText(f_song_clear);
    }
  }

  if (is_stop)
  {
    if (channel == theory::MusicChannel::Music)
    {
      music_player->stop(effects);
    }
    else if (channel == theory::MusicChannel::Ambient)
    {
      ambient_player->stop(effects);
    }

    return;
  }

  if (channel == theory::MusicChannel::Music)
  {
    QtConcurrent::run([=, this] { music_player->play(track, effects, looping); });
  }
  else if (channel == theory::MusicChannel::Ambient)
  {
    QtConcurrent::run([=, this] { ambient_player->play(track, effects, looping); });
  }
}

void spritechat::Courtroom::handle_wtce(const theory::SplashPacket &packet)
{
  QString bg_misc = ao_app->read_design_ini("misc", ao_app->get_background_path("design.ini"));
  QString sfx_name;
  QString filename;
  ui_vp_wtce->setMaximumDurationPerFrame(WTCE_MAX_TIME_MS);

  switch (packet.type)
  {
  default:
  // End testimony indicator
  case theory::SplashType::None:
    ui_vp_testimony->stopPlayback();
    return;

  case theory::SplashType::WitnessTestimony:
    sfx_name = ao_app->get_court_sfx("witness_testimony", bg_misc);
    if (sfx_name == "")
    {
      sfx_name = ao_app->get_court_sfx("witnesstestimony", bg_misc);
    }

    filename = "witnesstestimony_bubble";
    ui_vp_testimony->loadAndPlayAnimation("testimony", "", bg_misc);
    break;

  case theory::SplashType::CrossExamination:
    sfx_name = ao_app->get_court_sfx("cross_examination", bg_misc);
    if (sfx_name == "")
    {
      sfx_name = ao_app->get_court_sfx("crossexamination", bg_misc);
    }

    filename = "crossexamination_bubble";
    ui_vp_testimony->stopPlayback();
    break;

  case theory::SplashType::NotGuilty:
    ui_vp_wtce->setMaximumDurationPerFrame(VERDICT_MAX_TIME_MS);
    sfx_name = ao_app->get_court_sfx("not_guilty", bg_misc);
    if (sfx_name == "")
    {
      sfx_name = ao_app->get_court_sfx("notguilty", bg_misc);
    }

    filename = "notguilty_bubble";
    ui_vp_testimony->stopPlayback();
    break;

  case theory::SplashType::Guilty:
    ui_vp_wtce->setMaximumDurationPerFrame(VERDICT_MAX_TIME_MS);
    sfx_name = ao_app->get_court_sfx("guilty", bg_misc);
    filename = "guilty_bubble";
    ui_vp_testimony->stopPlayback();
    break;

  case theory::SplashType::Custom:
    ui_vp_wtce->setMaximumDurationPerFrame(VERDICT_MAX_TIME_MS);
    sfx_name = packet.custom.value_or(QString());
    filename = packet.custom.value_or(QString());
    break;
  }

  sfx_player->findAndPlaySfx(sfx_name);
  ui_vp_wtce->loadAndPlayAnimation(filename, "", bg_misc);
  ui_vp_wtce->setPlayOnce(true);
}

void spritechat::Courtroom::set_hp_bar(theory::HealthBar p_bar, int p_state)
{
  if (p_state < theory::MinimumHealth || p_state > theory::MaximumHealth)
  {
    return;
  }

  int prev_state = p_state;
  if (p_bar == theory::HealthBar::Defense)
  {
    ui_defense_bar->setImage("defensebar" + QString::number(p_state));
    prev_state = defense_bar_state;
    defense_bar_state = p_state;
  }
  else if (p_bar == theory::HealthBar::Prosecution)
  {
    ui_prosecution_bar->setImage("prosecutionbar" + QString::number(p_state));
    prev_state = prosecution_bar_state;
    prosecution_bar_state = p_state;
  }

  QString sfx_name;
  QString effect_name;
  if (p_state > prev_state)
  {
    sfx_name = ao_app->get_penalty_value("hp_increased_sfx");
    effect_name = ao_app->get_penalty_value("hp_increased_effect").toLower();
  }
  else if (p_state < prev_state)
  {
    sfx_name = ao_app->get_penalty_value("hp_decreased_sfx");
    effect_name = ao_app->get_penalty_value("hp_decreased_effect").toLower();
  }
  else
  {
    return;
  }

  if (effect_name == "screenshake")
  {
    do_screenshake();
  }
  else if (effect_name == "flash")
  {
    do_flash();
  }
  else
  {
    do_effect(effect_name, "", "", "");
  }

  if (!sfx_name.isEmpty())
  {
    sfx_player->findAndPlaySfx(sfx_name);
  }
}

void spritechat::Courtroom::show_judge_controls(bool visible)
{
  QList<QWidget *> judge_controls = {ui_witness_testimony, ui_cross_examination, ui_guilty, ui_not_guilty, ui_defense_minus, ui_defense_plus, ui_prosecution_minus, ui_prosecution_plus};

  for (QWidget *control : judge_controls)
  {
    if (visible)
    {
      control->show();
    }
    else
    {
      control->hide();
    }
  }
}

void spritechat::Courtroom::mod_called(const QString &p_ip)
{
  ui_server_chatlog->append(p_ip);
  if (!ui_guard->isChecked())
  {
    modcall_player->findAndPlaySfx(ao_app->get_court_sfx("mod_call"));
    QApplication::alert(this);
  }
}

void spritechat::Courtroom::on_ooc_return_pressed()
{
  if (ui_ooc_chat_message_box->isOverflowing() || ui_ooc_chat_name_box->isOverflowing())
  {
    return;
  }

  QString ooc_message = ui_ooc_chat_message->text();
  ui_ooc_chat_message->record();

  if (ooc_message.startsWith("/pos"))
  {
    if (ooc_message == "/pos jud")
    {
      show_judge_controls(true);
    }
    else
    {
      show_judge_controls(false);
    }
  }

  theory::OocMessagePacket packet;
  packet.name = ui_ooc_chat_name->text();
  packet.message = ooc_message;

  if (server_ooc)
  {
    transport.shipVerifiedPacket(packet);
  }

  ui_ooc_chat_message->clear();

  ui_ooc_chat_message->setFocus();
}

void spritechat::Courtroom::on_ooc_toggle_clicked()
{
  if (server_ooc)
  {
    ui_debug_log->show();
    ui_server_chatlog->hide();
    ui_ooc_toggle->setText(tr("Debug"));

    server_ooc = false;
  }
  else
  {
    ui_debug_log->hide();
    ui_server_chatlog->show();
    ui_ooc_toggle->setText(tr("Server"));

    server_ooc = true;
  }
}

// Todo: multithread this due to some servers having large as hell music list
void spritechat::Courtroom::on_music_search_edited(const QString &p_text)
{
  // Iterate through all QTreeWidgetItem items
  if (!ui_music_list->isHidden())
  {
    QTreeWidgetItemIterator it(ui_music_list);
    while (*it)
    {
      (*it)->setHidden(p_text != "");
      ++it;
    }

    last_music_search = p_text;
  }

  if (!ui_area_list->isHidden())
  {
    QTreeWidgetItemIterator ait(ui_area_list);
    while (*ait)
    {
      (*ait)->setHidden(p_text != "");
      ++ait;
    }

    last_area_search = p_text;
  }

  if (p_text != "")
  {
    if (!ui_music_list->isHidden())
    {
      // Search in metadata
      QList<QTreeWidgetItem *> clist = ui_music_list->findItems(ui_music_search->text(), Qt::MatchContains | Qt::MatchRecursive, 1);
      for (QTreeWidgetItem *item : std::as_const(clist))
      {
        if (item->parent() != nullptr) // So the category shows up too
        {
          item->parent()->setHidden(false);
        }

        item->setHidden(false);
      }
    }

    if (!ui_area_list->isHidden())
    {
      // Search in metadata
      QList<QTreeWidgetItem *> alist = ui_area_list->findItems(ui_music_search->text(), Qt::MatchContains | Qt::MatchRecursive, 1);
      for (QTreeWidgetItem *item : std::as_const(alist))
      {
        if (item->parent() != nullptr) // So the category shows up too
        {
          item->parent()->setHidden(false);
        }

        item->setHidden(false);
      }
    }
  }
}

void spritechat::Courtroom::on_music_search_return_pressed()
{
  if (ui_music_search->text() == "")
  {
    ui_music_list->collapseAll();
  }
}

void spritechat::Courtroom::on_pos_dropdown_changed(const QString &p_side)
{
  if (p_side.isEmpty() || p_side == default_side())
  {
    ui_pos_remove->hide();
  }
  else
  {
    ui_pos_remove->show();
  }

  set_judge_buttons();
}

void spritechat::Courtroom::on_pos_dropdown_context_menu_requested(const QPoint &pos)
{
  QMenu *menu = new QMenu(ui_iniswap_dropdown);
  menu->setAttribute(Qt::WA_DeleteOnClose);

  menu->addAction(QString("Open background " + current_background), this, [=, this] {
    QString p_path = ao_app->get_real_path(VPath("background/" + current_background + "/"));
    if (!dir_exists(p_path))
    {
      return;
    }

    QDesktopServices::openUrl(QUrl::fromLocalFile(p_path));
  });
  menu->popup(ui_iniswap_dropdown->mapToGlobal(pos));
}

void spritechat::Courtroom::on_pos_remove_clicked()
{
  set_side(default_side());
  focus_ic_input();
}

void spritechat::Courtroom::set_iniswap_dropdown()
{
  ui_iniswap_dropdown->blockSignals(true);
  ui_iniswap_dropdown->clear();
  if (m_character == theory::NoCharacterId)
  {
    ui_iniswap_dropdown->hide();
    ui_iniswap_remove->hide();
    return;
  }

  QStringList iniswaps = ao_app->get_list_file(ao_app->get_character_path(m_character.toString(), "iniswaps.ini")) + ao_app->get_list_file(VPath("iniswaps.ini"));

  iniswaps.prepend(m_character.toString());
  iniswaps.removeDuplicates();
  if (iniswaps.size() <= 0)
  {
    ui_iniswap_dropdown->hide();
    ui_iniswap_remove->hide();
    return;
  }

  ui_iniswap_dropdown->show();
  for (int i = 0; i < iniswaps.size(); ++i)
  {
    ui_iniswap_dropdown->addItem(iniswaps.at(i));
    QString icon_path = ao_app->get_image_suffix(ao_app->get_character_path(iniswaps.at(i), "char_icon"));
    ui_iniswap_dropdown->setItemIcon(i, QIcon(icon_path));
    if (iniswaps.at(i) == m_character.toString())
    {
      ui_iniswap_dropdown->setCurrentIndex(i);
      if (i != 0)
      {
        ui_iniswap_remove->show();
      }
      else
      {
        ui_iniswap_remove->hide();
      }
    }
  }

  ui_iniswap_dropdown->blockSignals(false);
}

void spritechat::Courtroom::on_iniswap_dropdown_changed(int p_index)
{
  focus_ic_input();
  QString iniswap = ui_iniswap_dropdown->itemText(p_index);

  QStringList swaplist;
  QStringList defswaplist = ao_app->get_list_file(ao_app->get_character_path(m_character.toString(), "iniswaps.ini"));
  for (int i = 0; i < ui_iniswap_dropdown->count(); ++i)
  {
    QString entry = ui_iniswap_dropdown->itemText(i);
    if (!swaplist.contains(entry) && entry != m_character.toString() && !defswaplist.contains(entry))
    {
      swaplist.append(entry);
    }
  }

  QString p_path = ao_app->get_real_path(VPath("iniswaps.ini"));
  if (!file_exists(p_path))
  {
    p_path = get_base_path() + "iniswaps.ini";
  }

  ao_app->write_to_file(swaplist.join("\n"), p_path);
  ui_iniswap_dropdown->blockSignals(true);
  ui_iniswap_dropdown->setCurrentIndex(p_index);
  ui_iniswap_dropdown->blockSignals(false);
  if (iniswap != m_character)
  {
    theory::ChangeCharacterPacket changePacket;
    changePacket.character = iniswap;
    transport.shipPacket(changePacket);
  }

  QString icon_path = ao_app->get_image_suffix(ao_app->get_character_path(iniswap, "char_icon"));
  ui_iniswap_dropdown->setItemIcon(p_index, QIcon(icon_path));
  if (p_index != 0)
  {
    ui_iniswap_remove->show();
  }
  else
  {
    ui_iniswap_remove->hide();
  }
}

void spritechat::Courtroom::on_iniswap_context_menu_requested(const QPoint &pos)
{
  QMenu *menu = ui_iniswap_dropdown->lineEdit()->createStandardContextMenu();

  menu->setAttribute(Qt::WA_DeleteOnClose);
  menu->addSeparator();
  if (file_exists(ao_app->get_real_path(ao_app->get_character_path(m_character.toString(), "char.ini"))))
  {
    menu->addAction(QString("Edit " + m_character.toString() + "/char.ini"), this, &Courtroom::on_iniswap_edit_requested);
  }

  if (ui_iniswap_dropdown->itemText(ui_iniswap_dropdown->currentIndex()) != m_character.toString())
  {
    menu->addAction(QString("Remove " + m_character.toString()), this, &Courtroom::on_iniswap_remove_clicked);
  }

  menu->addSeparator();
  menu->addAction(QString("Open character folder " + m_character.toString()), this, [=, this] {
    QString p_path = ao_app->get_real_path(VPath("characters/" + m_character.toString() + "/"));
    if (!dir_exists(p_path))
    {
      return;
    }

    QDesktopServices::openUrl(QUrl::fromLocalFile(p_path));
  });
  menu->popup(ui_iniswap_dropdown->mapToGlobal(pos));
}

void spritechat::Courtroom::on_iniswap_edit_requested()
{
  QString p_path = ao_app->get_real_path(ao_app->get_character_path(m_character.toString(), "char.ini"));
  if (!file_exists(p_path))
  {
    return;
  }

  QDesktopServices::openUrl(QUrl::fromLocalFile(p_path));
}

void spritechat::Courtroom::on_iniswap_remove_clicked()
{
  if (ui_iniswap_dropdown->count() <= 0)
  {
    ui_iniswap_remove->hide(); // We're not supposed to see it. Do this or the
                               // client will crash
    return;
  }

  QStringList defswaplist = ao_app->get_list_file(ao_app->get_character_path(m_character.toString(), "iniswaps.ini"));
  QString iniswap = ui_iniswap_dropdown->itemText(ui_iniswap_dropdown->currentIndex());
  if (iniswap != m_character.toString() && !defswaplist.contains(iniswap))
  {
    ui_iniswap_dropdown->removeItem(ui_iniswap_dropdown->currentIndex());
  }

  on_iniswap_dropdown_changed(0); // Reset back to original
  update_character(m_character);
}

void spritechat::Courtroom::set_sfx_dropdown()
{
  ui_sfx_dropdown->blockSignals(true);
  ui_sfx_dropdown->clear();
  if (m_character == theory::NoCharacterId)
  {
    ui_sfx_dropdown->hide();
    ui_sfx_remove->hide();
    return;
  }

  // Initialzie character sound list first. Will be empty if not found.
  sound_list = ao_app->get_list_file(ao_app->get_character_path(m_character.toString(), "soundlist.ini"));

  // If AO2 sound list is empty, try to find the DRO one.
  if (sound_list.isEmpty())
  {
    sound_list = ao_app->get_list_file(ao_app->get_character_path(m_character.toString(), "sounds.ini"));
  }

  // Append default sound list after the character sound list.
  sound_list += ao_app->get_list_file(VPath("soundlist.ini"));

  QStringList display_sounds;
  for (const QString &sound : std::as_const(sound_list))
  {
    QStringList unpacked = sound.split("=");
    QString display = unpacked[0].trimmed();
    if (unpacked.size() > 1)
    {
      display = unpacked[1].trimmed();
    }

    display_sounds.append(display);
  }

  display_sounds.prepend("Nothing");
  display_sounds.prepend("Default");

  ui_sfx_dropdown->show();
  ui_sfx_dropdown->addItems(display_sounds);
  ui_sfx_dropdown->setCurrentIndex(0);
  ui_sfx_remove->hide();
  ui_sfx_dropdown->blockSignals(false);
}

void spritechat::Courtroom::on_sfx_dropdown_changed(int p_index)
{
  custom_sfx = "";
  focus_ic_input();
  if (p_index == 0)
  {
    ui_sfx_remove->hide();
  }
}

void spritechat::Courtroom::on_sfx_dropdown_custom(const QString &p_sfx)
{
  ui_sfx_remove->show();
  custom_sfx = p_sfx;
}

void spritechat::Courtroom::on_sfx_context_menu_requested(const QPoint &pos)
{
  QMenu *menu = ui_sfx_dropdown->lineEdit()->createStandardContextMenu();

  menu->setAttribute(Qt::WA_DeleteOnClose);
  menu->addSeparator();
  // SFX is not "Nothing" or "Default"?
  if (get_char_sfx() != "0" && get_char_sfx() != "1" && get_char_sfx() != "-")
  {
    // Add an option to play the SFX
    menu->addAction(QString("Play " + get_char_sfx()), this, &Courtroom::on_sfx_play_clicked);
  }

  if (file_exists(ao_app->get_real_path(ao_app->get_character_path(m_character.toString(), "soundlist.ini"))))
  {
    menu->addAction(QString("Edit " + m_character.toString() + "/soundlist.ini"), this, &Courtroom::on_sfx_edit_requested);
  }
  else
  {
    menu->addAction(QString("Edit base soundlist.ini"), this, &Courtroom::on_sfx_edit_requested);
  }

  if (!custom_sfx.isEmpty())
  {
    menu->addAction(QString("Clear Edit Text"), this, &Courtroom::on_sfx_remove_clicked);
  }

  menu->addSeparator();
  menu->addAction(QString("Open base sounds folder"), this, [=] {
    QString p_path = get_base_path() + "sounds/general/";
    if (!dir_exists(p_path))
    {
      return;
    }

    QDesktopServices::openUrl(QUrl::fromLocalFile(p_path));
  });
  menu->popup(ui_sfx_dropdown->mapToGlobal(pos));
}

void spritechat::Courtroom::on_sfx_play_clicked()
{
  sfx_player->findAndPlayCharacterSfx(get_char_sfx(), get_current_char());
}

void spritechat::Courtroom::on_sfx_edit_requested()
{
  QString p_path = ao_app->get_real_path(ao_app->get_character_path(m_character.toString(), "soundlist.ini"));
  if (!file_exists(p_path))
  {
    p_path = ao_app->get_real_path(ao_app->get_character_path(m_character.toString(), "sounds.ini"));
  }

  if (!file_exists(p_path))
  {
    p_path = ao_app->get_real_path(VPath("soundlist.ini"));
  }

  if (!file_exists(p_path))
  {
    p_path = get_base_path() + "soundlist.ini";
  }

  QDesktopServices::openUrl(QUrl::fromLocalFile(p_path));
}

void spritechat::Courtroom::on_sfx_remove_clicked()
{
  ui_sfx_remove->hide();
  ui_sfx_dropdown->setCurrentIndex(0);
  custom_sfx = "";
}

void spritechat::Courtroom::set_effects_dropdown()
{
  ui_effects_dropdown->blockSignals(true);
  ui_effects_dropdown->clear();
  if (m_character == theory::NoCharacterId)
  {
    ui_effects_dropdown->hide();
    return;
  }

  QStringList effectslist;
  effectslist.append(ao_app->get_effects(m_character.toString()));

  if (effectslist.empty())
  {
    ui_effects_dropdown->hide();
    return;
  }

  effectslist.prepend(tr("None"));

  ui_effects_dropdown->show();
  ui_effects_dropdown->addItems(effectslist);

  // Make the icons
  for (int i = 0; i < ui_effects_dropdown->count(); ++i)
  {
    QString iconpath = ao_app->get_effect("icons/" + ui_effects_dropdown->itemText(i), m_character.toString(), "");
    ui_effects_dropdown->setItemIcon(i, QIcon(iconpath));
  }

  ui_effects_dropdown->setCurrentIndex(0);
  ui_effects_dropdown->blockSignals(false);
}

void spritechat::Courtroom::on_effects_context_menu_requested(const QPoint &pos)
{
  QMenu *menu = new QMenu(this);
  menu->setAttribute(Qt::WA_DeleteOnClose);

  if (!ao_app->read_char_ini(m_character.toString(), "effects", "Options").isEmpty())
  {
    menu->addAction(QString("Open misc/" + ao_app->read_char_ini(m_character.toString(), "effects", "Options") + " folder"), this, &Courtroom::on_character_effects_edit_requested);
  }

  menu->addAction(QString("Open theme's effects folder"), this, &Courtroom::on_effects_edit_requested);
  menu->popup(ui_effects_dropdown->mapToGlobal(pos));
}
void spritechat::Courtroom::on_effects_edit_requested()
{
  QString p_path = ao_app->get_real_path(ao_app->get_theme_path("effects/"));
  if (!dir_exists(p_path))
  {
    p_path = ao_app->get_real_path(ao_app->get_theme_path("effects/", "default"));
    if (!dir_exists(p_path))
    {
      return;
    }
  }

  QDesktopServices::openUrl(QUrl::fromLocalFile(p_path));
}
void spritechat::Courtroom::on_character_effects_edit_requested()
{
  QString p_effect = ao_app->read_char_ini(m_character.toString(), "effects", "Options");
  QString p_path = ao_app->get_real_path(VPath("misc/" + p_effect + "/"));
  if (!dir_exists(p_path))
  {
    return;
  }

  QDesktopServices::openUrl(QUrl::fromLocalFile(p_path));
}

void spritechat::Courtroom::on_effects_dropdown_changed(int p_index)
{
  effect = ui_effects_dropdown->itemText(p_index);
  focus_ic_input();
}

bool spritechat::Courtroom::effects_dropdown_find_and_set(const QString &effect)
{
  for (int i = 0; i < ui_effects_dropdown->count(); ++i)
  {
    QString entry = ui_effects_dropdown->itemText(i);
    if (entry == effect)
    {
      ui_effects_dropdown->setCurrentIndex(i);
      return true;
    }
  }

  return false;
}

QString spritechat::Courtroom::get_char_sfx()
{
  if (!custom_sfx.isEmpty())
  {
    return custom_sfx;
  }

  int index = ui_sfx_dropdown->currentIndex();
  if (index == 0)
  { // Default
    return ao_app->get_sfx_name(m_character.toString(), current_emote);
  }

  if (index == 1)
  { // Nothing
    return "1";
  }

  QString sfx = sound_list[index - 2].split("=")[0].trimmed();
  if (sfx == "")
  {
    return "1";
  }

  return sfx;
}

int spritechat::Courtroom::get_char_sfx_delay()
{
  return ao_app->get_sfx_delay(m_character.toString(), current_emote);
}

void spritechat::Courtroom::on_mute_list_clicked(QModelIndex p_index)
{
  const theory::PlayerId clicked = ui_mute_list->item(p_index.row())->data(Qt::UserRole).toInt();
  if (muted_players.contains(clicked))
  {
    muted_players.remove(clicked);
  }
  else
  {
    muted_players.insert(clicked);
  }

  set_mute_list();
}

void spritechat::Courtroom::on_pair_list_clicked(QModelIndex p_index)
{
  const theory::PlayerId clicked = ui_pair_list->item(p_index.row())->data(Qt::UserRole).toInt();
  if (clicked == other_player_id)
  {
    other_player_id = theory::NoPlayerId;
  }
  else
  {
    other_player_id = clicked;
  }

  set_pair_list();
}

void spritechat::Courtroom::on_music_list_double_clicked(QTreeWidgetItem *p_item, int column)
{
  column = 1; // Column 1 is always the metadata (which we want)
  QString p_song = p_item->text(column);
  if (p_song.isEmpty()) // a playlist heading, not a track
  {
    if (Options::getInstance().stopMusicOnCategoryEnabled())
    {
      music_stop(false);
    }

    return;
  }

  theory::PlayMusicPacket packet;
  packet.track = p_song;
  packet.sample = sample_selections.value(p_song.toLower(), 0);
  packet.effects.setFlag(theory::FadeIn, music_flags & FADE_IN);
  packet.effects.setFlag(theory::FadeOut, music_flags & FADE_OUT);
  packet.effects.setFlag(theory::SynchronizePosition, music_flags & SYNC_POS);
  packet.noRepeat = music_flags & NO_REPEAT;
  transport.shipPacket(packet);
}

void spritechat::Courtroom::on_music_list_context_menu_requested(const QPoint &pos)
{
  QMenu *menu = new QMenu(this);
  menu->setAttribute(Qt::WA_DeleteOnClose);

  menu->addAction(QString(tr("Stop Current Song")), this, &Courtroom::music_stop);
  menu->addAction(QString(tr("Play Random Song")), this, &Courtroom::music_random);
  menu->addSeparator();
  menu->addAction(QString(tr("Expand All Categories")), this, &Courtroom::music_list_expand_all);
  menu->addAction(QString(tr("Collapse All Categories")), this, &Courtroom::music_list_collapse_all);
  menu->addSeparator();

  QTreeWidgetItem *current_song = ui_music_list->currentItem();
  if (ui_music_list->currentItem() && ui_music_list->currentItem()->text(2) == "1")
  {
    menu->addAction(QString(tr("Remove Favorite")), this, [this, current_song] { Courtroom::remove_favorite_song(current_song); });
    menu->addSeparator();
  }
  else if (ui_music_list->currentItem())
  {
    menu->addAction(QString(tr("Add Favorite")), this, [this, current_song] { Courtroom::add_favorite_song(current_song); });
    menu->addSeparator();
  }

  if (current_song && !current_song->text(1).isEmpty() && !current_song->text(1).startsWith("http"))
  {
    const QString track = current_song->text(1);
    if (const auto sheet = track_library.sheet(track))
    {
      const int selected = sample_selections.value(track.toLower(), 0);

      QMenu *sample_menu = menu->addMenu(tr("Sample"));
      QActionGroup *sample_group = new QActionGroup(sample_menu);
      sample_group->setExclusive(true);
      for (int i = 0; i < sheet->samples.size(); ++i)
      {
        QAction *action = sample_menu->addAction(QStringLiteral("%1: %2").arg(i + 1).arg(sheet->samples.at(i).title));
        action->setCheckable(true);
        action->setChecked(i == selected);
        sample_group->addAction(action);
        connect(action, &QAction::triggered, this, [this, track, i] { sample_selections.insert(track.toLower(), i); });
      }

      menu->addSeparator();
    }
  }

  menu->addAction(new QAction(tr("Fade Out Previous"), this));
  menu->actions().constLast()->setCheckable(true);
  menu->actions().constLast()->setChecked(music_flags & FADE_OUT);
  connect(menu->actions().constLast(), &QAction::toggled, this, &Courtroom::music_fade_out);

  menu->addAction(new QAction(tr("Fade In"), this));
  menu->actions().constLast()->setCheckable(true);
  menu->actions().constLast()->setChecked(music_flags & FADE_IN);
  connect(menu->actions().constLast(), &QAction::toggled, this, &Courtroom::music_fade_in);

  menu->addAction(new QAction(tr("Synchronize"), this));
  menu->actions().constLast()->setCheckable(true);
  menu->actions().constLast()->setChecked(music_flags & SYNC_POS);
  connect(menu->actions().constLast(), &QAction::toggled, this, &Courtroom::music_synchronize);

  menu->addAction(new QAction(tr("No Repeat"), this));
  menu->actions().constLast()->setCheckable(true);
  menu->actions().constLast()->setChecked(music_flags & NO_REPEAT);
  connect(menu->actions().constLast(), &QAction::toggled, this, &Courtroom::music_no_repeat);

  menu->addSeparator();
  menu->addAction(QString("Open base music folder"), this, [=] {
    QString p_path = get_base_path() + "sounds/music/";
    if (!dir_exists(p_path))
    {
      return;
    }

    QDesktopServices::openUrl(QUrl::fromLocalFile(p_path));
  });

  menu->popup(ui_music_list->mapToGlobal(pos));
}

void spritechat::Courtroom::add_favorite_song(QTreeWidgetItem *p_item)
{
  QSettings favorite_songs_ini(get_base_path() + "favorite_songs.ini", QSettings::IniFormat);
  QStringList favorite_songs = favorite_songs_ini.value(ao_app->server_name).toStringList();
  favorite_songs.append(p_item->text(1));

  favorite_songs_ini.setValue(ao_app->server_name, favorite_songs);
  list_music();
}

void spritechat::Courtroom::remove_favorite_song(QTreeWidgetItem *p_item)
{
  QSettings favorite_songs_ini(get_base_path() + "favorite_songs.ini", QSettings::IniFormat);
  QStringList favorite_songs = favorite_songs_ini.value(ao_app->server_name).toStringList();
  favorite_songs.removeAll(p_item->text(1));

  favorite_songs_ini.setValue(ao_app->server_name, favorite_songs);
  list_music();
}

void spritechat::Courtroom::music_fade_out(bool toggle)
{
  if (toggle)
  {
    music_flags |= FADE_OUT;
  }
  else
  {
    music_flags &= ~FADE_OUT;
  }
}

void spritechat::Courtroom::music_fade_in(bool toggle)
{
  if (toggle)
  {
    music_flags |= FADE_IN;
  }
  else
  {
    music_flags &= ~FADE_IN;
  }
}

void spritechat::Courtroom::music_synchronize(bool toggle)
{
  if (toggle)
  {
    music_flags |= SYNC_POS;
  }
  else
  {
    music_flags &= ~SYNC_POS;
  }
}

void spritechat::Courtroom::music_no_repeat(bool toggle)
{
  if (toggle)
  {
    music_flags |= NO_REPEAT;
  }
  else
  {
    music_flags &= ~NO_REPEAT;
  }
}

void spritechat::Courtroom::music_random()
{
  QList<QTreeWidgetItem *> clist;
  QTreeWidgetItemIterator it(ui_music_list, QTreeWidgetItemIterator::NotHidden | QTreeWidgetItemIterator::NoChildren);
  while (*it)
  {
    if (!(*it)->parent() || (*it)->parent()->isExpanded())
    { // add top level songs and songs in expanded categories
      clist += (*it);
    }

    ++it;
  }

  if (clist.length() == 0)
  {
    return;
  }

  on_music_list_double_clicked(clist.at(QRandomGenerator::global()->bounded(0, clist.length())), 1);
}

void spritechat::Courtroom::music_list_expand_all()
{
  ui_music_list->expandAll();
}

void spritechat::Courtroom::music_list_collapse_all()
{
  ui_music_list->collapseAll();
  // If we had a selection, restore it, or select its parent
  if (ui_music_list->selectedItems().size() > 0)
  {
    QTreeWidgetItem *current = ui_music_list->selectedItems()[0];
    if (current->parent() != nullptr)
    {
      current = current->parent();
    }

    ui_music_list->setCurrentItem(current);
  }
}

void spritechat::Courtroom::music_stop(bool no_effects)
{
  theory::PlayMusicPacket packet;
  if (!no_effects)
  {
    packet.effects.setFlag(theory::FadeIn, music_flags & FADE_IN);
    packet.effects.setFlag(theory::FadeOut, music_flags & FADE_OUT);
    packet.effects.setFlag(theory::SynchronizePosition, music_flags & SYNC_POS);
    packet.noRepeat = music_flags & NO_REPEAT;
  }

  transport.shipPacket(packet);
}

void spritechat::Courtroom::on_area_list_double_clicked(QTreeWidgetItem *p_item, int column)
{
  Q_UNUSED(column);

  theory::ChangeAreaPacket packet;
  packet.areaId = p_item->data(0, Qt::UserRole).toInt();
  transport.shipPacket(packet);
}

void spritechat::Courtroom::listPlayerListAreas()
{
  const QSignalBlocker blocker{ui_player_list_area};
  const theory::AreaId selected_area = ui_player_list_area->currentData().toInt();
  ui_player_list_area->clear();

  QHash<theory::AreaId, int> indexes;
  indexes.insert(theory::NoAreaId, ui_player_list_area->count());
  ui_player_list_area->addItem(tr("Current Area"), theory::NoAreaId);
  for (const AreaInfo &area : area_registry.areas())
  {
    indexes.insert(area.id, ui_player_list_area->count());
    ui_player_list_area->addItem(area.displayName(), area.id);
  }

  ui_player_list_area->setCurrentIndex(indexes.value(selected_area, indexes.value(theory::NoAreaId)));
  filterPlayerList();
}

void spritechat::Courtroom::filterPlayerList()
{
  const theory::AreaId selected_area = ui_player_list_area->currentData().toInt();
  if (selected_area == theory::NoAreaId)
  {
    ui_player_list->setArea(_currentArea);
    return;
  }

  ui_player_list->setArea(selected_area);
}

void spritechat::Courtroom::on_hold_it_clicked()
{
  if (objection_state == 1)
  {
    ui_hold_it->setImage("holdit");
    objection_state = 0;
  }
  else
  {
    ui_objection->setImage("objection");
    ui_take_that->setImage("takethat");
    ui_custom_objection->setImage("custom");

    ui_hold_it->setImage("holdit_selected");
    objection_state = 1;
  }

  focus_ic_input();
}

void spritechat::Courtroom::on_objection_clicked()
{
  if (objection_state == 2)
  {
    ui_objection->setImage("objection");
    objection_state = 0;
  }
  else
  {
    ui_hold_it->setImage("holdit");
    ui_take_that->setImage("takethat");
    ui_custom_objection->setImage("custom");

    ui_objection->setImage("objection_selected");
    objection_state = 2;
  }

  focus_ic_input();
}

void spritechat::Courtroom::on_take_that_clicked()
{
  if (objection_state == 3)
  {
    ui_take_that->setImage("takethat");
    objection_state = 0;
  }
  else
  {
    ui_objection->setImage("objection");
    ui_hold_it->setImage("holdit");
    ui_custom_objection->setImage("custom");

    ui_take_that->setImage("takethat_selected");
    objection_state = 3;
  }

  focus_ic_input();
}

void spritechat::Courtroom::on_custom_objection_clicked()
{
  if (objection_state == 4)
  {
    ui_custom_objection->setImage("custom");
    objection_state = 0;
  }
  else
  {
    ui_objection->setImage("objection");
    ui_take_that->setImage("takethat");
    ui_hold_it->setImage("holdit");

    ui_custom_objection->setImage("custom_selected");
    objection_state = 4;
  }

  focus_ic_input();
}

void spritechat::Courtroom::show_custom_objection_menu(const QPoint &pos)
{
  QPoint globalPos = ui_custom_objection->mapToGlobal(pos);
  QAction *selecteditem = custom_obj_menu->exec(globalPos);
  if (selecteditem)
  {
    ui_objection->setImage("objection");
    ui_take_that->setImage("takethat");
    ui_hold_it->setImage("holdit");
    ui_custom_objection->setImage("custom_selected");
    if (selecteditem->text() == ao_app->read_char_ini(m_character.toString(), "custom_name", "Shouts") || selecteditem->text() == "Default")
    {
      objection_custom = "";
    }
    else
    {
      for (const CustomObjection &custom_objection : std::as_const(custom_objections_list))
      {
        if (custom_objection.name == selecteditem->text())
        {
          objection_custom = custom_objection.filename;
          break;
        }
      }
    }

    objection_state = 4;
    custom_obj_menu->setDefaultAction(selecteditem);
  }
}

void spritechat::Courtroom::on_realization_clicked()
{
  if (realization_state == 0)
  {
    realization_state = 1;
    if (effects_dropdown_find_and_set("realization"))
    {
      on_effects_dropdown_changed(ui_effects_dropdown->currentIndex());
    }

    ui_realization->setImage("realization_pressed");
  }
  else
  {
    realization_state = 0;
    ui_effects_dropdown->setCurrentIndex(0);
    on_effects_dropdown_changed(ui_effects_dropdown->currentIndex());
    ui_realization->setImage("realization");
  }

  focus_ic_input();
}

void spritechat::Courtroom::on_screenshake_clicked()
{
  if (screenshake_state == 0)
  {
    screenshake_state = 1;
    ui_screenshake->setImage("screenshake_pressed");
  }
  else
  {
    screenshake_state = 0;
    ui_screenshake->setImage("screenshake");
  }

  focus_ic_input();
}

void spritechat::Courtroom::on_mute_clicked()
{
  if (ui_mute_list->isHidden())
  {
    ui_mute_list->show();
    ui_pair_list->hide();
    ui_pair_offset_spinbox->hide();
    ui_pair_vert_offset_spinbox->hide();
    ui_pair_order_dropdown->hide();
    ui_pair_button->setImage("pair_button");
    ui_mute->setImage("mute_pressed");
  }
  else
  {
    ui_mute_list->hide();
    ui_mute->setImage("mute");
  }
}

void spritechat::Courtroom::on_pair_clicked()
{
  if (ui_pair_list->isHidden())
  {
    ui_pair_list->show();
    ui_pair_offset_spinbox->show();
    ui_pair_vert_offset_spinbox->show();
    ui_pair_order_dropdown->show();
    ui_mute_list->hide();
    ui_mute->setImage("mute");
    ui_pair_button->setImage("pair_button_pressed");
  }
  else
  {
    ui_pair_list->hide();
    ui_pair_offset_spinbox->hide();
    ui_pair_vert_offset_spinbox->hide();
    ui_pair_order_dropdown->hide();
    ui_pair_button->setImage("pair_button");
  }
}

void spritechat::Courtroom::on_pair_order_dropdown_changed(int p_index)
{
  pair_order = p_index;
}

void spritechat::Courtroom::on_defense_minus_clicked()
{
  int f_state = defense_bar_state - 1;

  if (f_state >= theory::MinimumHealth)
  {
    theory::PenaltyPacket packet;
    packet.bar = theory::HealthBar::Defense;
    packet.value = f_state;
    transport.shipPacket(packet);
  }
}

void spritechat::Courtroom::on_defense_plus_clicked()
{
  int f_state = defense_bar_state + 1;

  if (f_state <= theory::MaximumHealth)
  {
    theory::PenaltyPacket packet;
    packet.bar = theory::HealthBar::Defense;
    packet.value = f_state;
    transport.shipPacket(packet);
  }
}

void spritechat::Courtroom::on_prosecution_minus_clicked()
{
  int f_state = prosecution_bar_state - 1;

  if (f_state >= theory::MinimumHealth)
  {
    theory::PenaltyPacket packet;
    packet.bar = theory::HealthBar::Prosecution;
    packet.value = f_state;
    transport.shipPacket(packet);
  }
}

void spritechat::Courtroom::on_prosecution_plus_clicked()
{
  int f_state = prosecution_bar_state + 1;

  if (f_state <= theory::MaximumHealth)
  {
    theory::PenaltyPacket packet;
    packet.bar = theory::HealthBar::Prosecution;
    packet.value = f_state;
    transport.shipPacket(packet);
  }
}

void spritechat::Courtroom::on_text_color_context_menu_requested(const QPoint &pos)
{
  QMenu *menu = new QMenu(this);
  menu->setAttribute(Qt::WA_DeleteOnClose);

  menu->addAction(QString("Open currently used chat_config.ini"), this, [=, this] {
    QString p_path = ao_app->get_asset("chat_config.ini", Options::getInstance().theme(), Options::getInstance().subTheme(), ao_app->DEFAULT_THEME, ao_app->get_chat(m_character.toString()));
    if (!file_exists(p_path))
    {
      return;
    }

    QDesktopServices::openUrl(QUrl::fromLocalFile(p_path));
  });
  menu->popup(ui_text_color->mapToGlobal(pos));
}

void spritechat::Courtroom::set_text_color_dropdown()
{
  // Clear the lists
  ui_text_color->clear();
  default_color_rgb_list.clear();

  // Update markdown colors. TODO: make a loading function that only loads the
  // config file once instead of several times
  QString misc_to_check = ""; // default
  if (Options::getInstance().customChatboxEnabled())
  {
    misc_to_check = ao_app->get_chat(m_character.toString()); // chatbox specific
  }

  chat_colors = ao_app->get_chat_colors(misc_to_check);
  for (int c = 0; c < chat_colors.length(); ++c)
  {
    zInfo(log::ic) << "Color " << c << ": rgb=" << chat_colors.at(c).color.name() << ", markdown_start=" << chat_colors.at(c).symbolStart << ", markdown_end=" << chat_colors.at(c).symbolEnd;
  }

  for (int c = 0; c < chat_colors.length(); ++c)
  {
    QString color_name = chat_colors.at(c).name;
    if (color_name.isEmpty()) // Not defined
    {
      if (c == 0)
      {
        color_name = tr("Default");
      }
      else
      {
        color_name = QStringLiteral("Color %1").arg(c);
      }
    }

    ui_text_color->addItem(color_name);
    QPixmap pixmap(16, 16);
    QPainter painter{&pixmap};
    painter.fillRect(pixmap.rect(), Qt::black);
    painter.fillRect(pixmap.rect().adjusted(1, 1, -1, -1), chat_colors.at(c).color);
    painter.end();
    ui_text_color->setItemIcon(ui_text_color->count() - 1, pixmap);
  }

  for (int c = 0; c < chat_colors.length(); ++c)
  {
    QColor color = ao_app->get_chat_color("c" + QString::number(c), "");
    default_color_rgb_list.append(color);
  }

  ui_ic_chat_message_highlighter->setMarkup(chat_colors);
  ui_ic_chat_message_highlighter->setDefaultColor(_currentColor.index);
}

void spritechat::Courtroom::gen_char_rgb_list(const QString &p_misc)
{
  char_color_rgb_list.clear();
  for (int c = 0; c < chat_colors.length(); ++c)
  {
    QColor color = ao_app->get_chat_color("c" + QString::number(c), p_misc);
    char_color_rgb_list.append(color);
  }
}

void spritechat::Courtroom::on_text_color_changed(int p_color)
{
  if (p_color >= 0 && p_color < chat_colors.size())
  {
    _currentColor = ChatMarkupEntry{.index = p_color, .markup = chat_colors.at(p_color)};
  }
  else
  {
    _currentColor = ChatMarkupEntry{.index = -1};
  }

  ui_ic_chat_message_highlighter->setDefaultColor(_currentColor.index);
  refresh_text_color_apply();
  focus_ic_input();
}

void spritechat::Courtroom::refresh_text_color_apply()
{
  const bool has_markup = _currentColor.isValid() && !_currentColor.markup.symbolStart.isEmpty();
  ui_text_color_apply->setEnabled(has_markup && ui_ic_chat_message->textCursor().hasSelection());
}

void spritechat::Courtroom::on_text_color_apply_clicked()
{
  QString markdown_start = _currentColor.markup.symbolStart;
  if (markdown_start.isEmpty())
  {
    zWarning(log::ic) << "Color list dropdown selected a non-existent markdown "
                         "start character";
    return;
  }

  QString markdown_end = _currentColor.markup.symbolEnd;
  if (markdown_end.isEmpty())
  {
    markdown_end = markdown_start;
  }

  QTextCursor cursor = ui_ic_chat_message->textCursor();
  const int start = cursor.selectionStart();
  const int end = cursor.selectionEnd();

  cursor.beginEditBlock();
  cursor.setPosition(start);
  cursor.insertText(markdown_start);
  cursor.setPosition(end + markdown_start.size());
  cursor.insertText(markdown_end);
  cursor.endEditBlock();
  ui_ic_chat_message->setTextCursor(cursor);
  ui_text_color->setCurrentIndex(0);
  focus_ic_input();
}

void spritechat::Courtroom::on_music_slider_moved(int p_value)
{
  music_player->setVolume(p_value); // Set volume on music layer
  focus_ic_input();
}

void spritechat::Courtroom::on_sfx_slider_moved(int p_value)
{
  sfx_player->setVolume(p_value);
  // Set the ambience and other misc. music layers
  ambient_player->setVolume(p_value);
  objection_player->setVolume(p_value);
  focus_ic_input();
}

void spritechat::Courtroom::on_blip_slider_moved(int p_value)
{
  blip_player->setVolume(p_value);
  focus_ic_input();
}

void spritechat::Courtroom::on_log_limit_changed(int value)
{
  log_maximum_blocks = value;
}

void spritechat::Courtroom::on_pair_offset_changed(int value)
{
  char_offset = value;
}

void spritechat::Courtroom::on_pair_vert_offset_changed(int value)
{
  char_vert_offset = -value;
}

void spritechat::Courtroom::on_witness_testimony_clicked()
{
  theory::SplashPacket packet;
  packet.type = theory::SplashType::WitnessTestimony;
  transport.shipPacket(packet);

  focus_ic_input();
}

void spritechat::Courtroom::on_cross_examination_clicked()
{
  theory::SplashPacket packet;
  packet.type = theory::SplashType::CrossExamination;
  transport.shipPacket(packet);

  focus_ic_input();
}

void spritechat::Courtroom::on_not_guilty_clicked()
{
  theory::SplashPacket packet;
  packet.type = theory::SplashType::NotGuilty;
  transport.shipPacket(packet);

  focus_ic_input();
}

void spritechat::Courtroom::on_guilty_clicked()
{
  theory::SplashPacket packet;
  packet.type = theory::SplashType::Guilty;
  transport.shipPacket(packet);

  focus_ic_input();
}

void spritechat::Courtroom::on_change_character_clicked()
{
  sfx_player->setMuted(true);
  blip_player->setMuted(true);

  set_char_select();

  ui_char_select_background->show();
}

void spritechat::Courtroom::on_reload_theme_clicked()
{
  set_courtroom_size();
  set_widgets();
  update_character(m_character);
  enter_courtroom();
  if (Options::getInstance().customChatboxEnabled())
  {
    gen_char_rgb_list(ao_app->get_chat(m_character.toString()));
  }

  // to update status on the background
  set_background(current_background, true);
}

void spritechat::Courtroom::on_spectator_clicked()
{
  char_clicked(theory::NoCharacterId);
}

void spritechat::Courtroom::on_call_mod_clicked()
{
  auto maybe_reason = call_moderator_support();
  if (maybe_reason)
  {
    theory::ModCallPacket packet;
    packet.reason = maybe_reason.value();
    transport.shipPacket(packet);
  }

  focus_ic_input();
}

void spritechat::Courtroom::on_settings_clicked()
{
  ao_app->call_settings_menu();
}

void spritechat::Courtroom::on_additive_clicked()
{
  if (ui_additive->isChecked())
  {
    ui_ic_chat_message->moveCursor(QTextCursor::Start); // move cursor to the start of the message
    ui_ic_chat_message->insertPlainText(" ");           // preface the message by whitespace
    ui_ic_chat_message->moveCursor(QTextCursor::End);   // move cursor to the end of the message
                                                        // without selecting anything
  }

  focus_ic_input();
}

void spritechat::Courtroom::focus_ic_input()
{
  ui_ic_chat_message->setFocus();
}

void spritechat::Courtroom::regenerate_ic_chatlog()
{
  ui_ic_chatlog->clear();
  last_ic_message = "";
  for (const ChatLogPiece &item : std::as_const(ic_chatlog_history))
  {
    append_ic_text(item.message, item.character_name, item.character, item.action, item.color, item.local_player, item.timestamp.toLocalTime());
  }
}

void spritechat::Courtroom::on_evidence_button_clicked()
{
  if (ui_evidence_current->isHidden())
  {
    ui_evidence_current->closeOverlay();
    ui_evidence_current->show();
  }
  else
  {
    ui_evidence_current->hide();
  }
}

void spritechat::Courtroom::on_evidence_context_menu_requested(const QPoint &pos)
{
  QMenu *menu = new QMenu(this);
  menu->setAttribute(Qt::WA_DeleteOnClose, true);
  menu->addAction(QString("Open base evidence folder"), this, [=] {
    QString p_path = get_base_path() + "evidence/";
    if (!dir_exists(p_path))
    {
      return;
    }

    QDesktopServices::openUrl(QUrl::fromLocalFile(p_path));
  });
  menu->popup(ui_evidence_button->mapToGlobal(pos));
}

void spritechat::Courtroom::on_switch_area_music_clicked()
{
  if (ui_area_list->isHidden())
  {
    ui_area_list->show();
    ui_music_list->hide();
    last_music_search = ui_music_search->text();
    ui_music_search->setText(last_area_search);
  }
  else
  {
    ui_area_list->hide();
    ui_music_list->show();
    last_area_search = ui_music_search->text();
    ui_music_search->setText(last_music_search);
  }

  on_music_search_edited(ui_music_search->text());
}

void spritechat::Courtroom::refresh_clock(Timer *timer)
{
  AOClockLabel *clock = ui_clock[timer->id()];
  clock->set(timer->state(), timer->remainingMs());
  clock->setVisible(timer->isVisible());
}

void spritechat::Courtroom::truncate_label_text(QWidget *p_widget, const QString &p_identifier)
{
  QString filename = "courtroom_design.ini";
  pos_size_type design_ini_result = ao_app->get_element_dimensions(p_identifier, filename);
  // Get the width of the element as defined by the current theme

  // Cast to make sure we're working with one of the two supported widget types
  QLabel *p_label = qobject_cast<QLabel *>(p_widget);
  QCheckBox *p_checkbox = qobject_cast<QCheckBox *>(p_widget);

  if (p_checkbox == nullptr && p_label == nullptr)
  { // i.e. the given p_widget isn't a QLabel or a QCheckBox
    zWarning(log::ui) << "Tried to truncate an unsupported widget:" << p_identifier;
    return;
  }

  // translate the text for the widget we're working with so we truncate the right string
  QString label_text_tr = QCoreApplication::translate(p_widget->metaObject()->className(), "%1").arg((p_label != nullptr ? p_label->text() : p_checkbox->text()));
  if (label_text_tr.endsWith("…") || label_text_tr.endsWith("…"))
  {
    zInfo(log::ui) << "Truncation aborted for label text" << label_text_tr << ", label text was already truncated!";
    return;
  }

  int checkbox_width = QApplication::style()->pixelMetric(QStyle::PM_IndicatorWidth) + QApplication::style()->pixelMetric(QStyle::PM_CheckBoxLabelSpacing);

  int label_theme_width = (p_label != nullptr ? design_ini_result.width : (design_ini_result.width - checkbox_width));
  int label_px_width = p_widget->fontMetrics().boundingRect(label_text_tr).width(); // pixel width of our translated text
  if (!p_widget->toolTip().startsWith(label_text_tr))                               // don't want to append this multiple times
  {
    p_widget->setToolTip(label_text_tr + "\n" + p_widget->toolTip());
  }

  // we can't do much with a 0-width widget, and there's no need to truncate if
  // the theme gives us enough space
  if (label_theme_width <= 0 || label_px_width < label_theme_width)
  {
    zDebug(log::ui) << "Truncation aborted for label text" << label_text_tr << "- either theme width <= 0 or label width < theme width.";
    return;
  }

  QString truncated_label = label_text_tr;
  int truncated_px_width = label_px_width;
  while (truncated_px_width > label_theme_width && truncated_label != "…")
  {
    truncated_label.chop(2);
    truncated_label.append("…");
    truncated_px_width = p_widget->fontMetrics().boundingRect(truncated_label).width();
  }

  if (truncated_label == "…")
  {
    // Safeguard against edge case where label text is shorter in px than '…',
    // causing an infinite loop. Additionally, having just an ellipse for a
    // label looks strange, so we don't set the new label.
    zWarning(log::ui) << "Potential infinite loop prevented: Label text " << label_text_tr << "truncated to '…', so truncation was aborted.";
    return;
  }

  if (p_label != nullptr)
  {
    p_label->setText(truncated_label);
  }
  else if (p_checkbox != nullptr)
  {
    p_checkbox->setText(truncated_label);
  }

  zDebug(log::ui) << "Truncated label text from" << label_text_tr << "at" << label_px_width << "px to" << truncated_label << "at" << truncated_px_width << "px";
}
