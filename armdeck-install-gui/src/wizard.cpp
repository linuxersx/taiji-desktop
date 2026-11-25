#include "wizard.h"
#include "installer_cli.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QDateTime>
#include <QEventLoop>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScroller>
#include <QScreen>
#include <QGuiApplication>
#include <QSpinBox>
#include <QStyle>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <SDL.h>

#include <cmath>
#include <cstdio>

namespace {

static QString humanBytes(qint64 bytes)
{
    if (bytes <= 0) return QStringLiteral("—");
    const double g = (double)bytes / (1024.0 * 1024.0 * 1024.0);
    if (g >= 1.0) return QStringLiteral("%1 GiB").arg(g, 0, 'f', g >= 10 ? 0 : 1);
    return QStringLiteral("%1 MiB").arg((double)bytes / (1024.0 * 1024.0), 0, 'f', 0);
}

static QString jsonString(const QJsonObject &o, const char *k)
{
    return o.value(QLatin1String(k)).toString();
}

static qint64 jsonInt(const QJsonObject &o, const char *k)
{
    return (qint64)o.value(QLatin1String(k)).toDouble();
}

static bool jsonBool(const QJsonObject &o, const char *k)
{
    return o.value(QLatin1String(k)).toBool();
}

static QString desktopValue(const QString &path, const char *key)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    const QString prefix = QString::fromLatin1(key) + QLatin1Char('=');
    QString fallback;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.startsWith(prefix))
            return line.mid(prefix.size());
        if (!fallback.size() && line.startsWith(QString::fromLatin1(key) + QStringLiteral("[zh_CN]=")))
            fallback = line.mid(QString::fromLatin1(key).size() + 9);
    }
    return fallback;
}

static QString stepText(const QString &id)
{
    if (id == "write-test") return QStringLiteral("写入测试");
    if (id == "partition") return QStringLiteral("创建分区");
    if (id == "format") return QStringLiteral("格式化分区");
    if (id == "copy-system") return QStringLiteral("复制系统镜像");
    if (id == "customize") return QStringLiteral("写入个性化配置");
    if (id == "verify") return QStringLiteral("校验安装结果");
    if (id == "clone-overlay") return QStringLiteral("复制 overlay");
    if (id == "copy-home") return QStringLiteral("复制 home");
    if (id == "seed-home") return QStringLiteral("初始化 home");
    return id;
}

} // namespace

Wizard::Wizard(QWidget *parent) : QMainWindow(parent)
{
    m_cli = new InstallerCli(this);
    connect(m_cli, &InstallerCli::event, this, [this](const QJsonObject &o) {
        const QString ev = jsonString(o, "event");
        if (ev == "step") {
            const QString id = jsonString(o, "id");
            const QString st = jsonString(o, "state");
            if (m_installStep) {
                m_installStep->setText(st == "start"
                    ? QStringLiteral("正在进行：%1").arg(stepText(id))
                    : QStringLiteral("已完成：%1").arg(stepText(id)));
            }
            if (id == "write-test" && st == "start") m_progress->setValue(5);
            else if (id == "partition" && st == "done") m_progress->setValue(20);
            else if (id == "format" && st == "done") m_progress->setValue(30);
            else if (id == "customize" && st == "start") m_progress->setValue(84);
            else if (id == "verify" && st == "done") m_progress->setValue(90);
        } else if (ev == "progress") {
            const int pct = o.value("percent").toInt();
            // Task mapping: copy-system occupies 30..80.
            m_progress->setValue(30 + (int)(pct * 0.50));
        } else if (ev == "backup") {
            m_backup = jsonString(o, "path");
        } else if (ev == "customize") {
            if (m_log) {
                m_log->appendPlainText(QStringLiteral("个性化：语言=%1 时区=%2 会话=%3 主机名=%4 自动登录=%5")
                    .arg(jsonString(o, "locale"), jsonString(o, "timezone"),
                         jsonString(o, "session"), jsonString(o, "hostname"),
                         jsonString(o, "autologin")));
            }
        } else if (ev == "done") {
            m_backup = jsonString(o, "backup");
            showDone(o);
        } else if (ev == "error") {
            showInstallError(o.value("code").toInt(), jsonString(o, "message"));
        }
    });
    connect(m_cli, &InstallerCli::logLine, this, [this](const QString &line) {
        if (m_log) m_log->appendPlainText(line);
    });
    connect(m_cli, &InstallerCli::finished, this, [this](int code, bool cancelled) {
        m_installing = false;
        if (m_retryPending) {
            m_retryPending = false;
            retryInstall();
            return;
        }
        if (m_done) return;
        if (cancelled) {
            if (m_cancelConfirm) m_cancelConfirm->hide();
            m_lastError = QStringLiteral("安装已取消");
            m_lastErrorCode = 0;
            if (m_installStep) m_installStep->setText(m_lastError);
            if (m_cancelBtn) m_cancelBtn->setEnabled(false);
            setPage(PageConfirm);
            notify(QStringLiteral("安装已取消"),
                QStringLiteral("安装器已终止，临时挂载由安装器清理。\n"
                               "需要继续时请重新输入 serial 开始安装。"));
            return;
        }
        if (code != 0) {
            if (m_errorShown && m_lastErrorCode == code) return;
            QString msg;
            switch (code) {
                case 2: msg = QStringLiteral("参数错误（GUI 逻辑问题）"); break;
                case 3: msg = QStringLiteral("预检失败：目标盘、工具或空间不满足"); break;
                case 4: msg = QStringLiteral("确认失败：确认串不匹配"); break;
                case 5: msg = QStringLiteral("写入失败，可尝试 --resume 继续"); break;
                case 6: msg = QStringLiteral("校验失败，建议重新安装"); break;
                default: msg = QStringLiteral("安装器退出码 %1").arg(code); break;
            }
            if (!m_lastError.isEmpty() && m_lastErrorCode == code) msg = m_lastError;
            showInstallError(code, msg);
        }
    });

    setWindowTitle(QStringLiteral("安装到内置存储"));

    QSize target(1280, 720);
    if (QScreen *screen = QGuiApplication::primaryScreen())
        target = screen->geometry().size();
    const QByteArray size_env = qgetenv("ARMDECK_INSTALL_GUI_SIZE");
    if (!size_env.isEmpty()) {
        int w = 0, h = 0;
        if (sscanf(size_env.constData(), "%dx%d", &w, &h) == 2 && w >= 320 && h >= 240)
            target = QSize(w, h);
    }
    if (qEnvironmentVariableIsSet("ARMDECK_INSTALL_GUI_WINDOWED") && size_env.isEmpty()) {
        if (target.width() > 1280) target.setWidth(1280);
        if (target.height() > 720) target.setHeight(720);
    }
    m_winW = target.width();
    m_winH = target.height();
    if (m_winH <= 360) m_uiScale = 0.65f;
    else if (m_winH <= 520) m_uiScale = 0.80f;
    else if (m_winH <= 700) m_uiScale = 1.00f;
    else if (m_winH <= 900) m_uiScale = 1.15f;
    else if (m_winH <= 1200) m_uiScale = 1.35f;
    else m_uiScale = 1.55f;
    m_compact = m_winH < 560;
    m_tiny = m_winH < 400;

    setMinimumSize(320, 240);
    buildUi();
    applyStyle();
    initGamepad();
    if (qEnvironmentVariableIsSet("ARMDECK_INSTALL_GUI_WINDOWED"))
        resize(target);
    else
        showFullScreen();
    loadDisks();
}

Wizard::~Wizard()
{
    if (m_pad) SDL_GameControllerClose((SDL_GameController *)m_pad);
    SDL_Quit();
}

int Wizard::px(int value) const
{
    int v = (int)((float)value * m_uiScale + 0.5f);
    return qMax(2, v);
}

QWidget *Wizard::scrollPageShell(QVBoxLayout **out)
{
    auto *area = new QScrollArea;
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    area->setStyleSheet(QStringLiteral(
        "QScrollArea { background: transparent; border: none; }"
        "QScrollArea > QWidget > QWidget { background: transparent; }"));
    auto *inner = new QWidget;
    auto *l = new QVBoxLayout(inner);
    l->setContentsMargins(0, px(2), 0, px(2));
    l->setSpacing(px(10));
    area->setWidget(inner);
    QScroller::grabGesture(area->viewport(), QScroller::TouchGesture);
    *out = l;
    return area;
}

