// SPDX-License-Identifier: GPL-3.0-or-later
// ACP prototype: the native Agent Session window starts a scripted ACP agent (fake_acp_agent), which
// starts Nova's real build-tree bridge from session/new. Consent, read-only enforcement, the
// process-bound grant, revoke, project switch, crash, stop, cancel, permission requests, editing
// after separate consent, and secret handling. Synthetic packs only.
#include "window.h"
#include "search.h"
#include "service.h"
#include "agent_client.h"
#include "agent_conversation.h"
#include "agent_tasks.h"
#include "assets.h"
#include "panels.h"
#include "theme.h"
#include <QApplication>
#include <QAbstractItemView>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMessageBox>
#include <QMenu>
#include <QSortFilterProxyModel>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QTextBlock>
#include <QToolButton>
#include <QTreeWidget>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QScopeGuard>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTabWidget>
#include <QtTest>
#include <qt_windows.h>

using namespace nova::mcp;

namespace {
QString bridge() { return QString::fromUtf8(NOVA_MCP_TEST_BRIDGE); }
QString agent() { return QDir::toNativeSeparators(QString::fromUtf8(NOVA_FAKE_ACP_AGENT)); }
void write(const QString &file, const QByteArray &data) {
    QVERIFY(QDir().mkpath(QFileInfo(file).path()));
    QFile output(file);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QCOMPARE(output.write(data), data.size());
}
QMap<QString, QByteArray> fingerprint(const QString &root) {
    QMap<QString, QByteArray> hashes;
    QDirIterator files(root, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const auto file = files.next();
        if (QDir(root).relativeFilePath(file).startsWith(".nova/"))
            continue;
        QFile input(file);
        hashes.insert(QDir(root).relativeFilePath(file),
                      input.open(QIODevice::ReadOnly) ? QCryptographicHash::hash(input.readAll(), QCryptographicHash::Sha256)
                                                        : QByteArray("unreadable"));
    }
    return hashes;
}
bool alive(qint64 pid) {
    const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!handle)
        return false;
    DWORD code = 0;
    const bool running = GetExitCodeProcess(handle, &code) && code == STILL_ACTIVE;
    CloseHandle(handle);
    return running;
}
// Answers the next message box with a button and records its title and text.
struct Answer {
    QString title, text;
    QTimer timer;
    explicit Answer(QMessageBox::StandardButton button) {
        timer.setInterval(20);
        QObject::connect(&timer, &QTimer::timeout, [this, button] {
            if (auto box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                title = box->windowTitle();
                text = box->text();
                timer.stop();
                box->button(button)->click();
            }
        });
        timer.start();
    }
};
} // namespace

class AcpSessionTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QString root, other;
    std::unique_ptr<nova::Window> window;
    QDialog *dialog = nullptr;

    Service *service() { return window->findChild<Service *>(); }
    nova::acp::Session *session() { return dialog->findChild<nova::acp::Session *>(); }
    QList<QTextEdit *> messages() {
        return dialog->findChild<QWidget *>("acpConversation")->findChildren<QTextEdit *>();
    }
    QString transcript() {
        QStringList text;
        for (auto message : messages())
            text << message->accessibleName() + '\n' + message->toPlainText();
        return text.join('\n');
    }
    QString status() {
        return dialog->findChild<QLabel *>("acpStatus")->text() + ' ' +
               dialog->findChild<QLabel *>("acpStatusDetail")->text();
    }
    QString notice() { return dialog->findChild<QLabel *>("acpNotice")->text(); }
    // Names any modal dialog that is open, for failure messages (an open modal makes Nova refuse edits).
    static QString modal() {
        auto widget = QApplication::activeModalWidget();
        if (!widget)
            return "no modal dialog";
        auto box = qobject_cast<QMessageBox *>(widget);
        return QString("modal %1 \"%2\" %3").arg(widget->metaObject()->className(), widget->windowTitle(),
                                                 box ? box->text() : widget->objectName());
    }
    QPushButton *button(const char *name) { return dialog->findChild<QPushButton *>(name); }
    QPlainTextEdit *composer() { return dialog->findChild<QPlainTextEdit *>("acpPrompt"); }
    // Chooses an item as a click would (activated is the user's signal, not currentIndexChanged).
    static void pick(QComboBox *combo, const QString &text) {
        const auto index = combo->findText(text);
        QVERIFY2(index >= 0, qPrintable(text));
        combo->setCurrentIndex(index);
        emit combo->activated(index);
    }
    QList<QToolButton *> toolCards() { return dialog->findChildren<QToolButton *>("acpToolDetails"); }
    static QStringList labels(QWidget *parent) {
        QStringList texts;
        for (auto label : parent->findChildren<QLabel *>())
            texts << label->text();
        return texts;
    }
    void open() {
        QElapsedTimer timer;
        timer.start();
        window = std::make_unique<nova::Window>(root, QString{}, timer);
        window->show();
        window->findChild<QAction *>("acpSession")->trigger();
        dialog = window->findChild<QDialog *>("acpSessionDialog");
        QVERIFY(dialog);
        auto picker = dialog->findChild<QComboBox *>("acpAgentPicker");
        picker->setCurrentIndex(picker->findData("custom"));
        dialog->findChild<QLineEdit *>("acpAgentPath")->setText(agent());
    }
    // Starts a read-only session and waits until the agent's bridge holds the grant.
    void startReadOnly() {
        Answer yes(QMessageBox::Yes);
        button("acpStart")->click();
        QTRY_VERIFY_WITH_TIMEOUT(status().startsWith("Connected"), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(service()->clientConnected(), 15000);
        QCOMPARE(service()->permission(), "Read-only");
    }
    void ask(const QString &prompt, const QString &expect) {
        const auto before = transcript().size();
        composer()->setPlainText(prompt);
        button("acpSend")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(transcript().mid(before).contains(expect),
                                  qPrintable(modal() + " | " + transcript().right(1500)), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(status().startsWith("Connected") || status().startsWith("Ended"), 15000);
    }
    void prepareDrawing(bool editing, bool save, bool review = false) {
        auto tasks = button("acpTasks");
        QTRY_VERIFY(tasks && tasks->isEnabled());
        composer()->setPlainText("A tiny blue gemstone");
        QTimer::singleShot(40, dialog, [=] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->objectName(), "agentTaskDialog");
            auto insert = form->findChild<QPushButton *>("agentTaskInsert");
            auto name = form->findChild<QLineEdit *>("agentTextureName");
            auto folder = form->findChild<QComboBox *>("agentTextureFolder");
            auto output = form->findChild<QComboBox *>("agentTextureOutput");
            auto palette = form->findChild<QCheckBox *>("agentUsePalette");
            QVERIFY(!palette->isChecked());
            if (review) {
                QVERIFY(palette->isVisible());
                palette->click();
            }
            QCOMPARE(output->isEnabled(), editing);
            QCOMPARE(output->currentData().toString(), editing ? "draft" : "review");
            folder->setCurrentIndex(folder->findData("assets/nova/textures/block"));
            QVERIFY(!insert->isEnabled());
            name->setText("../gem");
            QVERIFY(!insert->isEnabled());
            name->setText("plain.png");
            QVERIFY(!insert->isEnabled());
            QVERIFY(form->findChild<QLabel *>("agentTaskProblem")->text().contains("already"));
            name->setText(review ? "sketch.png" : "gem.png");
            form->findChild<QSpinBox *>("agentTextureWidth")->setValue(3);
            form->findChild<QSpinBox *>("agentTextureHeight")->setValue(2);
            if (save || review)
                output->setCurrentIndex(output->findData(save ? "save" : "review"));
            QVERIFY(insert->isEnabled());
            if (editing && save && qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
                form->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-task.png");
            insert->click();
            close.dismiss();
        });
        tasks->click();
        const auto text = composer()->toPlainText();
        QVERIFY(text.startsWith(editing ? "Create 3 × 2 pixel art for nova:block/" : "Plan 3 × 2 pixel art for nova:block/"));
        QVERIFY(text.contains(review ? "block/sketch." : "block/gem."));
        QVERIFY(text.endsWith("\nA tiny blue gemstone"));
        QVERIFY(text.contains(editing && !review ? (save ? "Save only this new texture." : "Leave it open as a draft.")
                                                : "Do not create or save files."));
        QVERIFY(!text.contains("nova.texture.create_png"));
        QVERIFY(!QFileInfo::exists(root + "/assets/nova/textures/block/" + (review ? "sketch.png" : "gem.png")));
    }
    void expectTreeGone(const QList<nova::testing::ProcessIdentity> &tree) {
        for (const auto &process : tree)
            QTRY_VERIFY2_WITH_TIMEOUT(!alive(process.pid), qPrintable(QString::number(process.pid)), 10000);
    }

  private slots:
    void initTestCase() {
        QVERIFY(dir.isValid());
        qApp->setProperty("mcpBridgePath", bridge());
    }
    void init() {
        const auto base = dir.path() + '/' + QTest::currentTestFunction();
        root = base + "/Synthetic Pack";
        other = base + "/Other Pack";
        for (const auto &pack : {root, other}) {
            write(pack + "/pack.mcmeta", "{\"pack\":{\"min_format\":[75,0],\"max_format\":[75,0],\"description\":\"ACP\"}}");
            QImage image(16, 16, QImage::Format_RGBA8888);
            image.fill(Qt::gray);
            QVERIFY(QDir().mkpath(pack + "/assets/nova/textures/block"));
            QVERIFY(image.save(pack + "/assets/nova/textures/block/plain.png"));
        }
        qApp->setProperty("settingsFile", base + "/settings/studio.ini");
        qunsetenv("FAKE_ACP_SKIP_MCP");
        qputenv("FAKE_ACP_STATE", (base + "/agent-state").toUtf8()); // what the fake agent remembers per session
        const auto evidence = qEnvironmentVariable("NOVA_EVIDENCE_DIR");
        if (!evidence.isEmpty())
            qputenv("FAKE_ACP_DIAGNOSTICS", (evidence + "/fake-acp-" + QTest::currentTestFunction() + ".jsonl").toUtf8());
        else
            qunsetenv("FAKE_ACP_DIAGNOSTICS");
    }
    void cleanup() {
        dialog = nullptr;
        window.reset();
    }

    void agentSessionIsDiscoverableWithoutAProject() {
        nova::Preferences preferences;
        preferences.recentProjects = {root};
        QVERIFY(nova::Settings(qApp->property("settingsFile").toString()).save(preferences));
        QElapsedTimer timer;
        timer.start();
        window = std::make_unique<nova::Window>(QString{}, QString{}, timer);
        window->show();
        auto command = window->findChild<QAction *>("acpSession");
        QVERIFY(command);
        QVERIFY(command->isVisible());
        QVERIFY(command->isEnabled());
        const auto offered = [this] {
            for (const auto &entry : window->searchIndex().entries)
                if (entry.action && entry.action->objectName() == "acpSession")
                    return true;
            return false;
        };
        QVERIFY(offered());
        window->findChild<QAction *>("mcpAccess")->trigger();
        auto mcp = window->findChild<QDialog *>("mcpAccessDialog");
        QVERIFY(mcp);
        auto entry = mcp->findChild<QPushButton *>("mcpOpenAgentSession");
        QVERIFY(entry && entry->isVisible());
        entry->click();
        dialog = window->findChild<QDialog *>("acpSessionDialog");
        QVERIFY(dialog);
        QVERIFY(!dialog->isModal());
        QVERIFY(!dialog->findChild<QLabel *>("acpExperimental"));
        QVERIFY(dialog->findChild<QLabel *>("acpProjectHint")->isVisible());
        QVERIFY(!button("acpStart")->isEnabled());
        QVERIFY(!session());
        auto recent = button("agentRecentPacks");
        auto grant = mcp->findChild<QPushButton *>("mcpAuthorize");
        QVERIFY(recent->isVisible() && button("agentOpenPack")->isVisible() && button("agentNewPack")->isVisible());
        QVERIFY(mcp->findChild<QPushButton *>("agentOpenPack")->isVisible());
        QVERIFY(grant && !grant->isEnabled());
        auto action = recent->menu()->actions().first();
        QCOMPARE(action->property("recentPackPath").toString(), root);
        action->trigger();
        QTRY_VERIFY(!recent->isVisible() && !dialog->findChild<QLabel *>("acpProjectHint")->isVisible());
        QVERIFY(!mcp->findChild<QPushButton *>("agentOpenPack")->isVisible());
        QVERIFY(grant->isEnabled());
        QVERIFY(!session());
        QCOMPARE(service()->permission(), "Disabled");
        QTRY_VERIFY(window->activeCanvas());
        window->findChild<QAction *>("closeProjectCommand")->trigger();
        QTRY_VERIFY(recent->isVisible());
        QVERIFY(mcp->findChild<QPushButton *>("agentOpenPack")->isVisible());
        QVERIFY(!grant->isEnabled());
        QVERIFY(mcp->findChild<QLabel *>("mcpProject")->text().contains("No project"));
    }

    // Nothing starts and nothing is granted until the user agrees; the question names the
    // project, the program and the access.
    void consentRequired() {
        open();
        {
            Answer cancel(QMessageBox::Cancel);
            button("acpStart")->click();
            QTRY_VERIFY(!cancel.title.isEmpty());
            QCOMPARE(cancel.title, "Start agent session?");
            QVERIFY(cancel.text.contains(agent()));
            QVERIFY(cancel.text.contains("“Synthetic Pack”"));
            QVERIFY(cancel.text.contains("read-only"));
        }
        QCOMPARE(service()->status(), "Disabled");
        QVERIFY(service()->connectionCode().isEmpty());
        QVERIFY(!session());
        QVERIFY(!button("acpEditing")->isEnabled());
    }

    void composerKeyboardAndHistory() {
        open();
        startReadOnly();
        auto prompt = composer();
        prompt->setPlainText("First line");
        prompt->moveCursor(QTextCursor::End);
        QTest::keyClick(prompt, Qt::Key_Return, Qt::ShiftModifier);
        QTest::keyClicks(prompt, "Second line");
        QCOMPARE(prompt->toPlainText(), "First line\nSecond line");
        QTest::keyClick(prompt, Qt::Key_Return);
        QTRY_VERIFY(transcript().contains("First line\nSecond line"));
        QTRY_VERIFY(status().startsWith("Connected"));
        prompt->setPlainText("Draft");
        QTest::keyClick(prompt, Qt::Key_Up);
        QCOMPARE(prompt->toPlainText(), "First line\nSecond line");
        QTest::keyClick(prompt, Qt::Key_Down);
        QCOMPARE(prompt->toPlainText(), "Draft");
    }

    void customArgumentsAndAuthentication() {
        open();
        const QString arguments = "--require-auth \"value with spaces\" &";
        dialog->findChild<QLineEdit *>("acpAgentArguments")->setText(arguments);
        {
            Answer yes(QMessageBox::Yes);
            button("acpStart")->click();
        }
        QTRY_VERIFY(button("acpSignIn")->isVisible());
        QVERIFY(!service()->clientConnected());
        QCOMPARE(dialog->findChild<QComboBox *>("acpAuthMethod")->currentText(), "Scripted sign-in");
        button("acpSignIn")->click();
        QTRY_VERIFY_WITH_TIMEOUT(status().startsWith("Connected") && service()->clientConnected(), 15000);
        ask("args", "ARGUMENTS --require-auth | value with spaces | &");
        dialog->close();
        const auto saved = nova::Settings(qApp->property("settingsFile").toString()).load();
        QCOMPARE(saved.acpAgent, "custom");
        QCOMPARE(saved.acpProgram, agent());
        QCOMPARE(saved.acpArguments, arguments);
    }

    void resolvesOnlyStandardNpmLaunchers() {
        const auto npm = root + "/npm prefix";
        const auto shim = npm + "/claude-code-acp.cmd";
        const auto script = npm + "/node_modules/@zed-industries/claude-code-acp/dist/index.js";
        write(script, "// fixture only");
        QVERIFY(QFile::copy(agent(), npm + "/node.exe"));
        write(shim, "@ECHO off\r\n"
                    "  SET \"_prog=%dp0%\\node.exe\"\r\n"
                    "  SET \"_prog=node\"\r\n"
                    "endLocal & goto #_undefined_# 2>NUL || title %COMSPEC% & \"%_prog%\" "
                    "\"%dp0%\\node_modules\\@zed-industries\\claude-code-acp\\dist\\index.js\" %*\r\n");
        const auto oldPath = qgetenv("PATH");
        const auto restore = qScopeGuard([oldPath] { qputenv("PATH", oldPath); });
        qputenv("PATH", QDir::toNativeSeparators(npm).toLocal8Bit() + ';' + oldPath);
        QCOMPARE(nova::acp::findAgentExecutable("claude-code-acp"), QDir::toNativeSeparators(shim));
        const auto resolved = nova::acp::resolveAgentProgram(shim, {"with spaces", "&&"});
        QCOMPARE(resolved.executable, QDir::toNativeSeparators(npm + "/node.exe"));
        const QStringList expected{QDir::toNativeSeparators(script), "with spaces", "&&"};
        QCOMPARE(resolved.arguments, expected);
        write(shim, "@node \"%~dp0\\node_modules\\..\\outside.js\" %*\r\n");
        QVERIFY(nova::acp::resolveAgentProgram(shim, {}).executable.isEmpty());
        write(shim, "@node \"%~dp0\\node_modules\\@zed-industries\\claude-code-acp\\dist\\index.js\" %* & calc\r\n");
        QVERIFY(nova::acp::resolveAgentProgram(shim, {}).executable.isEmpty());
        write(shim, "  SET \"_prog=python\"\r\n"
                    "\"%_prog%\" \"%dp0%\\node_modules\\@zed-industries\\claude-code-acp\\dist\\index.js\" %*\r\n");
        QVERIFY(nova::acp::resolveAgentProgram(shim, {}).executable.isEmpty());
    }

    // A launcher from a retired adapter package is flagged with the uninstall and install commands that
    // replace it; Check again finds the current package without reopening the window.
    void retiredAdapterNeedsUpdate() {
        const auto npm = root + "/npm prefix";
        const auto shim = npm + "/codex-acp.cmd";
        const auto install = [&](const QString &package) {
            const auto script = "node_modules/" + package + "/dist/index.js";
            write(npm + '/' + script, "// fixture only");
            write(shim, ("@node \"%~dp0\\" + QDir::toNativeSeparators(script) + "\" %*\r\n").toUtf8());
        };
        install("@zed-industries/codex-acp");
        QVERIFY(QFile::copy(agent(), npm + "/node.exe"));
        const auto oldPath = qgetenv("PATH");
        const auto restore = qScopeGuard([oldPath] { qputenv("PATH", oldPath); });
        qputenv("PATH", QDir::toNativeSeparators(npm).toLocal8Bit() + ';' + oldPath);
        open();
        auto picker = dialog->findChild<QComboBox *>("acpAgentPicker");
        picker->setCurrentIndex(picker->findData("codex"));
        QCOMPARE(picker->currentText(), "Codex · Update needed");
        auto hint = dialog->findChild<QLabel *>("acpSetupHint");
        QVERIFY(hint->isVisible());
        QVERIFY(hint->text().contains("@agentclientprotocol/codex-acp"));
        QCOMPARE(button("acpCopyInstall")->text(), "Copy update commands");
        button("acpCopyInstall")->click();
        QCOMPARE(QApplication::clipboard()->text(),
                 "npm uninstall -g @zed-industries/codex-acp\nnpm install -g @agentclientprotocol/codex-acp");
        // The path stays usable: an outdated adapter still starts if the user chooses to.
        QCOMPARE(dialog->findChild<QLineEdit *>("acpAgentPath")->text(), QDir::toNativeSeparators(shim));

        install("@agentclientprotocol/codex-acp");
        button("acpCheckAgain")->click();
        QCOMPARE(picker->currentText(), "Codex · Detected");
        QVERIFY(!hint->isVisible());
    }

    // Gemini CLI alone is not offered as the Google agent: Google replaced it with Antigravity CLI,
    // and Nova says so with Antigravity's install command until `agy` is found.
    void geminiCliPointsToAntigravity() {
        const auto bin = root + "/gemini prefix";
        const auto script = QString("node_modules/@google/gemini-cli/dist/index.js");
        write(bin + '/' + script, "// fixture only");
        write(bin + "/gemini.cmd", ("@node \"%~dp0\\" + QDir::toNativeSeparators(script) + "\" %*\r\n").toUtf8());
        QVERIFY(QFile::copy(agent(), bin + "/node.exe"));
        const auto oldPath = qgetenv("PATH");
        const auto restore = qScopeGuard([oldPath] { qputenv("PATH", oldPath); });
        qputenv("PATH", QDir::toNativeSeparators(bin).toLocal8Bit()); // without any installed agy
        open();
        auto picker = dialog->findChild<QComboBox *>("acpAgentPicker");
        QCOMPARE(picker->findData("gemini"), -1);
        picker->setCurrentIndex(picker->findData("antigravity"));
        QCOMPARE(picker->currentText(), "Google Antigravity · Update needed");
        auto hint = dialog->findChild<QLabel *>("acpSetupHint");
        QVERIFY(hint->isVisible());
        QVERIFY(hint->text().startsWith("Gemini CLI was found, but Google replaced it with Antigravity CLI"));
        QVERIFY(hint->text().contains("agy acp --login"));
        QVERIFY(!hint->text().contains("npm"));
        button("acpCopyInstall")->click();
        QCOMPARE(QApplication::clipboard()->text(), "winget install Google.AntigravityCLI");

        QVERIFY(QFile::copy(agent(), bin + "/agy.exe"));
        button("acpCheckAgain")->click();
        QCOMPARE(picker->currentText(), "Google Antigravity · Detected");
        QCOMPARE(dialog->findChild<QLineEdit *>("acpAgentPath")->text(), QDir::toNativeSeparators(bin + "/agy.exe"));
        QVERIFY(!hint->isVisible());
    }

    // Read-only tools work; editing and saving are refused; nothing in the pack changes.
    void readOnlySession() {
        open();
        const auto before = fingerprint(root);
        startReadOnly();
        ask("call nova.assets.list {}", "RESULT ok");
        const auto shown = transcript();
        QVERIFY2(shown.contains("You\ncall nova.assets.list {}") && shown.contains("Agent\nRESULT ok") &&
                 shown.contains("Agent reasoning\nThinking about: call nova.assets.list"), qPrintable(shown.left(600)));
        auto card = dialog->findChild<QToolButton *>("acpToolDetails");
        QVERIFY(card && card->text().startsWith("Nova tool"));
        ask("call nova.drafts.save_all {}", "RESULT error");
        QVERIFY2(transcript().contains("permission_denied"), qPrintable(transcript().right(800)));
        ask("call nova.asset.create {\"namespace\":\"nova\",\"path\":\"block/x\",\"conflictPolicy\":\"reject\",\"parameters\":{\"command\":\"texture\",\"width\":16,\"height\":16,\"layerName\":\"Base\",\"fill\":\"transparent\",\"pixelFormat\":\"rgba8888\"}}",
            "RESULT error");
        QCOMPARE(fingerprint(root), before);
    }

    // A natural exchange renders as a conversation: speakers, reasoning in lighter text, formatted reply.
    // With NOVA_EVIDENCE_DIR set, the window as shown on the screen (frame included) is saved.
    void conversationScreenshot() {
        open();
        dialog->resize(820, 600);
        startReadOnly();
        ask("Please check which textures in this pack still need a 16×16 version.", "Nothing needs changing.");
        const auto shown = transcript();
        QVERIFY2(shown.contains("You\nPlease check") && shown.contains("Agent reasoning") &&
                 shown.contains("Agent\nI checked the textures in Synthetic Pack"), qPrintable(shown));
        QVERIFY(!shown.contains("**")); // Markdown is rendered, not shown raw
        QVERIFY(!dialog->findChild<QWidget *>("acpPermissionCard")->isVisible());
        const auto evidence = qEnvironmentVariable("NOVA_EVIDENCE_DIR");
        if (evidence.isEmpty())
            return;
        dialog->raise();
        dialog->activateWindow();
        QTest::qWait(500);
        const auto screen = dialog->screen();
        const auto frame = dialog->frameGeometry();
        const auto origin = frame.topLeft() - screen->geometry().topLeft();
        const auto pixels = screen->grabWindow(0, origin.x(), origin.y(), frame.width(), frame.height());
        QVERIFY(!pixels.isNull());
        QVERIFY(pixels.save(evidence + "/acp-conversation-window.png"));
    }

    void planToolDetailsAndTurnError() {
        open();
        startReadOnly();
        ask("activity", "Review finished.");
        auto plan = dialog->findChild<QWidget *>("acpPlan");
        QVERIFY(plan);
        const auto planLabels = plan->findChildren<QLabel *>();
        QVERIFY(std::any_of(planLabels.cbegin(), planLabels.cend(), [](const QLabel *label) {
            return label->text() == "Review texture sizes";
        }));
        const auto details = dialog->findChildren<QToolButton *>("acpToolDetails");
        QCOMPARE(details.size(), 2);
        QVERIFY(details.at(0)->text().startsWith("Nova tool"));
        QVERIFY(details.at(1)->text().startsWith("Agent tool"));
        QVERIFY(!details.at(1)->isChecked());
        const auto content = details.at(1)->parentWidget()->findChild<QLabel *>("acpToolContent");
        QVERIFY(content);
        QVERIFY2(content->text().contains("Changes to notes.txt"), qPrintable(content->text()));
        details.at(1)->click();
        QVERIFY(details.at(1)->isChecked());
        QTRY_VERIFY(content->isVisible());
        const auto area = messages().last();
        const auto code = area->document()->findBlockByNumber(1);
        QVERIFY(code.text().contains("plain.png"));
        QCOMPARE(code.blockFormat().background().color(), nova::ui::current().raised);
        window->findChild<QAction *>("darkThemeCommand")->setChecked(false);
        QCOMPARE(code.blockFormat().background().color(), nova::ui::current().raised);
        composer()->setPlainText("turn-error");
        button("acpSend")->click();
        QTRY_COMPARE(notice(), "Agent error: Scripted upstream failure.");
    }

    void streamingPreservesSelection() {
        open();
        startReadOnly();
        composer()->setPlainText("stream");
        button("acpSend")->click();
        QTRY_VERIFY(transcript().contains("Agent\nFirst chunk"));
        auto reply = messages().last();
        QTextCursor selection(reply->document());
        selection.setPosition(0);
        selection.setPosition(5, QTextCursor::KeepAnchor);
        reply->setTextCursor(selection);
        QTRY_VERIFY(transcript().contains("First chunk and the next chunk."));
        QTRY_VERIFY(status().startsWith("Connected"));
        QCOMPARE(reply->textCursor().selectedText(), "First");
    }

    // Thousands of tiny chunks, and thousands of updates in one write, arrive complete and in order.
    void burstAndFloodArriveWhole() {
        open();
        startReadOnly();
        ask("burst", "BURST DONE");
        QString letters;
        for (int i = 0; i < 2000; ++i)
            letters += QChar('a' + i % 26);
        QVERIFY2(transcript().contains("Agent\n" + letters + " BURST DONE"), qPrintable(transcript().right(300)));
        ask("flood", "FLOOD DONE");
        QVERIFY2(transcript().contains("Agent\n" + QString(5000, 'f') + " FLOOD DONE"), qPrintable(transcript().right(300)));
    }

    // The agent's modes and settings appear as pickers; a mode that stops it asking needs consent.
    void modesAndSettings() {
        open();
        startReadOnly();
        QComboBox *mode = nullptr, *model = nullptr;
        QTRY_VERIFY((mode = dialog->findChild<QComboBox *>("acpMode")) && mode->isEnabled());
        QTRY_VERIFY(model = dialog->findChild<QComboBox *>("acpSetting-model"));
        QCOMPARE(mode->currentText(), "Ask");
        QCOMPARE(model->currentText(), "Fast");
        QVERIFY(labels(dialog).contains("Model"));
        pick(mode, "Code");
        ask("mode", "MODE code MODEL fast");
        pick(model, "Deep");
        QTRY_COMPARE(model->currentText(), "Deep");
        ask("mode", "MODE code MODEL deep");
        {
            Answer cancel(QMessageBox::Cancel);
            pick(mode, "Bypass permissions");
            QCOMPARE(cancel.title, "Let the agent act without asking?");
            QVERIFY(cancel.text.contains("“Bypass permissions”") && cancel.text.contains("read-only"));
        }
        QCOMPARE(mode->currentText(), "Code");
        ask("mode", "MODE code MODEL deep");
        {
            Answer yes(QMessageBox::Yes);
            pick(mode, "Bypass permissions");
            QCOMPARE(yes.title, "Let the agent act without asking?");
        }
        ask("mode", "MODE bypassPermissions MODEL deep");
        QCOMPARE(mode->currentText(), "Bypass permissions");
        QCOMPARE(service()->permission(), "Read-only"); // Nova's own grant is unchanged
    }

    // Typing / lists the agent's commands with their descriptions; Enter completes the highlighted one.
    void slashCommands() {
        open();
        startReadOnly();
        auto completer = composer()->findChild<QCompleter *>();
        QVERIFY(completer);
        QTRY_VERIFY(completer->model()->rowCount() == 2);
        composer()->setFocus();
        QTest::keyClicks(composer(), "/re");
        auto popup = completer->popup();
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(completer->completionCount(), 1);
        QVERIFY(popup->currentIndex().data().toString().contains("Review the pack's textures"));
        QTest::keyClick(popup, Qt::Key_Return);
        QTRY_COMPARE(composer()->toPlainText(), "/review ");
        QVERIFY(!popup->isVisible());
        QTest::keyClick(composer(), Qt::Key_Return);
        QTRY_VERIFY(transcript().contains("COMMAND review"));
    }

    void usageAndTitle() {
        open();
        startReadOnly();
        ask("usage", "USAGE SENT");
        QTRY_VERIFY2(status().contains("Texture review") && status().contains("12k of 200k tokens") &&
                     status().contains("$0.42"), qPrintable(status()));
    }

    // Links and images are shown without being fetched or decoded; tool cards name the kind and
    // places; an unknown update kind is ignored.
    void contentAndToolDetails() {
        open();
        startReadOnly();
        ask("extras", "EXTRAS DONE");
        const auto shown = transcript();
        QVERIFY2(shown.contains("Pack guide (https://example.invalid/guide%20[1])"), qPrintable(shown.right(600)));
        QVERIFY2(shown.contains("Image (image/png, 3 KB) not shown"), qPrintable(shown.right(600)));
        bool linked = false;
        for (auto message : messages())
            linked |= message->toHtml().contains("href=\"https://example.invalid/guide%20[1]\"");
        QVERIFY(linked);
        const auto cards = toolCards();
        QCOMPARE(cards.size(), 1);
        QCOMPARE(cards.first()->text(), "Agent tool · Read notes");
        const auto card = cards.first()->parentWidget();
        QVERIFY2(labels(card).contains("Read · Completed"), qPrintable(labels(card).join(" | ")));
        QVERIFY(card->findChild<QLabel *>("acpToolContent")->text().contains("Location\nC:/pack/notes.txt:12"));
        QVERIFY(status().startsWith("Connected"));
    }

    // $/cancel_request withdraws a permission question; an update after the turn finds its card.
    void withdrawnPermissionAndLateToolUpdate() {
        open();
        startReadOnly();
        ask("ask-withdraw", "WITHDRAWN -32800");
        QVERIFY(!dialog->findChild<QWidget *>("acpPermissionCard")->isVisible());
        ask("late", "Thinking about: late");
        QTRY_VERIFY(toolCards().size() == 1 && labels(toolCards().first()->parentWidget()).contains("Search · Completed"));
        QCOMPARE(toolCards().first()->text(), "Agent tool · Search textures");
        // Reused call ids in a later turn are a new call.
        ask("late", "Thinking about: late");
        QTRY_COMPARE(toolCards().size(), 2);
    }

    // "Mention the open asset" adds the pack path of the open document as a second text block.
    void largeTexturePicker() {
        nova::AgentTaskContext context;
        context.editing = true;
        for (int i = 0; i < 50000; ++i)
            context.files << QString("assets/nova/textures/block/set%1/tile%2.png").arg(i / 32).arg(i % 32);
        context.preferredFolder = "assets/nova/textures/block/set42";
        nova::AgentTask seed;
        seed.kind = nova::AgentTask::Recolour;
        seed.targets = {context.files.first()};
        QElapsedTimer timer;
        timer.start();
        QTimer::singleShot(0, this, [&] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            auto filter = form->findChild<QLineEdit *>("agentTargetFilter");
            auto list = form->findChild<QListView *>("agentTargetList");
            auto select = form->findChild<QPushButton *>("agentSelectMatches");
            auto insert = form->findChild<QPushButton *>("agentTaskInsert");
            auto only = form->findChild<QCheckBox *>("agentSelectedOnly");
            const auto firstEvent = timer.elapsed();
            QVERIFY(!insert->isEnabled());
            filter->setText("set42/");
            QTRY_COMPARE(list->model()->rowCount(), 32);
            qInfo() << "50000 textures, first event" << firstEvent << "ms, filtered in" << timer.elapsed() << "ms";
            auto scope = form->findChild<QComboBox *>("agentTargetScope");
            scope->setCurrentText("This folder");
            filter->clear();
            QCOMPARE(list->model()->rowCount(), 32);
            QVERIFY(form->findChild<QLabel *>("agentTaskInfo")->text().contains("block/set42"));
            QVERIFY(!select->isEnabled());
            QVERIFY(select->toolTip().contains("32"));
            QVERIFY(insert->isEnabled());
            only->click();
            QVERIFY(!scope->isEnabled());
            QCOMPARE(list->model()->rowCount(), 1);
            const auto item = list->model()->index(0, 0);
            QVERIFY(list->model()->setData(item, Qt::Unchecked, Qt::CheckStateRole));
            QVERIFY(!only->isChecked());
            QCOMPARE(list->model()->rowCount(), 32);
            scope->setCurrentText("All textures");
            QCOMPARE(list->model()->rowCount(), 50000);
            QVERIFY(!insert->isEnabled());
            filter->setText("missing");
            QVERIFY(form->findChild<QLabel *>("agentTargetEmpty")->isVisible());
            filter->setText("set42/");
            QVERIFY(select->isEnabled());
            select->click();
            QVERIFY(!select->isEnabled());
            QVERIFY(insert->isEnabled());
            only->click();
            form->findChild<QPushButton *>("agentClearTargets")->click();
            QVERIFY(!only->isChecked());
            filter->setText("nova:block/set42/tile19");
            filter->setFocus();
            QTRY_VERIFY(filter->hasFocus());
            QTest::keyClick(filter, Qt::Key_Return);
            QVERIFY(insert->isEnabled());
            QCOMPARE(list->model()->index(0, 0).data(Qt::CheckStateRole).toInt(), int(Qt::Checked));
            filter->setText("set43/");
            QTest::keyClick(filter, Qt::Key_Down);
            QVERIFY(list->hasFocus());
            QTest::keyClick(list, Qt::Key_Space);
            insert->click();
        });
        const auto task = nova::prepareAgentTask(nullptr, "Make the tiles blue", context, seed);
        QCOMPARE(task.targets, QStringList({context.files.at(42 * 32 + 19), context.files.at(43 * 32)}));
    }
    void recolourChosenTextures() {
        const auto folder = root + "/assets/nova/textures/block/";
        QImage red(8, 8, QImage::Format_RGBA8888);
        red.fill(Qt::red);
        QVERIFY(red.save(folder + "ruby.png"));
        QVERIFY(red.save(folder + "garnet.png"));
        open();
        startReadOnly();
        {
            Answer yes(QMessageBox::Yes);
            button("acpEditing")->click();
            QTRY_VERIFY(!yes.title.isEmpty());
        }
        QTRY_VERIFY_WITH_TIMEOUT(service()->clientConnected() && service()->permission() == "Editing allowed", 20000);
        QTRY_VERIFY(button("acpTasks")->isEnabled());
        composer()->setPlainText("Invert my two picks");
        QTimer::singleShot(60, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            auto type = form->findChild<QComboBox *>("agentTaskKind");
            type->setCurrentText("Recolour a set of textures");
            auto filter = form->findChild<QLineEdit *>("agentTargetFilter");
            auto list = form->findChild<QListView *>("agentTargetList");
            auto insert = form->findChild<QPushButton *>("agentTaskInsert");
            auto select = form->findChild<QPushButton *>("agentSelectMatches");
            QVERIFY(!insert->isEnabled());
            QCOMPARE(list->model()->rowCount(), 3);
            auto scope = form->findChild<QComboBox *>("agentTargetScope");
            scope->setCurrentText("Open tabs");
            QCOMPARE(list->model()->rowCount(), 1);
            scope->setCurrentText("All textures");
            select->click();
            form->findChild<QPushButton *>("agentClearTargets")->click();
            QVERIFY(!insert->isEnabled());
            for (const auto term : {"RUBY", "garnet"}) {
                filter->setText(term);
                QCOMPARE(list->model()->rowCount(), 1);
                select->click();
            }
            auto only = form->findChild<QCheckBox *>("agentSelectedOnly");
            QVERIFY(only && only->isEnabled());
            only->click();
            QVERIFY(filter->text().isEmpty());
            QCOMPARE(list->model()->rowCount(), 2);
            const auto first = list->model()->index(0, 0);
            QCOMPARE(first.data().toString(), "nova:block/garnet");
            QVERIFY(!first.data(Qt::DecorationRole).value<QIcon>().isNull());
            QVERIFY(list->model()->setData(first, Qt::Unchecked, Qt::CheckStateRole));
            QCOMPARE(list->model()->rowCount(), 1);
            QCOMPARE(list->model()->index(0, 0).data().toString(), "nova:block/ruby");
            only->click();
            filter->setText("nova:block/garnet");
            QCOMPARE(list->model()->rowCount(), 1);
            select->click();
            filter->clear();
            QTRY_VERIFY(list->visualRect(list->model()->index(0, 0)).height() >= 24);
            QVERIFY(form->findChild<QLabel *>("agentTargetCount")->text().startsWith("2 selected"));
            QVERIFY(insert->isEnabled());
            if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
                form->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-picks.png");
            insert->click();
        });
        button("acpTasks")->click();
        const auto prompt = composer()->toPlainText();
        QVERIFY(prompt.contains("block/garnet.png\nassets/nova/textures/block/ruby.png"));
        QVERIFY(!prompt.contains("plain.png"));
        QTimer::singleShot(40, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { form->reject(); });
            QCOMPARE(form->findChild<QComboBox *>("agentTaskKind")->currentText(), "Recolour a set of textures");
            QVERIFY(form->findChild<QLabel *>("agentTargetCount")->text().startsWith("2 selected"));
            QCOMPARE(form->findChild<QPlainTextEdit *>("agentTaskBrief")->toPlainText(), "Invert my two picks");
        });
        button("acpTasks")->click();
        QCOMPARE(composer()->toPlainText(), prompt);
        QVERIFY(service()->agentContext({}, {"assets/nova/textures/block/gone.png"}).isEmpty());
        ask(prompt, "PICKS ADJUSTED");
        QStringList touched;
        for (const auto &doc : window->documents().all())
            if (doc->modified()) {
                touched << QFileInfo(doc->path).fileName();
                QCOMPARE(doc->image.pixelColor(0, 0), QColor(Qt::cyan));
                QCOMPARE(QImage(doc->path).pixelColor(0, 0), QColor(Qt::red));
            }
        touched.sort();
        QCOMPARE(touched, QStringList({"garnet.png", "ruby.png"}));
        auto review = button("acpReviewChanges");
        QVERIFY(review && review->isVisible() && review->text().contains("(2)"));
        auto links = dialog->findChildren<QPushButton *>("acpReviewTexture");
        QCOMPARE(links.size(), 2);
        auto comparison = dialog->findChild<QFrame *>("acpTextureChanges");
        QVERIFY(comparison);
        QTRY_VERIFY(comparison->height() >= 96);
        QList<QColor> tiles;
        for (auto label : comparison->findChildren<QLabel *>())
            if (!label->pixmap().isNull())
                tiles << label->pixmap().toImage().pixelColor(24, 24);
        QCOMPARE(tiles, QList<QColor>({Qt::red, Qt::cyan, Qt::red, Qt::cyan}));
        if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
            dialog->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-compare.png");
        links.last()->click();
        auto viewer = dialog->findChild<QDialog *>("acpChangesDialog");
        QVERIFY(viewer && viewer->isVisible());
        auto pending = viewer->findChild<QCheckBox *>("changesetPendingOnly");
        auto list = viewer->findChild<QListWidget *>("changesetEntries");
        auto apply = viewer->findChild<QPushButton *>("changesetApply");
        QVERIFY(pending && list && apply);
        QCOMPARE(list->count(), 2);
        QVERIFY(list->currentItem()->text().contains("ruby.png"));
        links.first()->click();
        QVERIFY(list->currentItem()->text().contains("garnet.png"));
        viewer->findChild<QPushButton *>("changesetReject")->click();
        QVERIFY(list->currentItem()->text().contains("ruby.png"));
        QVERIFY(review->text().contains("(1)"));
        pending->click();
        QCOMPARE(list->count(), 1);
        QVERIFY(list->currentItem()->text().contains("ruby.png"));
        auto resume = window->findChild<QToolButton *>("acpResumeSession");
        QVERIFY(resume && !resume->isVisible());
        viewer->findChild<QPushButton *>("changesetOpen")->click();
        QVERIFY(!dialog->isVisible());
        QVERIFY(resume->isVisible() && resume->text().contains("Editing allowed"));
        QVERIFY(window->activeCanvas()->document->path.endsWith("/ruby.png"));
        resume->click();
        QVERIFY(dialog->isVisible() && !resume->isVisible());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        review->click();
        viewer = dialog->findChild<QDialog *>("acpChangesDialog");
        QVERIFY(viewer && viewer->isVisible());
        pending = viewer->findChild<QCheckBox *>("changesetPendingOnly");
        list = viewer->findChild<QListWidget *>("changesetEntries");
        apply = viewer->findChild<QPushButton *>("changesetApply");
        pending->setChecked(true);
        if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
            viewer->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-changes.png");
        viewer->findChild<QPushButton *>("changesetAcceptAll")->click();
        QCOMPARE(list->count(), 0);
        QVERIFY(apply->isEnabled());
        for (const auto &doc : window->documents().all())
            QCOMPARE(doc->modified(), doc->path.endsWith("/ruby.png"));
        apply->click();
        QVERIFY(!links.first()->isEnabled() && !links.last()->isEnabled());
        auto undo = viewer->findChild<QPushButton *>("changesetUndo");
        QVERIFY(undo->isEnabled());
        undo->click();
        for (const auto &doc : window->documents().all())
            QVERIFY(!doc->modified());
        viewer->close();
        QVERIFY(status().startsWith("Connected"));
    }
    void reviseArtworkWithStyleNotes() {
        nova::ProjectConfig config;
        nova::StyleNotes notes;
        notes.theme = "Amber windows";
        config.setStyleNotes(notes);
        config.json["privateSetting"] = "never-attach-this";
        QVERIFY(config.save(root));
        open();
        startReadOnly();
        prepareDrawing(false, false);
        QVERIFY(!composer()->toPlainText().contains("style notes"));
        QTimer::singleShot(40, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->findChild<QLineEdit *>("agentTextureName")->text(), "gem");
            QCOMPARE(form->findChild<QSpinBox *>("agentTextureWidth")->value(), 3);
            QCOMPARE(form->findChild<QSpinBox *>("agentTextureHeight")->value(), 2);
            QCOMPARE(form->findChild<QComboBox *>("agentTextureOutput")->currentData().toString(), "review");
            auto style = form->findChild<QCheckBox *>("agentIncludeStyle");
            QVERIFY(style->isVisible() && !style->isChecked());
            style->click();
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        button("acpTasks")->click();
        QVERIFY(composer()->toPlainText().contains("attached pack style notes"));
        button("acpSend")->click();
        QTRY_VERIFY2(dialog->findChild<QLabel *>("acpArtworkPreview"), qPrintable(notice()));
        QTest::keyClick(composer(), Qt::Key_Up);
        button("acpRevoke")->click();
        button("acpSend")->click();
        QVERIFY(notice().contains("Reconnect"));
        QVERIFY(!composer()->toPlainText().isEmpty());
    }
    void reviseUnusableDrawing() {
        open();
        startReadOnly();
        prepareDrawing(false, false);
        const auto valid = composer()->toPlainText();
        const auto request = valid + "\nSend mismatched dimensions";
        composer()->setPlainText(request);
        button("acpSend")->click();
        QTRY_VERIFY(button("acpReviseDrawing"));
        auto revise = button("acpReviseDrawing");
        QTRY_VERIFY(revise->isEnabled());
        auto card = dialog->findChild<QFrame *>("acpArtworkError");
        QVERIFY(card && labels(card).join(' ').contains("2 × 1"));
        auto reply = card->findChild<QPlainTextEdit *>("acpDrawingReply");
        auto toggle = card->findChild<QToolButton *>("acpShowDrawingReply");
        QVERIFY(toggle);
        QTRY_VERIFY(toggle->isVisible() && card->height() >= card->minimumSizeHint().height());
        QVERIFY(reply && !reply->isVisible());
        QVERIFY(reply->isReadOnly());
        QVERIFY(reply->toPlainText().contains("114411"));
        QVERIFY(!transcript().contains("114411"));
        if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
            dialog->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-revise.png");
        toggle->click();
        QVERIFY(toggle->isChecked());
        QTRY_VERIFY(reply->isVisible());
        composer()->setPlainText("Keep my draft");
        QVERIFY(!revise->isEnabled());
        revise->click();
        QCOMPARE(composer()->toPlainText(), "Keep my draft");
        composer()->clear();
        revise->click();
        QCOMPARE(composer()->toPlainText(), request);
        QCOMPARE(button("acpTasks")->text(), "Edit task…");
        QVERIFY(!button("acpArtworkOpen"));
        composer()->setPlainText(valid);
        button("acpSend")->click();
        QTRY_VERIFY(dialog->findChild<QLabel *>("acpArtworkPreview"));
        QVERIFY(!QFileInfo::exists(root + "/assets/nova/textures/block/gem.png"));
        button("acpRevoke")->click();
        QVERIFY(!revise->isEnabled());
    }
    void reviewArtworkBounds() {
        nova::ArtworkReply reply;
        QJsonObject drawing;
        QImage image;
        reply.size = QSize(2, 1);
        reply.append("{\"palette\":[\"#abcdef\"],\"rows\":[\"0.\"],\"save\":true}");
        QVERIFY(!reply.decode(drawing, image).isEmpty());
        reply.text.clear();
        reply.append("{\"palette\":[\"#abcdef\"],\"rows\":[\"0\"]}");
        QVERIFY(!reply.decode(drawing, image).isEmpty());
        reply.text.clear();
        QImage art(2, 1, QImage::Format_RGBA8888);
        art.fill(QColor("#246B91"));
        QBuffer png;
        QVERIFY(png.open(QIODevice::WriteOnly));
        QVERIFY(art.save(&png, "PNG"));
        QJsonObject attachment{{"type", "image"}, {"mimeType", "image/png"},
                               {"data", QString::fromLatin1(png.data().toBase64())}};
        reply.text = QString::fromUtf8(QJsonDocument(QJsonObject{{"pngBase64", attachment["data"]}}).toJson());
        QVERIFY(reply.decode(drawing, image).isEmpty());
        QCOMPARE(image, art);
        reply.palette = QJsonArray{"#123456"};
        QVERIFY(!reply.decode(drawing, image).isEmpty());
        reply.palette = {};
        reply.text = QString::fromUtf8(QJsonDocument(QJsonObject{{"pngBase64", attachment["data"]},
                                                                  {"path", "other.png"}}).toJson());
        QVERIFY(!reply.decode(drawing, image).isEmpty());
        reply.text.clear();
        reply.attach(attachment);
        QVERIFY(reply.decode(drawing, image).isEmpty());
        QCOMPARE(image, art);
        reply.attach(attachment);
        QVERIFY(!reply.decode(drawing, image).isEmpty());
    }
    void createSetFromChatPreview() {
        open();
        startReadOnly();
        {
            Answer yes(QMessageBox::Yes);
            button("acpEditing")->click();
            QTRY_VERIFY(!yes.title.isEmpty());
        }
        QTRY_VERIFY_WITH_TIMEOUT(service()->clientConnected() && service()->permission() == "Editing allowed", 20000);
        auto colours = window->findChild<nova::ColorPanel *>();
        QVERIFY(colours && colours->createPalette("Local", {qRgba(50, 136, 187, 160), qRgb(4, 5, 6)}));
        prepareDrawing(true, false, true);
        const auto original = fingerprint(root);
        const auto documents = window->documents().all();
        const auto active = window->activeCanvas();
        QVERIFY(active && active->document->path.endsWith("/block/plain.png"));
        button("acpSend")->click();
        QTRY_VERIFY(button("acpSetFromPreview") && button("acpSetFromPreview")->isEnabled());
        auto createSet = button("acpSetFromPreview");
        QTimer::singleShot(45, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { form->reject(); });
            QCOMPARE(form->findChild<QComboBox *>("assetType")->count(), 2);
            QVERIFY(!form->findChild<QCheckBox *>("reuseTexture")->isVisible());
            QVERIFY(!form->findChild<QSpinBox *>("assetTextureSize")->isVisible());
            auto id = form->findChild<QLineEdit *>("assetIdentifier");
            QCOMPARE(id->text(), "nova:sketch");
            auto apply = form->findChild<QPushButton *>("createAssetApply");
            QTRY_VERIFY(apply->isEnabled());
            auto files = form->findChild<QTreeWidget *>("assetFiles");
            QCOMPARE(files->topLevelItemCount(), 3);
            QCOMPARE(files->currentItem()->text(1), "assets/nova/textures/block/sketch.png");
            auto preview = form->findChild<QLabel *>("assetTexturePreview");
            QTRY_VERIFY(preview->isVisible() && !preview->pixmap().isNull());
            const auto initial = preview->pixmap().width();
            form->resize(600, 520);
            QTRY_VERIFY(preview->pixmap().width() < initial);
            const auto shown = preview->pixmap().toImage();
            QCOMPARE(shown.pixelColor(1, 1), nova::ui::current().checkerDark);
            QCOMPARE(shown.pixelColor(shown.width() / 2, shown.height() - 1), QColor(4, 5, 6));
            if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
                form->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-linked-preview.png");
            id->setText("nova:plain");
            QTRY_COMPARE(files->topLevelItemCount(), 3);
            QVERIFY(!apply->isEnabled());
        });
        createSet->click();
        QCOMPARE(fingerprint(root), original);
        QVERIFY(createSet->isEnabled());
        QTimer::singleShot(45, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            form->findChild<QComboBox *>("assetType")->setCurrentText("Item set");
            form->findChild<QComboBox *>("assetAfterCreate")->setCurrentText("Keep current tab");
            auto apply = form->findChild<QPushButton *>("createAssetApply");
            QTRY_VERIFY(apply->isEnabled());
            apply->click();
        });
        createSet->click();
        QCOMPARE(createSet->text(), "Set created");
        QVERIFY(!createSet->isEnabled() && !button("acpArtworkOpen")->isEnabled());
        const QImage art(root + "/assets/nova/textures/item/sketch.png");
        QCOMPARE(art.size(), QSize(3, 2));
        QCOMPARE(art.pixelColor(0, 0), QColor(Qt::transparent));
        QCOMPARE(art.pixelColor(1, 0), QColor(50, 136, 187, 160));
        QCOMPARE(art.pixelColor(1, 1), QColor(4, 5, 6));
        QVERIFY(QFileInfo::exists(root + "/assets/nova/models/item/sketch.json"));
        QVERIFY(QFileInfo::exists(root + "/assets/nova/items/sketch.json"));
        QVERIFY(!QFileInfo::exists(root + "/assets/nova/textures/block/sketch.png"));
        QVERIFY(window->documents().all() == documents);
        QCOMPARE(window->activeCanvas(), active);
    }
    void reviewOverlayOnOpenTexture() {
        const auto texture = root + "/assets/nova/textures/block/plain.png";
        nova::Preferences preferences;
        preferences.projectPath = root;
        preferences.openDocuments = {texture};
        preferences.activeDocument = texture;
        QVERIFY(nova::Settings(qApp->property("settingsFile").toString()).save(preferences));
        QImage stamp(16, 16, QImage::Format_RGBA8888);
        stamp.fill(Qt::transparent);
        stamp.setPixelColor(1, 2, Qt::magenta);
        stamp.setPixelColor(6, 4, Qt::green);
        QBuffer buffer;
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(stamp.save(&buffer, "PNG"));
        qputenv("FAKE_ACP_OVERLAY", buffer.data().toBase64());
        auto clear = qScopeGuard([] { qunsetenv("FAKE_ACP_OVERLAY"); });
        open();
        QTRY_VERIFY(window->activeCanvas());
        startReadOnly();
        {
            Answer yes(QMessageBox::Yes);
            button("acpEditing")->click();
            QTRY_VERIFY(!yes.title.isEmpty());
        }
        QTRY_VERIFY_WITH_TIMEOUT(service()->clientConnected() && service()->permission() == "Editing allowed", 20000);
        const auto doc = window->activeCanvas()->document;
        QImage mask(16, 16, QImage::Format_Grayscale8);
        mask.fill(0);
        mask.scanLine(2)[1] = 255;
        QVERIFY(doc->setSelection(mask));
        const auto original = doc->image;
        const auto cursor = doc->historyCursor();
        composer()->setPlainText("Add a magenta dot");
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            form->findChild<QComboBox *>("agentTaskKind")->setCurrentText("Retexture the open texture");
            auto result = form->findChild<QComboBox *>("agentRetextureOutput");
            QVERIFY(result && result->isVisible());
            result->setCurrentText("Review overlay in chat");
            QVERIFY(!form->findChild<QCheckBox *>("agentIncludePixels")->isChecked());
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        button("acpTasks")->click();
        QVERIFY(composer()->toPlainText().contains("16 × 16 overlay"));
        button("acpSend")->click();
        QTRY_VERIFY2(button("acpArtworkOpen"), qPrintable(notice()));
        auto apply = button("acpArtworkOpen");
        QCOMPARE(apply->text(), "Apply to layer");
        auto before = dialog->findChild<QLabel *>("acpOverlayBefore");
        auto result = dialog->findChild<QLabel *>("acpOverlayAfter");
        auto overlay = dialog->findChild<QLabel *>("acpArtworkPreview");
        QVERIFY(before && result && overlay);
        QTRY_COMPARE(result->visibleRegion().boundingRect().height(), 112);
        const auto pixel = [](QLabel *label, int x, int y) {
            return label->pixmap().toImage().pixelColor(x * 7 + 3, y * 7 + 3);
        };
        QCOMPARE(pixel(before, 1, 2), QColor(Qt::gray));
        QCOMPARE(pixel(overlay, 6, 4), QColor(Qt::green));
        QCOMPARE(pixel(result, 1, 2), QColor(Qt::magenta));
        QCOMPARE(pixel(result, 6, 4), QColor(Qt::gray));
        if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
            dialog->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-overlay.png");
        QCOMPARE(doc->image, original);
        QCOMPARE(doc->historyCursor(), cursor);
        apply->click();
        QTRY_VERIFY2(!apply->isEnabled(), qPrintable(notice()));
        QCOMPARE(doc->image.pixelColor(1, 2), QColor(Qt::magenta));
        QCOMPARE(doc->image.pixelColor(6, 4), pixel(result, 6, 4));
        QCOMPARE(doc->image.pixelColor(0, 0), QColor(Qt::gray));
        QCOMPARE(doc->historyCursor(), cursor + 1);
        QCOMPARE(QImage(texture).pixelColor(1, 2), QColor(Qt::gray));
        QVERIFY(window->documents().dispatch(doc, nova::Command::Undo));
        QCOMPARE(doc->image, original);
        QTest::keyClick(composer(), Qt::Key_Up);
        button("acpSend")->click();
        QTRY_COMPARE(dialog->findChildren<QPushButton *>("acpArtworkOpen").size(), 2);
        auto stale = dialog->findChildren<QPushButton *>("acpArtworkOpen").last();
        QVERIFY(window->documents().paint(doc, doc->activeLayer(), {0, 0}, {0, 0}, qRgb(0, 0, 255), true));
        stale->click();
        QTRY_VERIFY2(notice().contains("changed"), qPrintable(notice()));
        QCOMPARE(doc->image.pixelColor(1, 2), QColor(Qt::gray));
        QCOMPARE(doc->image.pixelColor(0, 0), QColor(Qt::blue));
        mask.fill(0);
        QVERIFY(doc->setSelection(mask));
        const auto unchanged = doc->historyCursor();
        QTest::keyClick(composer(), Qt::Key_Up);
        button("acpSend")->click();
        QTRY_COMPARE(dialog->findChildren<QPushButton *>("acpArtworkOpen").size(), 3);
        QVERIFY(!dialog->findChildren<QPushButton *>("acpArtworkOpen").last()->isEnabled());
        QCOMPARE(doc->historyCursor(), unchanged);
    }
    void imageCapableReference() {
        QImage image(96, 96, QImage::Format_RGBA8888);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y, QColor(x, y, 173));
        QBuffer clean;
        QVERIFY(clean.open(QIODevice::WriteOnly));
        QVERIFY(image.save(&clean, "PNG"));
        image.setText("Private note", "Not part of this reference");
        QCOMPARE(textureReference(image, true)["pngBase64"].toString().toLatin1(), clean.data().toBase64());
        QVERIFY(textureReference(image, false).isEmpty());
        qputenv("FAKE_ACP_EXPECT_PNG", clean.data().toBase64());
        auto clear = qScopeGuard([] { qunsetenv("FAKE_ACP_EXPECT_PNG"); });
        const auto texture = root + "/assets/nova/textures/block/plain.png";
        QVERIFY(image.save(texture, "PNG"));
        nova::Preferences preferences;
        preferences.projectPath = root;
        preferences.openDocuments = {texture};
        preferences.activeDocument = texture;
        QVERIFY(nova::Settings(qApp->property("settingsFile").toString()).save(preferences));
        open();
        QTRY_VERIFY(window->activeCanvas());
        dialog->findChild<QLineEdit *>("acpAgentArguments")->setText("--images");
        startReadOnly();
        QVERIFY(session()->promptCapabilities()["image"].toBool());
        prepareDrawing(false, false);
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            auto attach = form->findChild<QCheckBox *>("agentIncludePixels");
            QVERIFY(attach && attach->isVisible() && !attach->isChecked());
            QVERIFY(labels(form).join(' ').contains("PNG · 96 × 96"));
            attach->click();
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        button("acpTasks")->click();
        QVERIFY(composer()->toPlainText().contains("attached pixels from plain.png"));
        button("acpSend")->click();
        QTRY_VERIFY2(dialog->findChild<QLabel *>("acpArtworkPreview"), qPrintable(labels(dialog).join(' ').right(350)));
        QVERIFY(!window->activeCanvas()->document->modified());
        QVERIFY(!QFileInfo::exists(root + "/assets/nova/textures/block/gem.png"));
    }
    void matchSizeAndColoursWithoutSharingPixels() {
        const auto path = root + "/assets/nova/textures/block/plain.png";
        QImage reference(3, 2, QImage::Format_RGBA8888);
        reference.fill(Qt::transparent);
        reference.setPixelColor(1, 0, QColor(50, 136, 187, 160));
        reference.setPixelColor(0, 1, QColor(4, 5, 6));
        reference.setPixelColor(2, 1, QColor(4, 5, 6));
        QVERIFY(reference.save(path));
        open();
        QTRY_VERIFY(window->activeCanvas());
        startReadOnly();
        composer()->setPlainText("A tiny blue gemstone");
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            form->findChild<QLineEdit *>("agentTextureName")->setText("gem");
            auto presets = form->findChild<QPushButton *>("agentSizePresets");
            auto source = form->findChild<QComboBox *>("agentPaletteSource");
            auto enabled = form->findChild<QCheckBox *>("agentUsePalette");
            auto match = form->findChild<QAction *>("agentMatchSize");
            QVERIFY(presets && match && enabled && source);
            QVERIFY(!enabled->isChecked());
            presets->menu()->actions().last()->trigger();
            QCOMPARE(form->findChild<QSpinBox *>("agentTextureWidth")->value(), 256);
            match->trigger();
            QCOMPARE(form->findChild<QSpinBox *>("agentTextureWidth")->value(), 3);
            QCOMPARE(form->findChild<QSpinBox *>("agentTextureHeight")->value(), 2);
            pick(source, "Open texture");
            QVERIFY(enabled->isChecked());
            QCOMPARE(form->findChild<QLabel *>("agentPaletteColours")->toolTip(), "#3288BBA0 #040506");
            QVERIFY(!form->findChild<QCheckBox *>("agentIncludePixels")->isChecked());
            if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
                form->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-swatch.png");
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        button("acpTasks")->click();
        QVERIFY(composer()->toPlainText().contains("2 supplied colours"));
        QVERIFY(!composer()->toPlainText().contains("attached pixels"));
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { form->reject(); });
            QVERIFY(form->findChild<QCheckBox *>("agentUsePalette")->isChecked());
            QCOMPARE(form->findChild<QComboBox *>("agentPaletteSource")->currentText(), "Open texture");
        });
        button("acpTasks")->click();
        button("acpSend")->click();
        QTRY_VERIFY2(dialog->findChild<QLabel *>("acpArtworkPreview"), qPrintable(labels(dialog).join(' ').right(350)));
        QVERIFY(!window->activeCanvas()->document->modified());
        QVERIFY(!QFileInfo::exists(root + "/assets/nova/textures/block/gem.png"));
    }
    void referenceOpenTexture() {
        const auto texture = root + "/assets/nova/textures/block/plain.png";
        nova::Preferences preferences;
        preferences.projectPath = root;
        preferences.openDocuments = {texture};
        preferences.activeDocument = texture;
        QVERIFY(nova::Settings(qApp->property("settingsFile").toString()).save(preferences));
        open();
        QTRY_VERIFY(window->activeCanvas());
        startReadOnly();
        prepareDrawing(false, false);
        auto attach = [this] {
            QTimer::singleShot(40, dialog, [] {
                auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(form);
                auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
                auto check = form->findChild<QCheckBox *>("agentIncludePixels");
                QVERIFY(check && check->isVisible() && !check->isChecked());
                check->click();
                if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
                    form->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-reference.png");
                form->findChild<QPushButton *>("agentTaskInsert")->click();
            });
            button("acpTasks")->click();
            QVERIFY(composer()->toPlainText().contains("attached pixels from plain.png"));
        };
        attach();
        const auto doc = window->activeCanvas()->document;
        QVERIFY(window->documents().paint(doc, doc->activeLayer(), {0, 0}, {0, 0}, qRgb(0, 0, 255), true));
        button("acpSend")->click();
        QVERIFY(notice().contains("reference changed"));
        QVERIFY(!composer()->toPlainText().isEmpty());
        attach();
        button("acpSend")->click();
        QTRY_VERIFY2(dialog->findChild<QLabel *>("acpArtworkPreview"), qPrintable(notice() + transcript().right(500)));
        QVERIFY(doc->modified());
        QCOMPARE(QImage(texture).pixelColor(0, 0), QColor(Qt::gray));
        QVERIFY(!QFileInfo::exists(root + "/assets/nova/textures/block/gem.png"));
        auto variant = button("acpArtworkVariant");
        QVERIFY(variant && variant->isEnabled());
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->findChild<QLineEdit *>("agentTextureName")->text(), "gem_variant");
            QCOMPARE(form->findChild<QComboBox *>("agentTextureOutput")->currentData().toString(), "review");
            auto attach = form->findChild<QCheckBox *>("agentIncludePixels");
            QVERIFY(attach->isChecked() && attach->text().contains("chat preview"));
            form->findChild<QPlainTextEdit *>("agentTaskBrief")->setPlainText("Add a gold edge");
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        variant->click();
        QVERIFY(composer()->toPlainText().contains("variant of the attached chat preview"));
        auto summary = dialog->findChild<QLabel *>("acpTaskSummary");
        QVERIFY(summary && summary->text().contains("Review in chat") && summary->text().contains("Chat reference"));
        QCOMPARE(button("acpTasks")->text(), "Edit task…");
        composer()->moveCursor(QTextCursor::Start);
        composer()->insertPlainText("Revised ");
        QVERIFY(summary->text().contains("Plain message"));
        composer()->undo();
        QVERIFY(summary->text().contains("Chat reference"));
        const auto edit = button("acpTasks");
        const auto initialWidth = edit->width();
        QTRY_VERIFY(edit->width() >= edit->sizeHint().width());
        QCOMPARE(initialWidth, edit->width());
        if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
            dialog->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-variant.png");
        QCOMPARE(dialog->findChildren<QLabel *>("acpArtworkPreview").size(), 1);
        button("acpSend")->click();
        QTRY_COMPARE(dialog->findChildren<QLabel *>("acpArtworkPreview").size(), 2);
        QVERIFY(!QFileInfo::exists(root + "/assets/nova/textures/block/gem_variant.png"));
        button("acpRevoke")->click();
        QVERIFY(!variant->isEnabled());
    }
    void mentionOpenAsset() {
        const auto texture = root + "/assets/nova/textures/block/plain.png";
        nova::Preferences preferences;
        preferences.projectPath = root;
        preferences.openDocuments = {texture};
        preferences.activeDocument = texture;
        QVERIFY(nova::Settings(qApp->property("settingsFile").toString()).save(preferences));
        open();
        QTRY_VERIFY(window->activeCanvas());
        startReadOnly();
        auto mention = dialog->findChild<QCheckBox *>("acpMentionAsset");
        QTRY_VERIFY(mention->isEnabled());
        mention->setChecked(true);
        ask("attached", "BLOCKS 2 text: The asset open in Nova Studio is assets/nova/textures/block/plain.png");
        QVERIFY(transcript().contains("You\nattached\n\nOpen asset: assets/nova/textures/block/plain.png"));
        for (const auto key : {"projectId", "generation", "assetId", "expectedRevision", "indexRevision",
                               "activeLayer", "width", "height", "selection"})
            QVERIFY2(transcript().contains(key), qPrintable(transcript().right(800)));
        QVERIFY(!transcript().contains("activeFrame") && !transcript().contains("pngBase64"));
        QVERIFY(!transcript().contains(root));
        prepareDrawing(false, false);
        button("acpSend")->click();
        QTRY_VERIFY(dialog->findChild<QLabel *>("acpArtworkPreview"));
        QVERIFY(!button("acpArtworkOpen")->isVisible());
        QVERIFY(!QFileInfo::exists(root + "/assets/nova/textures/block/gem.png"));
        QTRY_VERIFY(status().startsWith("Connected"));
        QTest::keyClick(composer(), Qt::Key_Up);
        composer()->moveCursor(QTextCursor::End);
        composer()->insertPlainText(" with gold trim");
        button("acpSend")->click();
        QTRY_COMPARE(dialog->findChildren<QLabel *>("acpArtworkPreview").size(), 2);
        button("acpRevoke")->click();
        QVERIFY(!button("acpTasks")->isEnabled());
    }

    // Past the character budget the oldest rows go, so a long session's memory stays bounded.
    void transcriptBudgetEvictsOldest() {
        using Conversation = nova::AgentConversation;
        Conversation conversation(nullptr);
        conversation.add(Conversation::Speaker::You, "first question");
        const QString chunk(150'000, 'r');
        for (int i = 0; i < 16; ++i) {
            conversation.add(Conversation::Speaker::Thinking, chunk);
            conversation.add(Conversation::Speaker::You, QString("question %1").arg(i));
        }
        conversation.finishTurn();
        qsizetype kept = 0;
        QStringList texts;
        for (auto body : conversation.findChildren<QTextEdit *>()) {
            kept += body->toPlainText().size();
            texts << body->toPlainText();
        }
        QVERIFY2(kept <= Conversation::CharacterBudget, qPrintable(QString::number(kept)));
        QVERIFY(!texts.contains("first question"));
        QVERIFY(texts.contains("question 15"));
    }

    void drawFromAssetsBeforeStartingAgent() {
        const QString folder = "assets/nova/textures/item";
        QVERIFY(QDir().mkpath(root + '/' + folder));
        QVERIFY(QFile::copy(root + "/assets/nova/textures/block/plain.png", root + '/' + folder + "/apple.png"));
        const auto files = fingerprint(root);
        QElapsedTimer timer;
        timer.start();
        window = std::make_unique<nova::Window>(root, QString{}, timer);
        window->show();
        auto tree = window->findChild<QTreeView *>("assetTree");
        auto model = window->findChild<nova::AssetModel *>();
        auto proxy = qobject_cast<QSortFilterProxyModel *>(tree->model());
        QVERIFY(model && proxy);
        QTRY_VERIFY(model->indexFor(folder).isValid());
        window->findChild<QPushButton *>("assetModeTree")->click();
        tree->expandAll();
        const auto target = proxy->mapFromSource(model->indexFor(folder));
        tree->scrollTo(target);
        QTRY_VERIFY(tree->visualRect(target).isValid());
        const auto launch = [&] {
            QTimer::singleShot(40, window.get(), [] {
                auto menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                QVERIFY(menu);
                auto draw = menu->findChild<QAction *>("agentDrawInFolder");
                if (!draw)
                    menu->close();
                QVERIFY(draw);
                menu->setActiveAction(draw);
                QTest::keyClick(menu, Qt::Key_Return);
            });
            emit tree->customContextMenuRequested(tree->visualRect(target).center());
        };
        QTimer::singleShot(150, window.get(), [&] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->findChild<QComboBox *>("agentTextureFolder")->currentData().toString(), folder);
            QCOMPARE(form->findChild<QComboBox *>("agentTextureOutput")->currentData().toString(), "review");
            form->findChild<QLineEdit *>("agentTextureName")->setText("pearl");
            form->findChild<QPlainTextEdit *>("agentTaskBrief")->setPlainText("A silver pearl");
            form->findChild<QSpinBox *>("agentTextureWidth")->setValue(3);
            form->findChild<QSpinBox *>("agentTextureHeight")->setValue(2);
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        launch();
        dialog = window->findChild<QDialog *>("acpSessionDialog");
        QVERIFY(dialog);
        const auto draft = composer()->toPlainText();
        QVERIFY2(draft.contains("nova:item/pearl") && draft.endsWith("A silver pearl"), qPrintable(draft));
        QVERIFY(!session() && !button("acpSend")->isEnabled());
        QCOMPARE(service()->permission(), "Disabled");
        launch();
        QVERIFY(notice().contains("Your message"));
        QCOMPARE(composer()->toPlainText(), draft);
        auto picker = dialog->findChild<QComboBox *>("acpAgentPicker");
        picker->setCurrentIndex(picker->findData("custom"));
        dialog->findChild<QLineEdit *>("acpAgentPath")->setText(agent());
        startReadOnly();
        QVERIFY(transcript().isEmpty());
        QCOMPARE(composer()->toPlainText(), draft);
        button("acpSend")->click();
        QTRY_VERIFY(dialog->findChild<QLabel *>("acpArtworkPreview"));
        QCOMPARE(fingerprint(root), files);
    }
    void welcomeShortcutsFollowActiveTab() {
        const QString texture = "assets/nova/textures/block/plain.png";
        const QString model = "assets/nova/models/block/plain.json";
        write(root + '/' + model, R"({"parent":"minecraft:block/cube_all","textures":{"all":"nova:block/plain"}})");
        nova::Preferences preferences;
        preferences.projectPath = root;
        preferences.openDocuments = {root + '/' + texture, root + '/' + model};
        preferences.activeDocument = root + '/' + texture;
        QVERIFY(nova::Settings(qApp->property("settingsFile").toString()).save(preferences));
        open();
        auto tabs = window->findChild<QTabWidget *>("editorTabs");
        auto active = dialog->findChild<QLabel *>("acpWelcomeAsset");
        auto paint = button("acpStartRetexture");
        auto related = button("acpStartRelated");
        QVERIFY(tabs && active && paint && related);
        QVERIFY(!paint->isVisible() && !related->isVisible());
        QTRY_COMPARE(tabs->count(), 2);
        QTRY_VERIFY(window->activeCanvas());
        startReadOnly();
        QTRY_VERIFY(paint->isVisible() && related->isVisible());
        QVERIFY(active->text().contains(texture));
        composer()->setPlainText("Keep the stone edges");
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { form->reject(); });
            QCOMPARE(form->findChild<QComboBox *>("agentTaskKind")->currentText(), "Retexture the open texture");
            QCOMPARE(form->findChild<QPlainTextEdit *>("agentTaskBrief")->toPlainText(), "Keep the stone edges");
            QVERIFY(!form->findChild<QCheckBox *>("agentIncludePixels")->isChecked());
        });
        paint->click();
        QCOMPARE(composer()->toPlainText(), "Keep the stone edges");
        tabs->setCurrentIndex(1 - tabs->currentIndex());
        QTRY_VERIFY(active->text().contains(model));
        QVERIFY(!paint->isVisible() && related->isVisible());
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->findChild<QComboBox *>("agentTaskKind")->currentText(), "Find related assets");
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        related->click();
        QVERIFY(composer()->toPlainText().contains(model));
        QVERIFY(composer()->toPlainText().endsWith("Keep the stone edges"));
        QVERIFY(!related->isVisible() && transcript().isEmpty());
        tabs->setCurrentIndex(1 - tabs->currentIndex());
        const auto prepared = composer()->toPlainText();
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->findChild<QComboBox *>("agentTaskKind")->currentText(), "Find related assets");
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        button("acpTasks")->click();
        QCOMPARE(composer()->toPlainText(), prepared);
        QVERIFY(dialog->findChild<QCheckBox *>("acpMentionAsset")->toolTip().contains(model));
        composer()->clear();
        QVERIFY(paint->isVisible() && related->isVisible());
        button("acpRevoke")->click();
        QVERIFY(!active->isVisible() && !paint->isVisible() && !related->isVisible());
    }
    void retextureSelectedTabAndLayer() {
        const QString first = "assets/nova/textures/block/plain.png";
        const QString second = "assets/nova/textures/block/other.png";
        QImage image(8, 4, QImage::Format_RGBA8888);
        image.fill(Qt::darkBlue);
        QVERIFY(image.save(root + '/' + second));
        nova::Preferences preferences;
        preferences.projectPath = root;
        preferences.openDocuments = {root + '/' + first, root + '/' + second};
        preferences.activeDocument = root + '/' + first;
        QVERIFY(nova::Settings(qApp->property("settingsFile").toString()).save(preferences));
        open();
        auto tabs = window->findChild<QTabWidget *>("editorTabs");
        QTRY_COMPARE(tabs->count(), 2);
        startReadOnly();
        composer()->setPlainText("Paint the edges");
        QTimer::singleShot(50, dialog, [=] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            auto target = form->findChild<QComboBox *>("agentTaskTarget");
            QVERIFY(target && target->isVisible());
            QCOMPARE(target->currentData().toString(), first);
            auto attach = form->findChild<QCheckBox *>("agentIncludePixels");
            attach->click();
            QVERIFY(attach->isChecked());
            target->setCurrentIndex(target->findData(second));
            QVERIFY(!attach->isChecked());
            auto mode = form->findChild<QComboBox *>("agentRetextureOutput");
            mode->setCurrentIndex(mode->findData("overlay"));
            QVERIFY(form->findChild<QLabel *>("agentTaskInfo")->text().contains("8 × 4"));
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        button("acpStartRetexture")->click();
        const auto request = composer()->toPlainText();
        QVERIFY(request.contains(second) && !request.contains(first));
        QCOMPARE(window->activeCanvas()->document->path, root + '/' + first);
        tabs->setCurrentIndex(1 - tabs->currentIndex());
        const auto doc = window->activeCanvas()->document;
        QCOMPARE(doc->path, root + '/' + second);
        QVERIFY(doc->editLayer({nova::LayerCommand::Add, {}, "Highlights"}));
        button("acpSend")->click();
        QVERIFY2(notice().contains("layer"), qPrintable(notice()));
        QCOMPARE(composer()->toPlainText(), request);
        QVERIFY(transcript().isEmpty());
        QTimer::singleShot(50, dialog, [=] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->findChild<QComboBox *>("agentTaskTarget")->currentData().toString(), second);
            QVERIFY(form->findChild<QLabel *>("agentTaskInfo")->text().contains("Highlights"));
            if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
                form->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-target.png");
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        button("acpTasks")->click();
        button("acpSend")->click();
        QTRY_VERIFY(transcript().contains(second));
        QVERIFY(!transcript().contains(first));
    }
    void startTaskFromConversation() {
        open();
        auto draw = button("acpStartDrawing");
        auto recolour = button("acpStartRecolour");
        auto check = button("acpStartCheck");
        QVERIFY(draw && recolour && check && !draw->isVisible());
        startReadOnly();
        QTRY_VERIFY(draw->isVisible() && recolour->isVisible() && check->isVisible());
        auto icon = dialog->findChild<QLabel *>("acpWelcomeIcon");
        auto hint = dialog->findChild<QLabel *>("acpWelcomeText");
        QVERIFY(icon && hint);
        QTRY_VERIFY(icon->geometry().bottom() < hint->geometry().top());
        QTRY_VERIFY(hint->mapTo(dialog, hint->rect().bottomLeft()).y() < draw->mapTo(dialog, QPoint{}).y());
        if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
            dialog->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-tasks.png");
        composer()->setPlainText("Focus on missing textures");
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->findChild<QComboBox *>("agentTaskKind")->currentText(), "Check this pack for problems");
            QCOMPARE(form->findChild<QPlainTextEdit *>("agentTaskBrief")->toPlainText(), "Focus on missing textures");
            form->findChild<QPushButton *>("agentTaskInsert")->click();
        });
        check->click();
        QVERIFY(composer()->toPlainText().endsWith("Focus on missing textures"));
        QCOMPARE(button("acpTasks")->text(), "Edit task…");
        QVERIFY(!check->isVisible() && transcript().isEmpty());
        composer()->clear();
        QVERIFY(check->isVisible());
        button("acpRevoke")->click();
        QVERIFY(!draw->isVisible() && !check->isVisible());
    }
    void carryDrawingIntoEditing() {
        QImage image(3, 2, QImage::Format_RGBA8888);
        image.fill(Qt::transparent);
        image.setPixelColor(1, 0, QColor(50, 136, 187, 160));
        image.setPixelColor(2, 1, QColor(220, 103, 24, 142));
        QBuffer buffer;
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(image.save(&buffer, "PNG"));
        qputenv("FAKE_ACP_DRAWING_PNG", buffer.data().toBase64());
        auto clear = qScopeGuard([] { qunsetenv("FAKE_ACP_DRAWING_PNG"); });
        open();
        dialog->findChild<QLineEdit *>("acpAgentArguments")->setText("--no-load");
        startReadOnly();
        const auto grant = service()->grantSerial();
        prepareDrawing(false, false);
        composer()->moveCursor(QTextCursor::End);
        composer()->insertPlainText(". Send the PNG in JSON");
        button("acpSend")->click();
        QTRY_VERIFY(button("acpUseDrawingWithEditing") && button("acpUseDrawingWithEditing")->isEnabled());
        auto upgrade = button("acpUseDrawingWithEditing");
        auto original = button("acpArtworkVariant");
        const auto count = window->documents().all().size();
        const auto requests = transcript().count("A tiny blue gemstone");
        QVERIFY(requests > 0);
        {
            Answer cancel(QMessageBox::Cancel);
            upgrade->click();
            QCOMPARE(cancel.title, "Allow agent editing?");
            QVERIFY(cancel.text.contains("selected preview"));
        }
        QCOMPARE(service()->grantSerial(), grant);
        QCOMPARE(service()->permission(), "Read-only");
        QVERIFY(original->isEnabled() && upgrade->isEnabled());
        {
            Answer yes(QMessageBox::Yes);
            upgrade->click();
        }
        QTRY_VERIFY_WITH_TIMEOUT(service()->clientConnected() && service()->permission() == "Editing allowed", 20000);
        QTRY_COMPARE(dialog->findChildren<QPushButton *>("acpArtworkOpen").size(), 2);
        auto draft = dialog->findChildren<QPushButton *>("acpArtworkOpen").last();
        QTRY_VERIFY(draft->isVisible() && draft->isEnabled());
        QVERIFY(service()->grantSerial() != grant);
        QVERIFY(!original->isEnabled() && !upgrade->isEnabled());
        QCOMPARE(transcript().count("A tiny blue gemstone"), requests);
        QCOMPARE(window->documents().all().size(), count);
        QVERIFY(!QFileInfo::exists(root + "/assets/nova/textures/block/gem.png"));
        draft->click();
        QTRY_COMPARE(window->documents().all().size(), count + 1);
        const auto doc = window->activeCanvas()->document;
        QCOMPARE(doc->image.size(), QSize(3, 2));
        QCOMPARE(doc->image, image);
        QCOMPARE(doc->image.pixelColor(1, 0), QColor(50, 136, 187, 160));
        QCOMPARE(doc->image.pixelColor(0, 0).alpha(), 0);
        QVERIFY(doc->modified() && !QFileInfo::exists(doc->path));
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { form->reject(); });
            form->findChild<QComboBox *>("agentTaskKind")->setCurrentText("Recolour a set of textures");
            form->findChild<QComboBox *>("agentTargetScope")->setCurrentText("Open tabs");
            form->findChild<QLineEdit *>("agentTargetFilter")->setText("gem");
            auto list = form->findChild<QListView *>("agentTargetList");
            QTRY_COMPARE(list->model()->rowCount(), 1);
            QCOMPARE(list->model()->index(0, 0).data().toString(), "nova:block/gem");
        });
        button("acpTasks")->click();
        QVERIFY(!QFileInfo::exists(doc->path));
    }
    void drawingWithoutBridge() {
        qputenv("FAKE_ACP_SKIP_MCP", "1");
        open();
        Answer yes(QMessageBox::Yes);
        button("acpStart")->click();
        QTRY_VERIFY_WITH_TIMEOUT(status().startsWith("Connected"), 15000);
        QVERIFY(!service()->clientConnected() && !button("acpEditing")->isEnabled());
        QVERIFY(button("acpStartDrawing")->isVisible());
        QVERIFY(!button("acpStartRecolour")->isVisible() && !button("acpStartCheck")->isVisible());
        QVERIFY(!button("acpStartRetexture")->isVisible() && !button("acpStartRelated")->isVisible());
        prepareDrawing(false, false);
        QTimer::singleShot(50, dialog, [] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { form->reject(); });
            QCOMPARE(form->findChild<QComboBox *>("agentTaskKind")->count(), 1);
            QVERIFY(form->findChild<QLabel *>("agentTaskInfo")->text().contains("Chat preview only"));
            QVERIFY(!form->findChild<QCheckBox *>("agentIncludePixels")->isVisible());
        });
        button("acpTasks")->click();
        button("acpSend")->click();
        QTRY_VERIFY(dialog->findChild<QLabel *>("acpArtworkPreview"));
        QVERIFY(!button("acpArtworkOpen")->isVisible());
        QVERIFY(!button("acpUseDrawingWithEditing")->isVisible());
        QVERIFY(button("acpArtworkVariant")->isEnabled());
        QVERIFY(!service()->clientConnected());
        QVERIFY(!QFileInfo::exists(root + "/assets/nova/textures/block/gem.png"));
        button("acpRevoke")->click();
        QVERIFY(!button("acpTasks")->isEnabled());
        QVERIFY(!button("acpArtworkVariant")->isEnabled());
    }

    // The grant accepts only a bridge started by the Nova-launched agent; others do not consume it.
    void foreignClientRefused() {
        qputenv("FAKE_ACP_SKIP_MCP", "1");
        open();
        Answer yes(QMessageBox::Yes);
        button("acpStart")->click();
        QTRY_VERIFY_WITH_TIMEOUT(status().startsWith("Connected"), 15000);
        const auto code = service()->connectionCode();
        QVERIFY(!code.isEmpty());
        QProcess outsider;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("NOVA_MCP_CODE", code);
        outsider.setProcessEnvironment(env);
        outsider.start(bridge());
        QVERIFY(outsider.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(service()->error().contains("outside this agent session"), 10000);
        QVERIFY(!service()->clientConnected());
        QCOMPARE(service()->connectionCode(), code); // still offered to the agent's own bridge
        outsider.closeWriteChannel();
        QVERIFY(outsider.waitForFinished(5000));
    }

    // Revoke ends Nova access but not the agent; a project switch ends the session and its processes.
    void revokeAndProjectSwitch() {
        open();
        startReadOnly();
        auto resume = window->findChild<QToolButton *>("acpResumeSession");
        QVERIFY(resume && !resume->isVisible());
        composer()->setPlainText("Remember this draft");
        button("acpReturnToEditor")->click();
        QVERIFY(!dialog->isVisible() && resume->isVisible());
        QVERIFY(resume->text().contains("Read-only"));
        window->findChild<QAction *>("acpSession")->trigger();
        QVERIFY(dialog->isVisible() && !resume->isVisible());
        QCOMPARE(composer()->toPlainText(), "Remember this draft");
        QVERIFY(service()->clientConnected());
        composer()->clear();
        auto tree = session()->processTree();
        QVERIFY(!tree.isEmpty()); // the bridge
        button("acpRevoke")->click();
        QCOMPARE(service()->status(), "Disabled");
        QTRY_VERIFY(dialog->findChild<QLabel *>("acpAccess")->text().startsWith("Revoked"));
        ask("call nova.assets.list {}", "RESULT error");
        QVERIFY(status().startsWith("Connected")); // the agent keeps running without Nova's tools
        button("acpStop")->click();
        QTRY_VERIFY_WITH_TIMEOUT(status().startsWith("Ended"), 10000);
        expectTreeGone(tree);

        startReadOnly();
        tree = session()->processTree();
        prepareDrawing(false, false);
        auto path = window->findChild<QLineEdit *>("projectPath");
        QVERIFY(path);
        path->setText(other);
        QTest::keyClick(path, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(status().contains("The project changed."), 10000);
        QCOMPARE(service()->status(), "Disabled");
        QCOMPARE(composer()->toPlainText(), "A tiny blue gemstone");
        QCOMPARE(button("acpTasks")->text(), "Tasks…");
        expectTreeGone(tree);
    }

    // A crashing agent loses the grant, and Nova ends the processes it left behind.
    void crashCleansUp() {
        open();
        startReadOnly();
        ask("spawn", "SPAWNED ");
        const auto pid = transcript().section("SPAWNED ", 1).section('\n', 0, 0).trimmed().toLongLong();
        QVERIFY(alive(pid));
        QTRY_VERIFY(session()->processTree().size() >= 2);
        const auto tree = session()->processTree();
        composer()->setPlainText("crash");
        button("acpSend")->click();
        QTRY_VERIFY_WITH_TIMEOUT(status().contains("code 3"), 10000);
        QVERIFY(status().contains("Show agent output"));
        const auto toggle = dialog->findChild<QToolButton *>("acpOutputToggle");
        const auto output = dialog->findChild<QPlainTextEdit *>("acpAgentOutput");
        QVERIFY(toggle && output && !output->isVisible());
        toggle->click();
        QTRY_VERIFY(output->isVisible());
        const auto tail = output->toPlainText();
        QVERIFY(tail.contains("Scripted failure: missing dependency."));
        QVERIFY(!tail.contains("discarded startup message") && !tail.contains("[31m"));
        QVERIFY(session()->agentOutput().toUtf8().size() <= nova::acp::Session::OutputLimit);
        QCOMPARE(service()->status(), "Disabled");
        QVERIFY(service()->connectionCode().isEmpty());
        expectTreeGone(tree);
        QVERIFY(!alive(pid));
    }

    // Cancel ends the turn; the agent's own permission requests are shown and answered by the user.
    void cancelAndPermission() {
        open();
        startReadOnly();
        composer()->setPlainText("wait");
        button("acpSend")->click();
        QTRY_VERIFY(button("acpCancel")->isEnabled());
        button("acpCancel")->click();
        QTRY_COMPARE_WITH_TIMEOUT(notice(), QString("You cancelled the agent's turn."), 10000);
        QVERIFY(dialog->findChild<QLabel *>("acpNotice")->isVisible());
        composer()->setPlainText("ask");
        button("acpSend")->click();
        QTRY_VERIFY(button("acpPermissionReject") && button("acpPermissionReject")->isVisible());
        QVERIFY(dialog->findChild<QLabel *>("acpPermission")->text().contains("notes.txt"));
        button("acpPermissionReject")->click();
        QTRY_VERIFY_WITH_TIMEOUT(transcript().contains("PERMISSION selected no"), 10000);
    }

    void permissionQueueHonorsEveryOption() {
        open();
        startReadOnly();
        composer()->setPlainText("ask-queue");
        button("acpSend")->click();
        const auto summary = dialog->findChild<QLabel *>("acpPermission");
        const auto count = dialog->findChild<QLabel *>("acpPermissionCount");
        QVERIFY(summary && count);
        QTRY_COMPARE(count->text(), "2 pending");
        QVERIFY(summary->text().contains("notes.txt"));
        const auto allowAlways = button("acpPermissionAllowAlways");
        QTRY_VERIFY(allowAlways && allowAlways->isVisible());
        allowAlways->click();
        QTRY_VERIFY(summary->text().contains("draft.txt"));
        QTRY_VERIFY(button("acpPermissionRejectAlways") && button("acpPermissionRejectAlways")->isVisible());
        button("acpPermissionRejectAlways")->click();
        QTRY_VERIFY(transcript().contains("PERMISSION selected yes-always perm-1"));
        QTRY_VERIFY(transcript().contains("PERMISSION selected no-always perm-2"));
        QVERIFY(!dialog->findChild<QWidget *>("acpPermissionCard")->isVisible());
        QCOMPARE(service()->permission(), "Read-only");
    }

    // "Allow for this session" answers "allow once" for that tool kind until the session ends.
    void permissionAllowedForSession() {
        open();
        startReadOnly();
        composer()->setPlainText("ask-queue");
        button("acpSend")->click();
        const auto card = dialog->findChild<QWidget *>("acpPermissionCard");
        QTRY_COMPARE(dialog->findChild<QLabel *>("acpPermissionCount")->text(), "2 pending");
        QTRY_VERIFY2(button("acpPermissionAllowSession") && button("acpPermissionAllowSession")->isVisible(),
                     qPrintable([card] {
                         QStringList names;
                         for (auto b : card->findChildren<QPushButton *>())
                             names << b->objectName() + '=' + b->text() + (b->isVisible() ? "" : " (hidden)");
                         return names.join(" | ");
                     }()));
        const auto allowSession = button("acpPermissionAllowSession");
        QCOMPARE(allowSession->text(), "Allow file edits for this session");
        allowSession->click();
        // The queued edit is answered as well.
        QTRY_VERIFY_WITH_TIMEOUT(transcript().contains("PERMISSION selected yes perm-1"), 10000);
        QTRY_VERIFY(transcript().contains("PERMISSION selected yes perm-2"));
        QVERIFY(!card->isVisible());
        composer()->setPlainText("ask");
        QTRY_VERIFY(button("acpSend")->isEnabled()); // the previous turn has ended
        button("acpSend")->click();
        QTRY_COMPARE_WITH_TIMEOUT(transcript().count("PERMISSION selected yes perm-1"), 2, 10000);
        QVERIFY(!card->isVisible());
        // Another kind still asks.
        composer()->setPlainText("ask-command");
        QTRY_VERIFY(button("acpSend")->isEnabled()); // the previous turn has ended
        button("acpSend")->click();
        QTRY_VERIFY(card->isVisible());
        QTRY_VERIFY(button("acpPermissionAllowSession") &&
                    button("acpPermissionAllowSession")->text() == "Allow commands for this session");
        button("acpPermissionReject")->click();
        QTRY_VERIFY_WITH_TIMEOUT(transcript().contains("PERMISSION selected no perm-1"), 10000);
        // A new session asks again.
        button("acpStop")->click();
        QTRY_VERIFY_WITH_TIMEOUT(status().startsWith("Ended"), 10000);
        startReadOnly();
        composer()->setPlainText("ask");
        button("acpSend")->click();
        QTRY_VERIFY(card->isVisible() && button("acpPermissionAllowSession"));
        button("acpPermissionReject")->click();
    }

    // Stop ends the agent and everything it started, and revokes the grant.
    void stopEndsTree() {
        open();
        startReadOnly();
        const auto tree = session()->processTree();
        button("acpStop")->click();
        QTRY_VERIFY_WITH_TIMEOUT(status().startsWith("Ended"), 10000);
        QVERIFY(status().contains("Stopped by you."));
        QCOMPARE(service()->status(), "Disabled");
        expectTreeGone(tree);
    }

    // Editing needs its own consent after a connected read-only session, and writes only into the
    // authorized synthetic pack.
    void editingAfterSeparateConsent() {
        open();
        QVERIFY(!button("acpEditing")->isEnabled());
        startReadOnly();
        QTRY_VERIFY(button("acpEditing")->isEnabled());
        const auto outside = fingerprint(other);
        ask("remember blue-otter", "REMEMBERED blue-otter");
        ask("cwd", "CWD ");
        const auto folder = transcript().section("CWD ", -1).section('\n', 0, 0);
        QVERIFY(!folder.isEmpty());
        {
            Answer yes(QMessageBox::Yes);
            button("acpEditing")->click();
            QTRY_VERIFY(!yes.title.isEmpty());
            QCOMPARE(yes.title, "Allow agent editing?");
            QVERIFY(yes.text.contains("Project: Synthetic Pack"));
            QVERIFY(yes.text.contains("save"));
            QVERIFY(yes.text.contains("continue this conversation"));
        }
        QTRY_VERIFY_WITH_TIMEOUT(service()->clientConnected() && service()->permission() == "Editing allowed", 20000);
        QTRY_VERIFY_WITH_TIMEOUT(status().startsWith("Connected"), 15000);
        // session/load continued the conversation in the same folder; its replay is not shown twice.
        QVERIFY(session()->resumed());
        ask("recall", "RECALL blue-otter");
        QCOMPARE(transcript().count("REMEMBERED blue-otter"), 1);
        ask("cwd", "CWD ");
        QCOMPARE(transcript().section("CWD ", -1).section('\n', 0, 0), folder);
        ask("call nova.project.info {}", "RESULT ok");
        const auto revision = transcript().section("\"indexRevision\":\"", 1).section('"', 0, 0);
        QVERIFY(!revision.isEmpty());
        ask(QString("call nova.asset.create {\"indexRevision\":\"%1\",\"namespace\":\"nova\",\"path\":\"block/agent_made\",\"conflictPolicy\":\"reject\",\"parameters\":{\"command\":\"texture\",\"width\":16,\"height\":16,\"layerName\":\"Base\",\"fill\":\"#336699\",\"pixelFormat\":\"rgba8888\"}}").arg(revision),
            "RESULT ok");
        ask("call nova.drafts.save_all {}", "RESULT ok");
        QTRY_VERIFY(QFileInfo::exists(root + "/assets/nova/textures/block/agent_made.png"));
        prepareDrawing(true, false);
        prepareDrawing(true, true);
        ask(composer()->toPlainText(), "RESULT ok");
        const QImage gem(root + "/assets/nova/textures/block/gem.png");
        QCOMPARE(gem.size(), QSize(3, 2));
        QCOMPARE(gem.pixelColor(1, 0), QColor("#112233"));
        QCOMPARE(gem.pixelColor(0, 0), QColor(Qt::transparent));
        auto createSet = button("acpCreatedTextureAction");
        QVERIFY(createSet && createSet->isEnabled());
        QCOMPARE(createSet->text(), "Create set…");
        QTRY_VERIFY(service()->agentContext("assets/nova/textures/block/gem.png").contains("assetId"));
        bool linked = false;
        QTimer::singleShot(50, dialog, [&] {
            auto form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(form);
            auto close = qScopeGuard([form] { if (form->isVisible()) form->reject(); });
            QCOMPARE(form->objectName(), "createAssetDialog");
            QCOMPARE(form->findChild<QLineEdit *>("assetIdentifier")->text(), "nova:gem");
            QCOMPARE(form->findChild<QLineEdit *>("assetReference")->text(), "nova:block/gem");
            QVERIFY(form->findChild<QCheckBox *>("reuseTexture")->isChecked());
            auto apply = form->findChild<QPushButton *>("createAssetApply");
            QTRY_VERIFY(apply->isEnabled());
            form->findChild<QComboBox *>("assetAfterCreate")->setCurrentText("Keep current tab");
            apply->click();
            linked = true;
        });
        createSet->click();
        QVERIFY2(linked, qPrintable(notice()));
        QVERIFY(QFileInfo::exists(root + "/assets/nova/models/block/gem.json"));
        QVERIFY(QFileInfo::exists(root + "/assets/nova/blockstates/gem.json"));
        QCOMPARE(QImage(root + "/assets/nova/textures/block/gem.png"), gem);
        auto colours = window->findChild<nova::ColorPanel *>();
        QVERIFY(colours && colours->createPalette("Private project palette", {qRgba(50, 136, 187, 160), qRgb(4, 5, 6)}));
        prepareDrawing(true, false, true);
        QVERIFY(composer()->toPlainText().contains("2 supplied colours"));
        const auto before = window->documents().all().size();
        button("acpSend")->click();
        QTRY_VERIFY(button("acpArtworkOpen") && button("acpArtworkOpen")->isEnabled());
        QCOMPARE(window->documents().all().size(), before);
        auto preview = dialog->findChild<QLabel *>("acpArtworkPreview");
        QTRY_VERIFY(preview->height() >= 112);
        QTRY_COMPARE(preview->visibleRegion().boundingRect().height(), preview->height());
        QTRY_COMPARE(button("acpArtworkOpen")->visibleRegion().boundingRect().height(), button("acpArtworkOpen")->height());
        QTextEdit *promptBody = nullptr;
        for (auto body : messages())
            if (body->accessibleName() == "You" && body->toPlainText().contains("2 supplied colours"))
                promptBody = body;
        QVERIFY(promptBody);
        // The transcript wraps again when the new card introduces a scrollbar.
        QTRY_VERIFY(promptBody->geometry().bottom() < promptBody->parentWidget()->height());
        QTRY_COMPARE(promptBody->verticalScrollBar()->maximum(), 0);
        if (qEnvironmentVariableIsSet("NOVA_AGENT_EVIDENCE"))
            dialog->grab().save(qEnvironmentVariable("NOVA_AGENT_EVIDENCE") + "/agent-review.png");
        button("acpArtworkOpen")->click();
        QVERIFY2(!button("acpArtworkOpen")->isEnabled(), qPrintable(notice()));
        QTRY_COMPARE(window->documents().all().size(), before + 1);
        const auto sketch = window->activeCanvas()->document;
        QVERIFY(sketch->path.endsWith("/textures/block/sketch.png"));
        QCOMPARE(sketch->image.pixelColor(1, 0), QColor(50, 136, 187, 160));
        QCOMPARE(sketch->image.pixelColor(1, 1), QColor(4, 5, 6));
        QVERIFY(sketch->modified());
        QVERIFY(!QFileInfo::exists(sketch->path));
        button("acpReviewChanges")->click();
        auto viewer = dialog->findChild<QDialog *>("acpChangesDialog");
        QVERIFY(viewer && viewer->isVisible());
        auto list = viewer->findChild<QListWidget *>("changesetEntries");
        auto closeDraft = viewer->findChild<QPushButton *>("changesetReject");
        QVERIFY(list && closeDraft);
        QCOMPARE(list->count(), 3);
        for (int row = 0; row < list->count(); ++row) {
            list->setCurrentRow(row);
            QCOMPARE(closeDraft->isEnabled(), list->currentItem()->text().endsWith("/sketch.png"));
        }
        QCOMPARE(closeDraft->text(), "Close draft…");
        {
            Answer cancel(QMessageBox::Cancel);
            closeDraft->click();
            QCOMPARE(cancel.title, "Unsaved texture");
        }
        QCOMPARE(list->count(), 3);
        QCOMPARE(window->documents().all().size(), before + 1);
        {
            Answer discard(QMessageBox::Discard);
            closeDraft->click();
            QCOMPARE(discard.title, "Unsaved texture");
        }
        QCOMPARE(list->count(), 2);
        QCOMPARE(window->documents().all().size(), before);
        QVERIFY(!QFileInfo::exists(sketch->path));
        QVERIFY(QFileInfo::exists(root + "/assets/nova/textures/block/gem.png"));
        viewer->close();
        QCOMPARE(fingerprint(other), outside);
    }

    // An agent without session/load gets a new session, and the consent says it forgets.
    void editingWithoutLoadStartsAfresh() {
        open();
        dialog->findChild<QLineEdit *>("acpAgentArguments")->setText("--no-load");
        startReadOnly();
        ask("remember blue-otter", "REMEMBERED blue-otter");
        QTRY_VERIFY(button("acpEditing")->isEnabled());
        {
            Answer yes(QMessageBox::Yes);
            button("acpEditing")->click();
            QTRY_VERIFY(yes.text.contains("does not remember this conversation"));
        }
        QTRY_VERIFY_WITH_TIMEOUT(service()->clientConnected() && service()->permission() == "Editing allowed", 20000);
        QTRY_VERIFY_WITH_TIMEOUT(status().startsWith("Connected"), 15000);
        QVERIFY(!session()->resumed());
        ask("recall", "RECALL");
        QVERIFY(!transcript().section("RECALL", -1).contains("blue-otter"));
        QVERIFY(transcript().contains("REMEMBERED blue-otter")); // the earlier messages stay on screen
    }

    // Connection codes never reach the agent: not in its environment, the session request or the window.
    void secretsStayInNova() {
        qputenv("NOVA_MCP_CODE", "secret-code-that-must-not-leak");
        open();
        startReadOnly();
        ask("env", "ENV NOVA_MCP_CODE=absent");
        QVERIFY(!transcript().contains("secret-code-that-must-not-leak"));
        qunsetenv("NOVA_MCP_CODE");
        const auto server = nova::acp::stdioServer("nova", bridge());
        QCOMPARE(server["env"].toArray().size(), 0);
        QVERIFY(!server.contains("type"));
        QVERIFY(QFileInfo(server["command"].toString()).isAbsolute());
        QString problem;
        QVERIFY(!nova::acp::acceptableExecutable("C:/Windows/System32/cmd.cmd", &problem));
        QVERIFY(!nova::acp::acceptableExecutable("opencode.exe", &problem));
    }
};

QTEST_MAIN(AcpSessionTest)
#include "acp_session_test.moc"
