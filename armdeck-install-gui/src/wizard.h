#ifndef ARMDECK_WIZARD_H
#define ARMDECK_WIZARD_H

#include <QMainWindow>
#include <QJsonObject>
#include <QVector>
#include <QStringList>

class QStackedWidget;
class QLabel;
class QPushButton;
class QListWidget;
class QComboBox;
class QLineEdit;
class QCheckBox;
class QSpinBox;
class QProgressBar;
class QPlainTextEdit;
class QTableWidget;
class QTimer;
class QHBoxLayout;
class QVBoxLayout;
class QResizeEvent;
class QEventLoop;
class InstallerCli;

struct DiskInfo {
    QString path, bus, model, serial, userdata, warnings;
    qint64 size = 0;
    bool removable = false, mounted = false, isRoot = false;
    bool hasUserdata = false, installed = false, recommended = false;
};

class Wizard : public QMainWindow {
    Q_OBJECT
public:
    explicit Wizard(QWidget *parent = nullptr);
    ~Wizard() override;

protected:
    void keyPressEvent(QKeyEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum Page { PageDisk, PageProbe, PagePersonal, PageSizes, PageConfirm, PageInstall, PageCount };

    void buildUi();
    void buildDiskPage();
    void buildProbePage();
    void buildPersonalPage();
    void buildSizesPage();
    void buildConfirmPage();
    void buildInstallPage();
    void buildOverlay(QWidget *parent);
    QWidget *scrollPageShell(QVBoxLayout **out);
    int px(int value) const;
    void applyStyle();
    void loadDisks();
    void probeTarget();
    void refreshPlan();
    void startInstall();
    void setPage(int page);
    void updateNav();
    void updateHeader();
    void setBusy(bool busy, const QString &text = QString());
    QStringList personalArgs() const;
    bool personalityDefault() const;
    QStringList sizeArgs() const;
    void resetInstallUi();
    void showDone(const QJsonObject &evt);
    void showInstallError(int code, const QString &message);
    void retryInstall();
    void showCancelConfirm();
    void doCancelInstall();
    void notify(const QString &title, const QString &text);
    int choose(const QString &title, const QString &text,
               const QStringList &labels, int acceptIndex = 0);
    void layoutOverlay();
    QEventLoop *m_activeLoop = nullptr;
    void rebootNow();
    QString selectedTarget() const;
    bool targetUsable(const DiskInfo &d) const;
    QString disabledReason(const DiskInfo &d) const;
    void initGamepad();
    void pollGamepad();
    void stepDiskSelection(int delta);

    int m_page = PageDisk;
    QVector<DiskInfo> m_disks;
    int m_selected = -1;
    bool m_showRemovable = false;
    QJsonObject m_probe;
    QJsonObject m_plan;
    QString m_serial;
    bool m_planOk = false;
    bool m_installing = false;
    bool m_done = false;
    bool m_busy = false;
    bool m_errorShown = false;
    bool m_retryPending = false;
    float m_uiScale = 1.0f;
    bool m_compact = false;
    bool m_tiny = false;
    int m_winW = 1280;
    int m_winH = 720;
    QString m_backup;
    QString m_lastError;
    int m_lastErrorCode = 0;

    QStackedWidget *m_stack = nullptr;
    QLabel *m_stepLabel = nullptr;
    QLabel *m_titleLabel = nullptr;
    QLabel *m_subLabel = nullptr;
    QPushButton *m_backBtn = nullptr;
    QPushButton *m_nextBtn = nullptr;
    QLabel *m_busyLabel = nullptr;
    QLabel *m_keyHint = nullptr;

    QCheckBox *m_showRemovableBox = nullptr;
    QListWidget *m_diskList = nullptr;
    QLabel *m_diskHint = nullptr;

    QLabel *m_probeSummary = nullptr;
    QLabel *m_probeWarn = nullptr;

    QComboBox *m_localeBox = nullptr;
    QComboBox *m_tzBox = nullptr;
    QComboBox *m_sessionBox = nullptr;
    QLineEdit *m_hostnameEdit = nullptr;
    QCheckBox *m_autologinBox = nullptr;

    QSpinBox *m_espSpin = nullptr;
    QSpinBox *m_sysSpin = nullptr;
    QSpinBox *m_dataSpin = nullptr;
    QTableWidget *m_partTable = nullptr;
    QLabel *m_sizeInfo = nullptr;
    QTimer *m_planTimer = nullptr;

    QLabel *m_confirmSummary = nullptr;
    QLineEdit *m_confirmEdit = nullptr;
    QLabel *m_confirmHint = nullptr;

    QProgressBar *m_progress = nullptr;
    QLabel *m_installStep = nullptr;
    QStackedWidget *m_outputStack = nullptr;
    QPlainTextEdit *m_log = nullptr;
    QPushButton *m_cancelBtn = nullptr;
    QWidget *m_donePanel = nullptr;
    QLabel *m_doneLabel = nullptr;
    QWidget *m_cancelConfirm = nullptr;
    QPushButton *m_cancelYesBtn = nullptr;
    QPushButton *m_cancelNoBtn = nullptr;

    QWidget *m_overlay = nullptr;
    QLabel *m_overlayTitle = nullptr;
    QLabel *m_overlayText = nullptr;
    QHBoxLayout *m_overlayButtons = nullptr;

    InstallerCli *m_cli = nullptr;
    QTimer *m_padTimer = nullptr;
    void *m_pad = nullptr; // SDL_GameController*
    qint64 m_lastPadMs = 0;
};

#endif