void Wizard::buildUi()
{
    auto *central = new QWidget(this);
    setCentralWidget(central);
    auto *root = new QVBoxLayout(central);
    root->setContentsMargins(m_tiny ? 8 : px(36), m_tiny ? 6 : px(28),
                             m_tiny ? 8 : px(36), m_tiny ? 6 : px(24));
    root->setSpacing(m_tiny ? 5 : px(14));

    m_stepLabel = new QLabel(central);
    m_stepLabel->setObjectName("step");
    m_titleLabel = new QLabel(central);
    m_titleLabel->setObjectName("title");
    m_subLabel = new QLabel(central);
    m_subLabel->setObjectName("sub");
    m_subLabel->setWordWrap(true);
    m_subLabel->setVisible(!m_tiny);
    root->addWidget(m_stepLabel);
    root->addWidget(m_titleLabel);
    root->addWidget(m_subLabel);

    auto *line = new QFrame(central);
    line->setFrameShape(QFrame::HLine);
    line->setObjectName("line");
    root->addWidget(line);

    m_stack = new QStackedWidget(central);
    root->addWidget(m_stack, 1);

    buildDiskPage();
    buildProbePage();
    buildPersonalPage();
    buildSizesPage();
    buildConfirmPage();
    buildInstallPage();

    m_busyLabel = new QLabel(central);
    m_busyLabel->setObjectName("busy");
    m_busyLabel->hide();
    root->addWidget(m_busyLabel);

    auto *nav = new QHBoxLayout();
    m_backBtn = new QPushButton(QStringLiteral("返回"), central);
    m_nextBtn = new QPushButton(QStringLiteral("下一步"), central);
    m_nextBtn->setObjectName("primary");
    m_backBtn->setMinimumWidth(140);
    m_nextBtn->setMinimumWidth(180);
    nav->addWidget(m_backBtn);
    nav->addStretch(1);
    nav->addWidget(m_nextBtn);
    root->addLayout(nav);
    connect(m_backBtn, &QPushButton::clicked, this, [this] { /* handled */ });
    connect(m_nextBtn, &QPushButton::clicked, this, [this] {
        switch (m_page) {
            case PageDisk: probeTarget(); break;
            case PageProbe: setPage(PagePersonal); break;
            case PagePersonal: {
                const QString tz = m_tzBox->currentData().toString();
                const QString typed = m_tzBox->currentText().trimmed();
                if (tz.isEmpty() && typed != QStringLiteral("保持镜像默认")
                    && !QFileInfo::exists(QStringLiteral("/usr/share/zoneinfo/") + typed)) {
                    notify(QStringLiteral("时区无效"),
                        QStringLiteral("找不到时区 %1，请从列表中选择或输入有效的 zoneinfo 名称。").arg(typed));
                    return;
                }
                const QString host = m_hostnameEdit->text().trimmed();
                if (!host.isEmpty()) {
                    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?$"));
                    if (!re.match(host).hasMatch()) {
                        notify(QStringLiteral("主机名无效"),
                            QStringLiteral("主机名只能包含字母、数字和连字符，长度 1–63，且不能以连字符开头或结尾。"));
                        return;
                    }
                }
                setPage(PageSizes);
                break;
            }
            case PageSizes: setPage(PageConfirm); break;
            case PageConfirm: startInstall(); break;
            default: break;
        }
    });
    m_backBtn->disconnect();
    connect(m_backBtn, &QPushButton::clicked, this, [this] {
        if (m_page == PageDisk) { close(); return; }
        if (m_page == PageInstall) {
            if (m_installing) showCancelConfirm();
            else setPage(PageConfirm);
            return;
        }
        setPage(m_page - 1);
    });
    buildOverlay(central);
    setPage(PageDisk);
}

void Wizard::buildOverlay(QWidget *parent)
{
    m_overlay = new QWidget(parent);
    m_overlay->setObjectName("overlay");
    m_overlay->setAttribute(Qt::WA_StyledBackground, true);
    m_overlay->hide();

    auto *outer = new QVBoxLayout(m_overlay);
    outer->addStretch(1);
    auto *center = new QHBoxLayout();
    center->addStretch(1);
    auto *card = new QFrame(m_overlay);
    card->setObjectName("overlayCard");
    int avail = qMax(240, m_winW - px(32));
    card->setMinimumWidth(qMin(560, avail));
    card->setMaximumWidth(qMin(860, avail));
    auto *cl = new QVBoxLayout(card);
    cl->setContentsMargins(px(30), px(24), px(30), px(22));
    cl->setSpacing(px(16));
    m_overlayTitle = new QLabel(card);
    m_overlayTitle->setObjectName("overlayTitle");
    m_overlayText = new QLabel(card);
    m_overlayText->setWordWrap(true);
    m_overlayText->setTextFormat(Qt::RichText);
    m_overlayButtons = new QHBoxLayout();
    m_overlayButtons->addStretch(1);
    cl->addWidget(m_overlayTitle);
    cl->addWidget(m_overlayText);
    cl->addLayout(m_overlayButtons);
    center->addWidget(card);
    center->addStretch(1);
    outer->addLayout(center);
    outer->addStretch(1);
}

void Wizard::layoutOverlay()
{
    if (!m_overlay) return;
    QWidget *host = m_overlay->parentWidget();
    if (host) m_overlay->setGeometry(host->rect());
}

void Wizard::resizeEvent(QResizeEvent *e)
{
    QMainWindow::resizeEvent(e);
    layoutOverlay();
}

bool Wizard::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_overlay && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if (ke->key() == Qt::Key_Escape && m_activeLoop) {
            m_activeLoop->quit();
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void Wizard::notify(const QString &title, const QString &text)
{
    choose(title, text, {QStringLiteral("确定")}, 0);
}

int Wizard::choose(const QString &title, const QString &text,
                   const QStringList &labels, int acceptIndex)
{
    if (!m_overlay) return acceptIndex;
    m_overlayTitle->setText(title);
    m_overlayText->setText(text);

    QList<QPushButton *> buttons;
    while (QLayoutItem *item = m_overlayButtons->takeAt(0)) {
        if (QWidget *w = item->widget()) w->deleteLater();
        delete item;
    }
    m_overlayButtons->addStretch(1);
    QEventLoop loop;
    int result = -1;
    for (int i = 0; i < labels.size(); ++i) {
        auto *b = new QPushButton(labels.at(i), m_overlay);
        if (i == acceptIndex) b->setDefault(true);
        connect(b, &QPushButton::clicked, this, [&loop, &result, i] {
            result = i;
            loop.quit();
        });
        m_overlayButtons->addWidget(b);
        buttons.append(b);
    }
    layoutOverlay();
    m_overlay->raise();
    m_overlay->show();
    if (buttons.size() > acceptIndex && acceptIndex >= 0)
        buttons.at(acceptIndex)->setFocus();
    m_overlay->installEventFilter(this);
    m_activeLoop = &loop;
    loop.exec();
    m_activeLoop = nullptr;
    m_overlay->removeEventFilter(this);
    m_overlay->hide();
    for (QPushButton *b : buttons) b->deleteLater();
    return result;
}

static QWidget *pageShell(QVBoxLayout **out)
{
    auto *w = new QWidget();
    auto *l = new QVBoxLayout(w);
    l->setContentsMargins(0, 8, 0, 8);
    l->setSpacing(12);
    *out = l;
    return w;
}

void Wizard::buildDiskPage()
{
    QVBoxLayout *v = nullptr;
    QWidget *p = pageShell(&v);
    auto *row = new QHBoxLayout();
    auto *section = new QLabel(QStringLiteral("检测到的内部存储"), p);
    section->setObjectName("section");
    auto *refresh = new QPushButton(QStringLiteral("刷新"), p);
    row->addWidget(section);
    row->addStretch(1);
    row->addWidget(refresh);
    v->addLayout(row);
    v->addStretch(1);
    m_diskCard = new QFrame(p);
    m_diskCard->setObjectName("diskCard");
    auto *card_layout = new QVBoxLayout(m_diskCard);
    card_layout->setContentsMargins(px(18), px(14), px(18), px(14));
    m_diskCardLabel = new QLabel(m_diskCard);
    m_diskCardLabel->setWordWrap(true);
    m_diskCardLabel->setTextFormat(Qt::PlainText);
    card_layout->addWidget(m_diskCardLabel);
    int card_min = qMin(px(820), qMax(px(260), m_winW - px(96)));
    m_diskCard->setMinimumWidth(card_min);
    m_diskCard->setMaximumWidth(px(820));
    v->addWidget(m_diskCard, 0, Qt::AlignHCenter);
    m_diskHint = new QLabel(p);
    m_diskHint->setObjectName("hint");
    m_diskHint->setWordWrap(true);
    m_diskHint->setAlignment(Qt::AlignHCenter);
    m_diskHint->setVisible(!m_tiny);
    v->addWidget(m_diskHint);
    v->addStretch(1);
    m_stack->addWidget(p);
    connect(refresh, &QPushButton::clicked, this, [this] { loadDisks(); });
}

void Wizard::buildProbePage()
{
    QVBoxLayout *v = nullptr;
    QWidget *p = scrollPageShell(&v);
    m_probeSummary = new QLabel(p);
    m_probeSummary->setWordWrap(true);
    m_probeSummary->setTextFormat(Qt::RichText);
    m_probeWarn = new QLabel(p);
    m_probeWarn->setWordWrap(true);
    m_probeWarn->setObjectName("warn");
    v->addWidget(m_probeSummary);
    v->addWidget(m_probeWarn);
    v->addStretch(1);
    m_stack->addWidget(p);
}

void Wizard::buildPersonalPage()
{
    QVBoxLayout *v = nullptr;
    QWidget *p = scrollPageShell(&v);
    auto *form = new QFormLayout();
    form->setSpacing(12);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    m_localeBox = new QComboBox(p);
    m_localeBox->addItem(QStringLiteral("保持镜像默认"), QString());
    m_localeBox->addItem(QStringLiteral("中文（zh_CN.UTF-8）"), QStringLiteral("zh_CN.UTF-8"));
    m_localeBox->addItem(QStringLiteral("English（en_US.UTF-8）"), QStringLiteral("en_US.UTF-8"));
    form->addRow(QStringLiteral("系统语言"), m_localeBox);

    m_tzBox = new QComboBox(p);
    m_tzBox->setEditable(true);
    m_tzBox->setInsertPolicy(QComboBox::NoInsert);
    m_tzBox->addItem(QStringLiteral("保持镜像默认"), QString());
    QFile zt(QStringLiteral("/usr/share/zoneinfo/zone.tab"));
    if (zt.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!zt.atEnd()) {
            const QString line = QString::fromUtf8(zt.readLine()).trimmed();
            if (line.isEmpty() || line.startsWith('#')) continue;
            const QStringList cols = line.split('\t');
            if (cols.size() < 3) continue;
            const QString tz = cols.at(2).trimmed();
            if (tz.isEmpty()) continue;
            QString label = tz;
            if (cols.size() >= 4 && !cols.at(3).trimmed().isEmpty())
                label += QStringLiteral("  ·  ") + cols.at(3).trimmed();
            m_tzBox->addItem(label, tz);
        }
    }
    if (auto *c = m_tzBox->completer()) {
        c->setCaseSensitivity(Qt::CaseInsensitive);
        c->setFilterMode(Qt::MatchContains);
    }
    form->addRow(QStringLiteral("时区"), m_tzBox);

    m_sessionBox = new QComboBox(p);
    m_sessionBox->addItem(QStringLiteral("保持镜像默认"), QString());
    QDir sd(QStringLiteral("/usr/share/wayland-sessions"));
    for (const QString &f : sd.entryList({QStringLiteral("*.desktop")}, QDir::Files, QDir::Name)) {
        const QString path = sd.filePath(f);
        QString name = desktopValue(path, "Name");
        if (name.isEmpty()) name = f;
        m_sessionBox->addItem(QStringLiteral("%1  (%2)").arg(name, f), f);
    }
    form->addRow(QStringLiteral("默认会话"), m_sessionBox);

    m_hostnameEdit = new QLineEdit(p);
    m_hostnameEdit->setPlaceholderText(QStringLiteral("留空保持镜像默认"));
    m_hostnameEdit->setMaxLength(63);
    form->addRow(QStringLiteral("主机名"), m_hostnameEdit);

    m_autologinBox = new QCheckBox(QStringLiteral("自动登录 armdeck 用户（需要默认会话）"), p);
    form->addRow(QString(), m_autologinBox);

    auto *note = new QLabel(QStringLiteral(
        "全部保持默认时，安装器不会写任何个性化文件，ARMDECKSYS 原样复制。\n"
        "系统语言只影响系统 locale；太极自己的界面语言在太极设置里切换。"), p);
    note->setObjectName("hint");
    note->setWordWrap(true);
    v->addLayout(form);
    v->addWidget(note);
    v->addStretch(1);
    m_stack->addWidget(p);
}

void Wizard::buildSizesPage()
{
    QVBoxLayout *v = nullptr;
    QWidget *p = scrollPageShell(&v);
    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(18);
    grid->setVerticalSpacing(10);
    grid->addWidget(new QLabel(QStringLiteral("ESP 分区"), p), 0, 0);
    grid->addWidget(new QLabel(QStringLiteral("ARMDECK 分区"), p), 0, 1);
    grid->addWidget(new QLabel(QStringLiteral("DATA 分区"), p), 0, 2);
    m_espSpin = new QSpinBox(p);
    m_espSpin->setRange(128, 8192);
    m_espSpin->setSuffix(QStringLiteral(" MiB"));
    m_espSpin->setValue(512);
    m_sysSpin = new QSpinBox(p);
    m_sysSpin->setRange(1, 256);
    m_sysSpin->setSuffix(QStringLiteral(" GiB"));
    m_sysSpin->setValue(3);
    m_dataSpin = new QSpinBox(p);
    m_dataSpin->setRange(4, 2048);
    m_dataSpin->setSuffix(QStringLiteral(" GiB"));
    m_dataSpin->setValue(16);
    grid->addWidget(m_espSpin, 1, 0);
    grid->addWidget(m_sysSpin, 1, 1);
    grid->addWidget(m_dataSpin, 1, 2);
    v->addLayout(grid);
    m_sizeInfo = new QLabel(p);
    m_sizeInfo->setObjectName("hint");
    m_sizeInfo->setWordWrap(true);
    v->addWidget(m_sizeInfo);
    m_partTable = new QTableWidget(p);
    m_partTable->setColumnCount(4);
    m_partTable->setHorizontalHeaderLabels({QStringLiteral("分区号"), QStringLiteral("名称"),
                                            QStringLiteral("类型"), QStringLiteral("范围")});
    m_partTable->horizontalHeader()->setStretchLastSection(true);
    m_partTable->verticalHeader()->hide();
    m_partTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_partTable->setSelectionMode(QAbstractItemView::NoSelection);
    m_partTable->setMinimumHeight(px(140));
    m_partTable->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_partTable->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_partTable->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    v->addWidget(m_partTable, 1);
    m_stack->addWidget(p);

    m_planTimer = new QTimer(this);
    m_planTimer->setSingleShot(true);
    m_planTimer->setInterval(300);
    connect(m_planTimer, &QTimer::timeout, this, [this] { refreshPlan(); });
    for (QSpinBox *sp : {m_espSpin, m_sysSpin, m_dataSpin})
        connect(sp, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) {
            if (m_page == PageSizes) {
                m_planOk = false;
                updateNav();
                m_planTimer->start();
            }
        });
}

void Wizard::buildConfirmPage()
{
    QVBoxLayout *v = nullptr;
    QWidget *p = scrollPageShell(&v);
    m_confirmSummary = new QLabel(p);
    m_confirmSummary->setWordWrap(true);
    m_confirmSummary->setTextFormat(Qt::RichText);
    v->addWidget(m_confirmSummary);
    auto *warn = new QLabel(QStringLiteral(
        "将清空 userdata 之后的空间并创建 ARMDECK 分区。\n"
        "安装器会对 userdata 保留区做写入测试；不能保证原有数据完整，请先备份。\n"
        "此操作不可撤销。"), p);
    warn->setObjectName("danger");
    warn->setWordWrap(true);
    v->addWidget(warn);
    auto *row = new QHBoxLayout();
    row->addWidget(new QLabel(QStringLiteral("输入目标盘 serial 或 ERASE 继续："), p));
    m_confirmEdit = new QLineEdit(p);
    m_confirmEdit->setPlaceholderText(QStringLiteral("serial"));
    row->addWidget(m_confirmEdit, 1);
    v->addLayout(row);
    m_confirmHint = new QLabel(p);
    m_confirmHint->setObjectName("hint");
    v->addWidget(m_confirmHint);
    v->addStretch(1);
    m_stack->addWidget(p);
    connect(m_confirmEdit, &QLineEdit::textChanged, this, [this](const QString &) { updateNav(); });
}

void Wizard::buildInstallPage()
{
    QVBoxLayout *v = nullptr;
    QWidget *p = pageShell(&v);
    m_progress = new QProgressBar(p);
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    m_progress->setTextVisible(true);
    v->addWidget(m_progress);
    m_installStep = new QLabel(QStringLiteral("准备安装…"), p);
    m_installStep->setObjectName("hint");
    v->addWidget(m_installStep);
    m_log = new QPlainTextEdit(p);
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(300);

    m_outputStack = new QStackedWidget(p);
    m_outputStack->addWidget(m_log);
    v->addWidget(m_outputStack, 1);

    m_cancelConfirm = new QWidget(p);
    auto *confirmRow = new QHBoxLayout(m_cancelConfirm);
    confirmRow->setContentsMargins(0, 0, 0, 0);
    auto *confirmText = new QLabel(QStringLiteral(
        "取消会终止安装器并清理临时挂载，确定吗？"), m_cancelConfirm);
    confirmText->setObjectName("danger");
    confirmText->setWordWrap(true);
    confirmRow->addWidget(confirmText, 1);
    m_cancelYesBtn = new QPushButton(QStringLiteral("取消安装  (A / Enter)"), m_cancelConfirm);
    m_cancelNoBtn = new QPushButton(QStringLiteral("继续安装  (B / Esc)"), m_cancelConfirm);
    confirmRow->addWidget(m_cancelYesBtn);
    confirmRow->addWidget(m_cancelNoBtn);
    m_cancelConfirm->hide();
    v->addWidget(m_cancelConfirm);

    auto *row = new QHBoxLayout();
    row->addStretch(1);
    m_cancelBtn = new QPushButton(QStringLiteral("取消安装  (B / Esc)"), p);
    row->addWidget(m_cancelBtn);
    v->addLayout(row);

    m_donePanel = new QWidget(p);
    auto *dl = new QVBoxLayout(m_donePanel);
    dl->setContentsMargins(0, 0, 0, 0);
    m_doneLabel = new QLabel(m_donePanel);
    m_doneLabel->setWordWrap(true);
    m_doneLabel->setTextFormat(Qt::RichText);
    dl->addWidget(m_doneLabel);
    auto *dorow = new QHBoxLayout();
    auto *reboot = new QPushButton(QStringLiteral("立即重启"), m_donePanel);
    auto *later = new QPushButton(QStringLiteral("稍后"), m_donePanel);
    dorow->addWidget(reboot);
    dorow->addWidget(later);
    dorow->addStretch(1);
    dl->addLayout(dorow);
    dl->addStretch(1);
    m_outputStack->addWidget(m_donePanel);
    m_outputStack->setCurrentWidget(m_log);

    m_stack->addWidget(p);
    connect(m_cancelBtn, &QPushButton::clicked, this, [this] { showCancelConfirm(); });
    connect(m_cancelNoBtn, &QPushButton::clicked, this, [this] {
        m_cancelConfirm->hide();
        if (m_cancelBtn) m_cancelBtn->show();
    });
    connect(m_cancelYesBtn, &QPushButton::clicked, this, [this] { doCancelInstall(); });
    connect(reboot, &QPushButton::clicked, this, [this] { rebootNow(); });
    connect(later, &QPushButton::clicked, this, [this] { close(); });
}

void Wizard::applyStyle()
{
    int base = qMax(11, qRound(18.0f * m_uiScale));
    int step = qMax(10, qRound(15.0f * m_uiScale));
    int title = qMax(24, qRound(40.0f * m_uiScale));
    int sub = qMax(11, qRound(17.0f * m_uiScale));
    int hint = qMax(10, qRound(15.0f * m_uiScale));
    int warn = qMax(10, qRound(16.0f * m_uiScale));
    int busy = qMax(10, qRound(15.0f * m_uiScale));
    int overlay_title = qMax(16, qRound(26.0f * m_uiScale));
    int pad = qMax(4, qRound(8.0f * m_uiScale));
    int item = qMax(3, qRound(10.0f * m_uiScale));
    int btn_v = qMax(6, qRound(10.0f * m_uiScale));
    int btn_h = qMax(8, qRound(18.0f * m_uiScale));
    int radius = qMax(6, qRound(10.0f * m_uiScale));
    int progress = qMax(16, qRound(26.0f * m_uiScale));
    int scroll = qMax(4, qRound(6.0f * m_uiScale));

    QString style = QStringLiteral(R"(
        QWidget { background: #0f1117; color: #e8eaf2; font-size: %BASE%px; }
        QLabel#step { color: #7f879c; font-size: %STEP%px; }
        QLabel#title { font-size: %TITLE%px; font-weight: 700; }
        QLabel#sub { color: #9aa2b8; font-size: %SUB%px; }
        QLabel#hint { color: #8f97ad; font-size: %HINT%px; }
        QLabel#section { color: #9aa2b8; font-size: %SUB%px; }
        QLabel#warn { color: #f2c94c; font-size: %WARN%px; }
        QLabel#danger { color: #ff6b6b; font-size: %WARN%px; }
        QLabel#busy { color: #7fd1ff; font-size: %BUSY%px; }
        QFrame#line { color: #2a2f3d; }
        QFrame#diskCard { background: #171a24; border: 2px solid #6ea2ff;
                          border-radius: 10px; }
        QFrame#diskCardEmpty { background: #171a24; border: 1px solid #2a2f3d;
                               border-radius: 10px; }
        QFrame#diskCard QLabel, QFrame#diskCardEmpty QLabel { background: transparent; }
        QSpinBox { padding-left: %PAD%px; padding-right: %SPINR%px; }
        QSpinBox QLineEdit { background: transparent; border: none; padding: 0 2px 0 %PAD%px; }
        QListWidget, QTableWidget, QPlainTextEdit, QLineEdit, QComboBox, QSpinBox {
            background: #171a24; border: 1px solid #2a2f3d; border-radius: %RADIUS%px;
            padding: %PAD%px; selection-background-color: #2d4a7a;
        }
        QListWidget::item { padding: %ITEM%px; border-bottom: 1px solid #20242f; }
        QListWidget::item:selected { background: #223b63; border-radius: 8px; }
        QListWidget::item:disabled { color: #5b6274; }
        QPushButton { background: #232839; border: 1px solid #343b4f; border-radius: %RADIUS%px;
                      padding: %BTNV%px %BTNH%px; }
        QPushButton:hover { background: #2c3247; }
        QPushButton:disabled { color: #5b6274; background: #171a24; }
        QPushButton#primary { background: #2d4a7a; border-color: #4a8cff; }
        QPushButton#primary:hover { background: #365b93; }
        QPushButton#primary:disabled { background: #171a24; border-color: #2a2f3d; }
        QProgressBar { border: 1px solid #2a2f3d; border-radius: 8px; text-align: center;
                       background: #171a24; height: %PROG%px; }
        QProgressBar::chunk { background: #4a8cff; border-radius: 7px; }
        QCheckBox { spacing: %PAD%px; }
        QScrollBar:vertical { background: transparent; width: %SCROLL%px; margin: 0; }
        QScrollBar::handle:vertical { background: #343b4f; border-radius: %SCROLLR%px;
                                      min-height: 24px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
        QWidget#overlay { background: rgba(0, 0, 0, 170); }
        QFrame#overlayCard { background: #171a24; border: 1px solid #343b4f; border-radius: 14px; }
        QLabel#overlayTitle { font-size: %OVTITLE%px; font-weight: 700; }
        QComboBox QAbstractItemView { background: #171a24; selection-background-color: #2d4a7a; }
    )");
    const struct { const char *key; int value; } values[] = {
        {"%BASE%", base}, {"%STEP%", step}, {"%TITLE%", title},
        {"%SUB%", sub}, {"%HINT%", hint}, {"%WARN%", warn},
        {"%BUSY%", busy}, {"%OVTITLE%", overlay_title},
        {"%PAD%", pad}, {"%ITEM%", item}, {"%BTNV%", btn_v},
        {"%BTNH%", btn_h}, {"%RADIUS%", radius}, {"%PROG%", progress},
        {"%SCROLL%", scroll}, {"%SCROLLR%", qMax(2, scroll / 2)},
        {"%SPINR%", qMax(20, qRound(26.0f * m_uiScale))},
    };
    for (const auto &v : values)
        style.replace(QString::fromLatin1(v.key), QString::number(v.value));
    setStyleSheet(style);
}

void Wizard::setPage(int page)
{
    if (page < 0) page = 0;
    if (page >= PageCount) page = PageCount - 1;
    m_page = page;
    m_stack->setCurrentIndex(page);
    updateHeader();
    updateNav();
    if (page == PageSizes) {
        m_planOk = false;
        updateNav();
        if (m_planTimer) m_planTimer->start(50);
    } else if (page == PageConfirm) {
        // build summary each time
        const QJsonObject t = m_probe.value("target").toObject();
        QString parts;
        const QJsonArray arr = m_plan.value("partitions").toArray();
        for (const QJsonValue &v : arr) {
            const QJsonObject o = v.toObject();
            parts += QStringLiteral("p%1  %2  (%3)<br>")
                .arg(o.value("number").toInt())
                .arg(jsonString(o, "name"), jsonString(o, "type"));
        }
        QString person = QStringLiteral("全部保持镜像默认");
        const QStringList pa = personalArgs();
        if (!pa.isEmpty()) {
            QStringList pretty;
            for (int i = 0; i + 1 < pa.size(); i += 2)
                pretty << QStringLiteral("%1 %2").arg(pa.at(i).mid(2), pa.at(i + 1));
            if (pa.contains("--autologin")) pretty << QStringLiteral("自动登录");
            person = pretty.join(QStringLiteral("<br>"));
        }
        const bool removable = m_selected >= 0 && m_selected < m_disks.size()
                               && m_disks[m_selected].removable;
        m_confirmSummary->setText(QStringLiteral(
            "<b>目标盘</b>&nbsp;&nbsp;%1&nbsp;&nbsp;%2%7<br>"
            "<b>serial</b>&nbsp;&nbsp;%3<br>"
            "<b>容量</b>&nbsp;&nbsp;%4<br><br>"
            "<b>将创建的分区</b><br>%5<br>"
            "<b>个性化</b><br>%6")
            .arg(jsonString(t, "path"), jsonString(t, "model"),
                 m_serial.toHtmlEscaped(), humanBytes(jsonInt(t, "size_bytes")),
                 parts, person,
                 removable ? QStringLiteral("&nbsp;&nbsp;<b>（可移除介质）</b>") : QString()));
        m_confirmEdit->clear();
        m_confirmHint->setText(QStringLiteral("提示：也可输入 ERASE"));
    } else if (page == PageInstall) {
        resetInstallUi();
    }
}

void Wizard::updateHeader()
{
    static const char *titles[] = {"内部存储", "确认目标盘", "个性化设置", "分区大小", "危险确认", "安装到内置存储"};
    static const char *subs[] = {
        "将安装到检测到的内部存储；请确认目标盘正确。",
        "检查型号、序列号、SD 来源和系统镜像。",
        "所有选项都可以保持镜像默认；全部默认时安装器不会写任何个性化文件。",
        "默认 512 MiB / 3 GiB / 16 GiB；分区号以 plan 返回值为准。",
        "请确认目标盘；此操作会清空 userdata 之后的空间。",
        "安装期间不要断电或拔出 SD 卡。",
    };
    int i = qBound(0, m_page, (int)PageCount - 1);
    m_stepLabel->setText(QStringLiteral("第 %1 / 6 步").arg(i + 1));
    m_titleLabel->setText(QString::fromUtf8(titles[i]));
    m_subLabel->setText(QString::fromUtf8(subs[i]));
}

void Wizard::updateNav()
{
    const bool install = m_page == PageInstall;
    const char *confirm_key = "A";
    const char *back_key = "B";
    if (m_padFamily == PadFamily::PlayStation) {
        confirm_key = "×";
        back_key = "○";
    } else if (m_padFamily == PadFamily::Switch) {
        confirm_key = "B";
        back_key = "A";
    }
    const QString confirm = QString::fromUtf8(confirm_key);
    const QString back = QString::fromUtf8(back_key);

    m_backBtn->setText(QStringLiteral("返回  (%1 / Esc)").arg(back));
    m_nextBtn->setText(m_page == PageConfirm
        ? QStringLiteral("开始安装  (%1 / Enter)").arg(confirm)
        : QStringLiteral("下一步  (%1 / Enter)").arg(confirm));
    if (m_cancelBtn)
        m_cancelBtn->setText(QStringLiteral("取消安装  (%1 / Esc)").arg(back));
    if (m_cancelYesBtn)
        m_cancelYesBtn->setText(QStringLiteral("取消安装  (%1 / Enter)").arg(confirm));
    if (m_cancelNoBtn)
        m_cancelNoBtn->setText(QStringLiteral("继续安装  (%1 / Esc)").arg(back));

    m_backBtn->setVisible(!install);
    m_nextBtn->setVisible(!install);
    m_nextBtn->setEnabled(!m_busy && !m_installing);
    m_backBtn->setEnabled(!m_busy || install);
    if (install) return;

    switch (m_page) {
        case PageDisk:
            m_nextBtn->setEnabled(!m_busy && m_selected >= 0 && targetUsable(m_disks[m_selected]));
            break;
        case PageProbe:
            m_nextBtn->setEnabled(!m_busy && !jsonString(m_probe, "missing_tools").size()
                                 && !jsonBool(m_probe, "installed")
                                 && !m_probe.value("sd").toObject().isEmpty());
            break;
        case PagePersonal:
            break;
        case PageSizes:
            m_nextBtn->setEnabled(!m_busy && m_planOk);
            break;
        case PageConfirm: {
            const QString want = m_serial.isEmpty() ? QString() : m_serial;
            const QString text = m_confirmEdit ? m_confirmEdit->text().trimmed() : QString();
            m_nextBtn->setEnabled(!m_busy && !text.isEmpty()
                                  && (text == want || text == QStringLiteral("ERASE")));
            break;
        }
        default: break;
    }
}

void Wizard::setBusy(bool busy, const QString &text)
{
    m_busy = busy;
    if (m_busyLabel) {
        m_busyLabel->setText(text);
        m_busyLabel->setVisible(busy);
    }
    updateNav();
    QApplication::processEvents();
}

void Wizard::loadDisks()
{
    if (m_busy) return;
    setBusy(true, QStringLiteral("正在读取磁盘列表…"));
    QJsonObject out;
    QString err;
    if (!m_cli->runJson({QStringLiteral("disks"), QStringLiteral("--json")}, &out, &err, 30000)) {
        setBusy(false);
        notify(QStringLiteral("读取磁盘失败"), err.toHtmlEscaped());
        return;
    }
    m_disks.clear();
    m_selected = -1;
    const QJsonArray arr = out.value("disks").toArray();
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        DiskInfo d;
        d.path = jsonString(o, "path");
        d.bus = jsonString(o, "bus");
        d.model = jsonString(o, "model");
        d.serial = jsonString(o, "serial");
        d.userdata = jsonString(o, "userdata");
        d.warnings = jsonString(o, "warnings");
        d.size = jsonInt(o, "size_bytes");
        d.removable = jsonBool(o, "removable");
        d.mounted = jsonBool(o, "mounted");
        d.isRoot = jsonBool(o, "is_root");
        d.hasUserdata = jsonBool(o, "has_userdata");
        d.installed = jsonBool(o, "installed");
        d.recommended = jsonBool(o, "recommended");
        m_disks.push_back(d);
    }
    int chosen = -1;
    /* Exactly one internal storage is the normal case: show it directly. */
    for (int i = 0; i < m_disks.size(); ++i) {
        const DiskInfo &d = m_disks[i];
        if (!d.removable && d.hasUserdata && targetUsable(d)) { chosen = i; break; }
    }
    if (chosen < 0) {
        for (int i = 0; i < m_disks.size(); ++i) {
            const DiskInfo &d = m_disks[i];
            if (!d.removable && d.hasUserdata) { chosen = i; break; }
        }
    }

    if (chosen >= 0) {
        const DiskInfo &d = m_disks[chosen];
        QString label = QStringLiteral("%1  ·  %2  ·  %3\n%4  ·  serial %5")
            .arg(d.model.isEmpty() ? d.path : d.model, d.bus.isEmpty() ? QStringLiteral("disk") : d.bus,
                 humanBytes(d.size), d.path,
                 d.serial.isEmpty() ? QStringLiteral("—") : d.serial);
        if (!targetUsable(d))
            label += QStringLiteral("\n不可选：") + disabledReason(d);
        else if (d.recommended)
            label += QStringLiteral("\n推荐目标");
        m_diskCardLabel->setText(label);
        m_diskCard->setObjectName(targetUsable(d) ? "diskCard" : "diskCardEmpty");
        m_selected = targetUsable(d) ? chosen : -1;
    } else {
        m_diskCardLabel->setText(QStringLiteral(
            "没有找到内部存储。\n请连接带 userdata 的内部磁盘。"));
        m_diskCard->setObjectName("diskCardEmpty");
        m_selected = -1;
    }
    m_diskCard->style()->unpolish(m_diskCard);
    m_diskCard->style()->polish(m_diskCard);
    if (m_selected >= 0) {
        m_diskHint->setText(QStringLiteral(
            "会在 userdata 保留区做写入测试；原有数据可能损坏，请先备份。"));
        m_diskHint->setVisible(!m_tiny);
    } else {
        m_diskHint->hide();
    }
    setBusy(false);
    updateNav();
}

bool Wizard::targetUsable(const DiskInfo &d) const
{
    return !d.removable && d.hasUserdata && !d.isRoot && !d.mounted && !d.installed;
}

QString Wizard::disabledReason(const DiskInfo &d) const
{
    if (d.removable) return QStringLiteral("可移除介质");
    if (d.isRoot) return QStringLiteral("当前系统盘");
    if (d.mounted) return QStringLiteral("已挂载");
    if (!d.hasUserdata) return QStringLiteral("没有 userdata");
    if (d.installed) return QStringLiteral("已安装");
    return QStringLiteral("不可用");
}

QString Wizard::selectedTarget() const
{
    if (m_selected < 0 || m_selected >= m_disks.size()) return {};
    return m_disks[m_selected].path;
}

void Wizard::probeTarget()
{
    const QString target = selectedTarget();
    if (target.isEmpty()) return;
    setBusy(true, QStringLiteral("正在探测 %1…").arg(target));
    QJsonObject out;
    QString err;
    if (!m_cli->runJson({QStringLiteral("probe"), QStringLiteral("--target"), target,
                         QStringLiteral("--json")}, &out, &err)) {
        setBusy(false);
        notify(QStringLiteral("探测失败"), err.toHtmlEscaped());
        return;
    }
    m_probe = out;
    const QJsonObject t = out.value("target").toObject();
    m_serial = jsonString(t, "serial");
    const QJsonObject ud = out.value("userdata").toObject();
    const QJsonObject sd = out.value("sd").toObject();
    const QJsonObject sys = out.value("system_image").toObject();
    const QJsonObject boot = out.value("boot_source").toObject();
    const QJsonObject con = out.value("constraints").toObject();
    QString summary = QStringLiteral(
        "<b>目标</b>&nbsp;&nbsp;%1&nbsp;&nbsp;%2<br>"
        "<b>总线</b>&nbsp;&nbsp;%3&nbsp;&nbsp;&nbsp;&nbsp;<b>容量</b>&nbsp;&nbsp;%4<br>"
        "<b>serial</b>&nbsp;&nbsp;%5<br>"
        "<b>userdata</b>&nbsp;&nbsp;%6&nbsp;&nbsp;(%7)<br>"
        "<b>已安装</b>&nbsp;&nbsp;%8<br><br>")
        .arg(jsonString(t, "path"), jsonString(t, "model"), jsonString(t, "bus"),
             humanBytes(jsonInt(t, "size_bytes")), m_serial.toHtmlEscaped(),
             jsonString(ud, "path"), humanBytes(jsonInt(ud, "sectors") * 512),
             jsonBool(out, "installed") ? QStringLiteral("是") : QStringLiteral("否"));
    if (!sd.isEmpty())
        summary += QStringLiteral("<b>SD 来源</b>&nbsp;&nbsp;ESP %1&nbsp;&nbsp;系统 %2<br>")
            .arg(jsonString(sd, "esp"), jsonString(sd, "system"));
    else
        summary += QStringLiteral("<b>SD 来源</b>&nbsp;&nbsp;未检测到 ArmDeck SD<br>");
    summary += QStringLiteral("<b>系统镜像</b>&nbsp;&nbsp;%1&nbsp;&nbsp;%2<br>")
        .arg(jsonString(sys, "path"), humanBytes(jsonInt(sys, "bytes")));
    summary += QStringLiteral("<b>启动文件</b>&nbsp;&nbsp;%1&nbsp;&nbsp;%2<br>")
        .arg(jsonString(boot, "path"), humanBytes(jsonInt(boot, "bytes")));
    summary += QStringLiteral("<b>约束</b>&nbsp;&nbsp;ESP ≥ %1，系统 ≥ %2，DATA ≥ %3，userdata ≥ %4")
        .arg(humanBytes(jsonInt(con, "min_esp_bytes")),
             humanBytes(jsonInt(con, "min_system_bytes")),
             humanBytes(jsonInt(con, "min_data_bytes")),
             humanBytes(jsonInt(con, "min_userdata_bytes")));
    m_probeSummary->setText(summary);

    QString warn;
    if (jsonBool(out, "installed"))
        warn += QStringLiteral("已检测到内置 Linux。V1 不支持重装；请使用 update-boot 更新启动文件。\n");
    const QString missing = jsonString(out, "missing_tools");
    if (!missing.isEmpty())
        warn += QStringLiteral("缺少工具：%1\n").arg(missing);
    if (sd.isEmpty())
        warn += QStringLiteral("没有检测到 ArmDeck SD；请先插卡并从 SD 启动。\n");
    if (!m_serial.isEmpty())
        warn += QStringLiteral("安装时需输入 serial：%1\n").arg(m_serial);
    m_probeWarn->setText(warn);

    if (!jsonInt(con, "min_esp_bytes") && !jsonBool(out, "installed")) {
        // constraints absent: leave defaults
    }
    if (m_espSpin) {
        const qint64 mib = (jsonInt(con, "min_esp_bytes") + 1048575) / 1048576;
        m_espSpin->setMinimum(qMax(128, (int)mib));
    }
    if (m_sysSpin) {
        const qint64 gib = (jsonInt(con, "min_system_bytes") + (1LL << 30) - 1) / (1LL << 30);
        m_sysSpin->setMinimum(qMax(1, (int)gib));
    }
    if (m_dataSpin) {
        const qint64 gib = (jsonInt(con, "min_data_bytes") + (1LL << 30) - 1) / (1LL << 30);
        m_dataSpin->setMinimum(qMax(4, (int)gib));
    }
    setBusy(false);
    setPage(PageProbe);
}

QStringList Wizard::personalArgs() const
{
    QStringList a;
    const QString loc = m_localeBox->currentData().toString();
    if (!loc.isEmpty()) a << QStringLiteral("--locale") << loc;

    QString tz = m_tzBox->currentData().toString();
    if (tz.isEmpty()) {
        const QString text = m_tzBox->currentText().trimmed();
        if (text != QStringLiteral("保持镜像默认")) tz = text.section(QStringLiteral("  "), 0, 0).trimmed();
    }
    if (!tz.isEmpty() && QFileInfo::exists(QStringLiteral("/usr/share/zoneinfo/") + tz))
        a << QStringLiteral("--timezone") << tz;

    const QString sess = m_sessionBox->currentData().toString();
    if (!sess.isEmpty()) a << QStringLiteral("--session") << sess;

    const QString host = m_hostnameEdit->text().trimmed();
    if (!host.isEmpty()) a << QStringLiteral("--hostname") << host;

    if (m_autologinBox->isChecked()) a << QStringLiteral("--autologin");
    return a;
}

bool Wizard::personalityDefault() const
{
    return personalArgs().isEmpty();
}

QStringList Wizard::sizeArgs() const
{
    return {QStringLiteral("--esp-size"), QStringLiteral("%1M").arg(m_espSpin->value()),
            QStringLiteral("--system-size"), QStringLiteral("%1G").arg(m_sysSpin->value()),
            QStringLiteral("--data-size"), QStringLiteral("%1G").arg(m_dataSpin->value())};
}

void Wizard::refreshPlan()
{
    const QString target = selectedTarget();
    if (target.isEmpty() || m_page != PageSizes) return;
    // validate hostname/timezone before plan
    const QString host = m_hostnameEdit->text().trimmed();
    if (!host.isEmpty()) {
        static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?$"));
        if (!re.match(host).hasMatch()) {
            m_planOk = false;
            m_sizeInfo->setText(QStringLiteral("主机名格式无效：只能包含字母、数字和连字符，长度 1–63。"));
            updateNav();
            return;
        }
    }
    QStringList args = {QStringLiteral("plan"), QStringLiteral("--target"), target, QStringLiteral("--json")};
    args << sizeArgs();
    args << personalArgs();
    QJsonObject out;
    QString err;
    if (!m_cli->runJson(args, &out, &err)) {
        m_planOk = false;
        m_sizeInfo->setText(QStringLiteral("布局计算失败：%1").arg(err));
        updateNav();
        return;
    }
    m_plan = out;
    m_planOk = true;
    const QJsonArray parts = out.value("partitions").toArray();
    m_partTable->setRowCount(parts.size());
    for (int i = 0; i < parts.size(); ++i) {
        const QJsonObject o = parts.at(i).toObject();
        m_partTable->setItem(i, 0, new QTableWidgetItem(QString::number(o.value("number").toInt())));
        m_partTable->setItem(i, 1, new QTableWidgetItem(jsonString(o, "name")));
        m_partTable->setItem(i, 2, new QTableWidgetItem(jsonString(o, "type")));
        m_partTable->setItem(i, 3, new QTableWidgetItem(QStringLiteral("%1 – %2")
            .arg(o.value("start").toDouble(), 0, 'f', 0)
            .arg(o.value("end").toDouble(), 0, 'f', 0)));
    }
    m_partTable->resizeColumnsToContents();
    m_partTable->resizeRowsToContents();
    int table_h = m_partTable->horizontalHeader()->height() + 4;
    for (int i = 0; i < parts.size(); ++i)
        table_h += m_partTable->rowHeight(i);
    m_partTable->setFixedHeight(qMax(px(120), table_h));
    const qint64 userdata = jsonInt(out, "userdata_size_bytes");
    const QJsonObject con = m_probe.value("constraints").toObject();
    const qint64 minUd = jsonInt(con, "min_userdata_bytes");
    QString info = QStringLiteral("userdata 剩余：%1").arg(humanBytes(userdata));
    if (minUd > 0 && userdata < minUd) {
        m_planOk = false;
        info += QStringLiteral("　不足：至少需要 %1").arg(humanBytes(minUd));
    } else if (minUd > 0) {
        info += QStringLiteral("　（下限 %1）").arg(humanBytes(minUd));
    }
    const QJsonObject cust = out.value("customize").toObject();
    QStringList changed;
    const QString loc = jsonString(cust, "locale");
    const QString tz = jsonString(cust, "timezone");
    const QString se = jsonString(cust, "session");
    const QString hn = jsonString(cust, "hostname");
    const QString al = jsonString(cust, "autologin");
    if (!loc.isEmpty() && loc != "keep") changed << QStringLiteral("语言 %1").arg(loc);
    if (!tz.isEmpty() && tz != "keep") changed << QStringLiteral("时区 %1").arg(tz);
    if (!se.isEmpty() && se != "keep") changed << QStringLiteral("会话 %1").arg(se);
    if (!hn.isEmpty() && hn != "keep") changed << QStringLiteral("主机名 %1").arg(hn);
    if (!al.isEmpty() && al != "keep") changed << QStringLiteral("自动登录");
    info += changed.isEmpty() ? QStringLiteral("\n个性化：保持镜像默认")
                              : QStringLiteral("\n个性化：") + changed.join(QStringLiteral("，"));
    const QJsonArray warns = out.value("warnings").toArray();
    for (const QJsonValue &w : warns) info += QStringLiteral("\n警告：%1").arg(w.toString());
    m_sizeInfo->setText(info);
    updateNav();
}

void Wizard::startInstall()
{
    if (m_installing) return;
    const QString target = selectedTarget();
    const QString token = m_confirmEdit->text().trimmed();
    if (target.isEmpty() || token.isEmpty()) return;
    QStringList args = {QStringLiteral("install"), QStringLiteral("--target"), target,
                        QStringLiteral("--yes"), QStringLiteral("--confirm-wipe"), token,
                        QStringLiteral("--json-events")};
    args << sizeArgs();
    args << personalArgs();
    m_installing = true;
    m_done = false;
    m_errorShown = false;
    m_lastError.clear();
    m_lastErrorCode = 0;
    setPage(PageInstall);
    m_progress->setValue(0);
    m_installStep->setText(QStringLiteral("正在启动安装器…"));
    m_log->clear();
    if (m_outputStack) m_outputStack->setCurrentWidget(m_log);
    if (m_cancelBtn) { m_cancelBtn->setEnabled(true); m_cancelBtn->show(); }
    if (m_donePanel) m_donePanel->hide();
    if (m_cancelConfirm) m_cancelConfirm->hide();
    m_stepLabel->setText(QStringLiteral("第 6 / 6 步"));
    m_nextBtn->setVisible(false);
    m_backBtn->setVisible(false);
    m_cli->startInstall(args);
}

void Wizard::resetInstallUi()
{
    if (m_progress) m_progress->setValue(0);
    if (m_installStep) m_installStep->setText(QStringLiteral("准备安装…"));
    if (m_log) m_log->clear();
    if (m_cancelBtn) { m_cancelBtn->setEnabled(true); m_cancelBtn->show(); }
    if (m_outputStack) m_outputStack->setCurrentWidget(m_log);
    if (m_donePanel) m_donePanel->hide();
    if (m_cancelConfirm) m_cancelConfirm->hide();
    if (m_cancelBtn) m_cancelBtn->show();
    m_done = false;
}

void Wizard::showCancelConfirm()
{
    if (!m_installing || !m_cancelConfirm) return;
    m_cancelConfirm->show();
    if (m_cancelBtn) m_cancelBtn->hide();
    if (m_cancelYesBtn) m_cancelYesBtn->setFocus();
}

void Wizard::doCancelInstall()
{
    if (!m_installing) return;
    if (m_cancelConfirm) m_cancelConfirm->hide();
    if (m_cancelBtn) {
        m_cancelBtn->setEnabled(false);
        m_cancelBtn->show();
    }
    if (m_installStep) m_installStep->setText(QStringLiteral("正在取消安装…"));
    m_cli->cancelInstall();
}

void Wizard::showDone(const QJsonObject &)
{
    if (m_cancelConfirm) m_cancelConfirm->hide();
    m_done = true;
    m_installing = false;
    m_progress->setValue(100);
    m_installStep->setText(QStringLiteral("安装完成"));
    if (m_cancelBtn) { m_cancelBtn->setEnabled(false); m_cancelBtn->hide(); }
    if (m_outputStack) m_outputStack->setCurrentWidget(m_donePanel);
    m_doneLabel->setText(QStringLiteral(
        "<b>安装完成，校验通过。</b><br><br>"
        "备份目录：%1<br><br>"
        "请重启设备，在启动菜单选择「内置」条目。")
        .arg(m_backup.isEmpty() ? QStringLiteral("（未返回备份目录）") : m_backup.toHtmlEscaped()));
    m_donePanel->show();
    updateNav();
}

void Wizard::showInstallError(int code, const QString &message)
{
    if (m_cancelConfirm) m_cancelConfirm->hide();
    m_lastError = message;
    m_lastErrorCode = code;
    m_errorShown = true;
    m_installing = false;
    if (m_cancelBtn) m_cancelBtn->setEnabled(false);
    if (m_installStep) m_installStep->setText(QStringLiteral("安装失败：%1").arg(message));
    if (m_log) m_log->appendPlainText(QStringLiteral("ERROR %1: %2").arg(code).arg(message));

    if (code == 5) {
        if (choose(QStringLiteral("安装失败"),
                   QStringLiteral("%1<br><br>是否使用 --resume 重试？").arg(message.toHtmlEscaped()),
                   {QStringLiteral("重试"), QStringLiteral("返回")}, 0) == 0) {
            if (m_cli->installRunning()) {
                // The error event arrives before the installer exits; wait for
                // its cleanup trap before starting the resume run.
                m_retryPending = true;
                if (m_installStep)
                    m_installStep->setText(QStringLiteral("等待安装器退出后重试…"));
            } else {
                retryInstall();
            }
            return;
        }
    } else {
        notify(QStringLiteral("安装失败"),
            QStringLiteral("%1<br><br>退出码：%2").arg(message.toHtmlEscaped()).arg(code));
    }
    setPage(PageConfirm);
}

void Wizard::retryInstall()
{
    const QString target = selectedTarget();
    if (target.isEmpty()) return;
    QStringList args = {QStringLiteral("install"), QStringLiteral("--target"), target,
                        QStringLiteral("--yes"), QStringLiteral("--confirm-wipe"),
                        m_confirmEdit->text().trimmed(), QStringLiteral("--json-events"),
                        QStringLiteral("--resume")};
    args << sizeArgs();
    args << personalArgs();
    m_installing = true;
    m_done = false;
    m_errorShown = false;
    m_lastError.clear();
    m_lastErrorCode = 0;
    m_progress->setValue(0);
    m_installStep->setText(QStringLiteral("继续安装…"));
    if (m_cancelBtn) { m_cancelBtn->setEnabled(true); m_cancelBtn->show(); }
    if (m_log) m_log->show();
    if (m_donePanel) m_donePanel->hide();
    m_cli->startInstall(args);
}

void Wizard::rebootNow()
{
    QStringList cmd;
    if (InstallerCli::isRoot()) cmd << QStringLiteral("systemctl") << QStringLiteral("reboot");
    else cmd << QStringLiteral("sudo") << QStringLiteral("-n") << QStringLiteral("systemctl") << QStringLiteral("reboot");
    if (!QProcess::startDetached(cmd.first(), cmd.mid(1))) {
        notify(QStringLiteral("重启失败"), QStringLiteral("无法执行系统重启命令。请手动重启。"));
    }
}

static Wizard::PadFamily pad_family_for(SDL_GameController *c)
{
    /* Same three families as Taiji/picker: Xbox, PlayStation, Switch. */
    switch (SDL_GameControllerGetType(c)) {
    case SDL_CONTROLLER_TYPE_PS3:
    case SDL_CONTROLLER_TYPE_PS4:
    case SDL_CONTROLLER_TYPE_PS5:
        return Wizard::PadFamily::PlayStation;
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return Wizard::PadFamily::Switch;
    default:
        break;
    }
    const QString name = QString::fromUtf8(
        SDL_GameControllerName(c) ? SDL_GameControllerName(c) : "").toLower();
    if (name.contains("playstation") || name.contains("dualsense") ||
        name.contains("dualshock") || name.contains("sony"))
        return Wizard::PadFamily::PlayStation;
    if (name.contains("switch") || name.contains("nintendo") ||
        name.contains("joy-con") || name.contains("joycon"))
        return Wizard::PadFamily::Switch;
    return Wizard::PadFamily::Xbox;
}

void Wizard::initGamepad()
{
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    /* Physical positions: A is south, B is east on every pad.  The button
     * caption then follows the printed label for the detected family. */
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
    if (SDL_Init(SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "[armdeck-install-gui] SDL gamepad init failed: %s\n",
                SDL_GetError());
        return;
    }
    SDL_GameControllerEventState(SDL_ENABLE);
    const int n = SDL_NumJoysticks();
    fprintf(stderr, "[armdeck-install-gui] SDL joysticks=%d\n", n);
    for (int i = 0; i < n; ++i) {
        const bool is_pad = SDL_IsGameController(i);
        fprintf(stderr, "[armdeck-install-gui] joystick[%d] name=%s controller=%d\n",
                i, SDL_JoystickNameForIndex(i) ? SDL_JoystickNameForIndex(i) : "?",
                is_pad ? 1 : 0);
        if (!is_pad || m_pad) continue;
        SDL_GameController *c = SDL_GameControllerOpen(i);
        if (c) {
            m_pad = c;
            m_padFamily = pad_family_for(c);
            fprintf(stderr, "[armdeck-install-gui] opened gamepad: %s family=%s\n",
                    SDL_GameControllerName(c) ? SDL_GameControllerName(c) : "?",
                    m_padFamily == PadFamily::PlayStation ? "playstation" :
                    m_padFamily == PadFamily::Switch ? "switch" : "xbox");
        } else {
            fprintf(stderr, "[armdeck-install-gui] gamepad open failed: %s\n",
                    SDL_GetError());
        }
    }
    if (!m_pad) return;
    m_padTimer = new QTimer(this);
    m_padTimer->setInterval(16);
    connect(m_padTimer, &QTimer::timeout, this, &Wizard::pollGamepad);
    m_padTimer->start();
    updateNav();
}

void Wizard::pollGamepad()
{
    if (!m_pad) return;
    SDL_Event e;
    const Uint32 now = SDL_GetTicks();
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_CONTROLLERBUTTONDOWN) {
            switch (e.cbutton.button) {
                case SDL_CONTROLLER_BUTTON_A:
                    if (now - (Uint32)m_lastPadMs < 150) break;
                    m_lastPadMs = now;
                    if (m_overlay && m_overlay->isVisible()) {
                        if (QWidget *fw = QApplication::focusWidget())
                            QApplication::sendEvent(fw, new QKeyEvent(QEvent::KeyPress,
                                Qt::Key_Return, Qt::NoModifier));
                    } else if (m_nextBtn && m_nextBtn->isVisible() && m_nextBtn->isEnabled()) {
                        m_nextBtn->click();
                    }
                    break;
                case SDL_CONTROLLER_BUTTON_B:
                    if (now - (Uint32)m_lastPadMs < 150) break;
                    m_lastPadMs = now;
                    QApplication::sendEvent(this, new QKeyEvent(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier));
                    break;
                case SDL_CONTROLLER_BUTTON_DPAD_UP:
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN: {
                    const bool up = e.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_UP;
                    if (m_page != PageDisk) {
                        QWidget *fw = QApplication::focusWidget();
                        if (fw)
                            QApplication::sendEvent(fw, new QKeyEvent(QEvent::KeyPress,
                                up ? Qt::Key_Up : Qt::Key_Down, Qt::NoModifier));
                    }
                    break;
                }
                default: break;
            }
        } else if (e.type == SDL_CONTROLLERAXISMOTION && e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
            const int v = e.caxis.value;
            if (std::abs(v) > 24000 && now - (Uint32)m_lastPadMs > 180) {
                m_lastPadMs = now;
                if (m_page != PageDisk) {
                    QWidget *fw = QApplication::focusWidget();
                    if (fw)
                        QApplication::sendEvent(fw, new QKeyEvent(QEvent::KeyPress,
                            v < 0 ? Qt::Key_Up : Qt::Key_Down, Qt::NoModifier));
                }
            }
        }
    }
}

void Wizard::keyPressEvent(QKeyEvent *e)
{
    if (m_overlay && m_overlay->isVisible()) {
        if (e->key() == Qt::Key_Escape && m_activeLoop) {
            m_activeLoop->quit();
            return;
        }
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
            if (QWidget *fw = QApplication::focusWidget()) {
                QApplication::sendEvent(fw, new QKeyEvent(QEvent::KeyPress,
                    Qt::Key_Return, Qt::NoModifier));
                return;
            }
        }
    }
    if (e->key() == Qt::Key_Escape) {
        if (m_page == PageInstall) {
            if (m_installing) {
                if (m_cancelConfirm && m_cancelConfirm->isVisible()) {
                    m_cancelConfirm->hide();
                    if (m_cancelBtn) m_cancelBtn->show();
                } else {
                    showCancelConfirm();
                }
            } else {
                setPage(PageConfirm);
            }
        } else if (m_page == PageDisk) {
            close();
        } else {
            setPage(m_page - 1);
        }
        return;
    }
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        // Do not steal Enter from text fields.
        if (qobject_cast<QLineEdit *>(QApplication::focusWidget())) {
            QMainWindow::keyPressEvent(e);
            return;
        }
        m_nextBtn->click();
        return;
    }
    QMainWindow::keyPressEvent(e);
}
