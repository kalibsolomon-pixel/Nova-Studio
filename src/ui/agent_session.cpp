// SPDX-License-Identifier: GPL-3.0-or-later
// ACP prototype: Nova starts one agent (OpenCode's "opencode acp", or another ACP agent .exe), attaches
// Nova's MCP bridge to the agent session, and keeps the grant under Nova's control. Read-only by
// default; editing needs a separate confirmation after a read-only session has connected. The grant
// accepts only a bridge started by this agent, and ends with the session, a revoke or a project switch.
#include "window.h"
#include "changeset.h"
#include "changeset_review.h"
#include "clients.h"
#include "service.h"
#include "agent_client.h"
#include "agent_conversation.h"
#include "agent_tasks.h"
#include "texture_edit.h"
#include "panels.h"
#include "theme.h"
#include <algorithm>
#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QDialog>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QStatusBar>
#include <QSet>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStyle>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <QToolButton>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>

namespace nova {
namespace clients = mcp::clients;
namespace {
struct AgentChoice {
    QString id, name;
    QStringList commands; // the current adapter's command first, then commands of retired packages
    QStringList arguments;
    QString package, install, signIn; // package: what `install` installs, as the user knows it
    QStringList retired; // npm packages replaced by `package`; they no longer receive updates
    QString replaced, replacedName; // a predecessor's command, found only to explain the replacement
};
const QList<AgentChoice> agentChoices{
    {"opencode", "OpenCode", {"opencode"}, {"acp"}, "opencode-ai", "npm install -g opencode-ai", "opencode auth login", {}},
    {"claude", "Claude Code", {"claude-agent-acp", "claude-code-acp"}, {}, "@agentclientprotocol/claude-agent-acp",
     "npm install -g @agentclientprotocol/claude-agent-acp", "claude, then /login",
     {"@zed-industries/claude-agent-acp", "@zed-industries/claude-code-acp"}},
    {"codex", "Codex", {"codex-acp"}, {}, "@agentclientprotocol/codex-acp", "npm install -g @agentclientprotocol/codex-acp",
     "codex login", {"@zed-industries/codex-acp"}},
    // Google replaced Gemini CLI with Antigravity CLI for individual accounts; Gemini CLI now refuses them.
    {"antigravity", "Google Antigravity", {"agy"}, {"acp"}, "Antigravity CLI", "winget install Google.AntigravityCLI",
     "agy acp --login", {}, "gemini", "Gemini CLI"},
    {"custom", "Custom", {}, {}, {}, {}, {}, {}},
};
// Earlier releases saved these agent ids.
QString currentAgentId(const QString &id) { return id == "gemini" ? "antigravity" : id; }
struct Detection {
    QString path, retired; // retired: the replaced npm package this launcher still runs
    QString replaced;      // the predecessor's launcher, when the agent itself is missing
};
Detection detect(const AgentChoice &choice) {
    for (const auto &command : choice.commands) {
        const auto path = acp::findAgentExecutable(command);
        if (path.isEmpty())
            continue;
        const auto script = QDir::fromNativeSeparators(acp::resolveAgentProgram(path, {}).arguments.value(0));
        for (const auto &package : choice.retired)
            if (script.contains("/node_modules/" + package + '/', Qt::CaseInsensitive))
                return {path, package, {}};
        return {path, {}, {}};
    }
    if (!choice.replaced.isEmpty())
        return {{}, {}, acp::findAgentExecutable(choice.replaced)};
    return {};
}
// One command per line, so pasting into cmd or PowerShell runs each. The retired package goes first:
// it may own the same command name, which npm refuses to overwrite.
QString installCommand(const AgentChoice &choice, const Detection &found) {
    return found.retired.isEmpty() ? choice.install : "npm uninstall -g " + found.retired + '\n' + choice.install;
}
QString setupText(const AgentChoice &choice, const Detection &found) {
    const auto commands = installCommand(choice, found);
    if (!found.retired.isEmpty())
        return QString("This launcher runs %1, which no longer receives updates. It has been replaced by %2. "
                       "Run these in a terminal, then choose Check again:\n%3")
            .arg(found.retired, choice.package, commands);
    const auto steps = QString("Run this in a terminal%1:\n%2\nSign in with %3, then choose Check again.")
                           .arg(commands.startsWith("npm ") ? " (requires Node.js and npm)" : QString{}, commands,
                                choice.signIn);
    if (!found.replaced.isEmpty())
        return QString("%1 was found, but Google replaced it with %2 for individual accounts, and %1 no longer "
                       "signs them in. To use Gemini with a paid license, choose Custom instead. %3")
            .arg(choice.replacedName, choice.package, steps);
    return "Not installed. " + steps;
}
QString bridgePath() {
    const auto configured = qApp->property("mcpBridgePath").toString(); // tests supply the build's bridge
    return configured.isEmpty() ? clients::locateBridge(QCoreApplication::applicationDirPath()).path : configured;
}

class Composer final : public QPlainTextEdit {
  public:
    explicit Composer(QWidget *parent)
        : QPlainTextEdit(parent), completer(new QCompleter(this)), choices(new QStandardItemModel(this)) {
        setTabChangesFocus(true);
        setAccessibleName("Message to the agent");
        setAccessibleDescription("Enter sends. Shift+Enter inserts a line break. Up recalls earlier messages. "
                                 "Type / to list the agent's commands.");
        setFixedHeight(3 * fontMetrics().lineSpacing() + 2 * ui::SpaceL);
        // The agent's slash commands: the list shows each name and description; the name is completed.
        completer->setModel(choices);
        completer->setWidget(this);
        completer->setCompletionMode(QCompleter::PopupCompletion);
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setCompletionRole(Qt::UserRole);
        completer->popup()->setObjectName("acpCommandList");
        completer->popup()->setAccessibleName("Agent commands");
        connect(completer, qOverload<const QModelIndex &>(&QCompleter::activated), this, [this](const QModelIndex &index) {
            setPlainText(index.data(Qt::UserRole).toString() + ' ');
            moveCursor(QTextCursor::End);
        });
        connect(this, &QPlainTextEdit::textChanged, this, &Composer::suggest);
    }
    std::function<void()> submit;
    // AvailableCommand[] from the agent (untrusted): names and descriptions are display text only.
    void setCommands(const QJsonArray &commands) {
        choices->clear();
        for (const auto &value : commands) {
            const auto command = value.toObject();
            const auto name = agentDisplayText(command["name"].toString(), 64).simplified();
            if (name.isEmpty() || name.contains(' '))
                continue;
            const auto description = agentDisplayText(command["description"].toString(), 160).simplified();
            const auto input = agentDisplayText(command["input"].toObject()["hint"].toString(), 80).simplified();
            auto item = new QStandardItem('/' + name + (description.isEmpty() ? QString{} : "  ·  " + description));
            item->setData('/' + name, Qt::UserRole);
            item->setToolTip(input.isEmpty() ? description : description + "\nInput: " + input);
            item->setEditable(false);
            choices->appendRow(item);
        }
        suggest();
    }
    AgentTask task;
    void forgetTasks() {
        // A generated heading can name a destination or request a save in
        // the old pack. Keep the user's unsent description across sessions.
        const auto text = toPlainText();
        const bool prepared = task.matches(text);
        const auto description = prepared ? text.section('\n', 1 + task.targets.size()) : QString{};
        task = {};
        draft.task = {};
        for (auto &item : history)
            item.task = {};
        if (prepared) {
            setPlainText(description);
            moveCursor(QTextCursor::End);
        }
    }
    void remember(const QString &text) {
        if (!history.isEmpty() && history.last().text == text)
            history.removeLast();
        history.append(Entry{text, task.matches(text) ? task : AgentTask{}, ++sequence});
        if (history.size() > 30)
            history.removeFirst();
        position = -1;
        task = {};
        draft = {};
        clear();
    }
    quint64 lastRequest() const { return sequence; }
    bool canRevise(quint64 id) const {
        return document()->isEmpty() && std::any_of(history.cbegin(), history.cend(), [id](const auto &entry) {
            return entry.id == id && !entry.task.message.isEmpty();
        });
    }
    void revise(quint64 id) {
        if (!canRevise(id))
            return;
        for (const auto &entry : std::as_const(history))
            if (entry.id == id) {
                position = -1;
                task = entry.task;
                setPlainText(entry.text);
                moveCursor(QTextCursor::End);
                setFocus();
                return;
            }
    }

  protected:
    void keyPressEvent(QKeyEvent *event) override {
        const auto key = event->key();
        // While the command list is open, it takes Enter, Tab and Escape.
        if (completer->popup()->isVisible() && (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Tab ||
                                                key == Qt::Key_Backtab || key == Qt::Key_Escape)) {
            event->ignore();
            return;
        }
        if ((key == Qt::Key_Return || key == Qt::Key_Enter) &&
            !(event->modifiers() & ~Qt::KeypadModifier)) {
            if (submit)
                submit();
            return;
        }
        const auto cursor = textCursor();
        const auto block = cursor.block();
        const auto line = block.layout()->lineForTextPosition(cursor.positionInBlock());
        const bool firstLine = block.blockNumber() == 0 && (!line.isValid() || line.lineNumber() == 0);
        if (event->modifiers() == Qt::NoModifier && !cursor.hasSelection() && !history.isEmpty() &&
            ((key == Qt::Key_Up && firstLine) || (key == Qt::Key_Down && position >= 0))) {
            if (position < 0) {
                draft = {toPlainText(), task};
                position = int(history.size());
            }
            position = qBound(0, position + (key == Qt::Key_Up ? -1 : 1), int(history.size()));
            if (position == history.size()) {
                task = draft.task;
                setPlainText(draft.text);
                position = -1;
                moveCursor(QTextCursor::End);
            } else {
                task = history.at(position).task;
                setPlainText(history.at(position).text);
                moveCursor(QTextCursor::Start);
            }
            return;
        }
        QPlainTextEdit::keyPressEvent(event);
    }

  private:
    QCompleter *completer;
    QStandardItemModel *choices;
    struct Entry { QString text; AgentTask task; quint64 id = 0; };
    quint64 sequence = 0;
    QList<Entry> history;
    Entry draft;
    int position = -1;

    void suggest() {
        const auto text = toPlainText();
        static const QRegularExpression space(R"(\s)");
        const auto popup = completer->popup();
        if (!text.startsWith('/') || text.contains(space) || !choices->rowCount()) {
            popup->hide();
            return;
        }
        completer->setCompletionPrefix(text);
        if (!completer->completionCount()) {
            popup->hide();
            return;
        }
        auto area = cursorRect();
        area.setWidth(qMax(width() / 2, popup->sizeHintForColumn(0) + popup->verticalScrollBar()->sizeHint().width()));
        completer->complete(area);
        popup->setCurrentIndex(completer->completionModel()->index(0, 0)); // Enter picks the first match
    }
};

QVBoxLayout *section(QVBoxLayout *parent, const QString &title, int stretch = 0) {
    auto box = new QGroupBox(title);
    box->setProperty("role", "section");
    auto layout = new QVBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0); // the section role supplies the panel padding
    layout->setSpacing(ui::SpaceL);
    parent->addWidget(box, stretch);
    return layout;
}

void appearance(QWidget *widget, const char *property, const QString &value) {
    if (widget->property(property).toString() == value)
        return;
    widget->setProperty(property, value);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

class PermissionCard final : public QFrame {
  public:
    explicit PermissionCard(QWidget *parent) : QFrame(parent) {
        setObjectName("acpPermissionCard");
        setProperty("role", "notice");
        auto layout = new QVBoxLayout(this);
        layout->setContentsMargins(ui::PanelPadding, ui::SpaceL, ui::PanelPadding, ui::SpaceL);
        layout->setSpacing(ui::SpaceM);
        auto heading = new QHBoxLayout;
        heading->setSpacing(ui::SpaceL);
        auto title = new QLabel("Tool permission", this);
        title->setProperty("role", "strong");
        heading->addWidget(title);
        heading->addStretch();
        count = ui::hint({}, this);
        count->setObjectName("acpPermissionCount");
        heading->addWidget(count);
        layout->addLayout(heading);
        summary = new QLabel(this);
        summary->setObjectName("acpPermission");
        summary->setWordWrap(true);
        summary->setTextFormat(Qt::PlainText);
        summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(summary);
        layout->addWidget(ui::hint("Your decision goes to the agent. Nova tool access is managed in Session.", this));
        actions = new QHBoxLayout;
        actions->setSpacing(ui::SpaceM);
        layout->addLayout(actions);
        hide();
    }

    std::function<void(const QJsonValue &, const QString &)> answer;

    void enqueue(const QJsonValue &id, const QJsonObject &params) {
        auto tool = params["toolCall"].toObject();
        Request next{id, describe(tool), scopeOf(tool), {}};
        for (const auto &entry : params["options"].toArray()) {
            const auto option = entry.toObject();
            const auto optionId = option["optionId"].toString();
            if (!optionId.isEmpty())
                next.options.append({optionId, option["kind"].toString(), agentDisplayText(option["name"].toString(), 80)});
        }
        // Allowed for the rest of the session: Nova answers "allow once" itself.
        if (const auto once = allowOnce(next); !once.isEmpty() && sessionAllowed.contains(next.scope)) {
            if (answer)
                answer(id, once);
            return;
        }
        queue.append(std::move(next));
        if (queue.size() == 1)
            showFirst();
        else
            updateCount();
    }

    void clear() {
        queue.clear();
        refreshActions();
        hide();
    }

    // A new or ended session asks again for everything.
    void forgetSession() {
        sessionAllowed.clear();
        clear();
    }

    // The agent no longer needs an answer to this request.
    void withdraw(const QJsonValue &id) {
        for (qsizetype i = 0; i < queue.size(); ++i) {
            if (queue.at(i).id != id)
                continue;
            queue.removeAt(i);
            if (i == 0)
                showFirst();
            else
                updateCount();
            return;
        }
    }

  private:
    struct Option { QString id, kind, name; };
    struct Request { QJsonValue id; QString description, scope; QList<Option> options; };
    QLabel *summary, *count;
    QHBoxLayout *actions;
    QList<Request> queue;
    QSet<QString> sessionAllowed; // scopes allowed until the session ends

    // What "allow for this session" covers: the ACP tool kind, or for an unclassified tool its title.
    static QString scopeOf(const QJsonObject &tool) {
        const auto kind = tool["kind"].toString();
        if (!kind.isEmpty() && kind != "other")
            return "kind:" + kind;
        return "title:" + tool["title"].toString().simplified();
    }

    static QString scopeText(const QString &scope) {
        static const QMap<QString, QString> kinds{
            {"kind:read", "file reads"}, {"kind:edit", "file edits"}, {"kind:delete", "deletions"},
            {"kind:move", "file moves"}, {"kind:search", "searches"}, {"kind:execute", "commands"},
            {"kind:think", "thinking steps"}, {"kind:fetch", "web fetches"}, {"kind:switch_mode", "mode switches"}};
        return kinds.value(scope, "this tool");
    }

    // The request's only "allow once" option; none when there are several, as which one a later
    // request should get is then unclear.
    static QString allowOnce(const Request &request) {
        QString found;
        for (const auto &option : request.options)
            if (option.kind == "allow_once") {
                if (!found.isEmpty())
                    return {};
                found = option.id;
            }
        return found;
    }

    static QString describe(const QJsonObject &tool) {
        const auto title = agentDisplayText(tool["title"].toString("Tool call"), 160).simplified();
        const auto args = tool["rawInput"].toObject();
        QStringList lines{title};
        const QStringList keys{"path", "file", "command", "arguments", "query", "url"};
        const auto add = [&lines](const QString &key, const QJsonValue &data) {
            if (data.isUndefined() || data.isNull())
                return;
            const auto text = data.isString() ? data.toString() :
                QString::fromUtf8(QJsonDocument(QJsonArray{data}).toJson(QJsonDocument::Compact)).sliced(1).chopped(1);
            lines << agentDisplayText(key, 32) + "  " + agentDisplayText(text, 200).simplified();
        };
        for (const auto &key : keys) {
            if (lines.size() == 4)
                break;
            add(key, args.value(key));
        }
        for (auto it = args.constBegin(); lines.size() < 4 && it != args.constEnd(); ++it)
            if (!keys.contains(it.key()))
                add(it.key(), it.value());
        if (lines.size() == 1) {
            const auto locations = tool["locations"].toArray();
            if (!locations.isEmpty()) {
                const auto path = agentDisplayText(locations.first().toObject()["path"].toString(), 200).simplified();
                if (!path.isEmpty())
                    lines << "Path  " + path;
            }
        }
        return lines.join('\n');
    }

    static QString label(const Option &option, bool distinct) {
        static const QMap<QString, QString> names{
            {"allow_once", "Allow once"}, {"allow_always", "Always allow"},
            {"reject_once", "Reject once"}, {"reject_always", "Always reject"}};
        const auto standard = names.value(option.kind);
        if (standard.isEmpty())
            return option.name.isEmpty() ? "Select" : option.name;
        return distinct && !option.name.isEmpty() ? standard + " · " + option.name : standard;
    }

    void updateCount() { count->setText(queue.size() > 1 ? QString("%1 pending").arg(queue.size()) : QString{}); }

    void choose(const QJsonValue &requestId, const QString &optionId, bool forSession = false) {
        if (queue.isEmpty() || queue.first().id != requestId)
            return;
        const auto request = queue.takeFirst();
        if (answer)
            answer(request.id, optionId);
        if (forSession) {
            sessionAllowed.insert(request.scope);
            for (qsizetype i = 0; i < queue.size();) {
                const auto once = allowOnce(queue.at(i));
                if (queue.at(i).scope != request.scope || once.isEmpty()) {
                    ++i;
                    continue;
                }
                const auto id = queue.takeAt(i).id;
                if (answer)
                    answer(id, once);
            }
        }
        showFirst();
    }

    void refreshActions() {
        while (auto item = actions->takeAt(0)) {
            if (auto button = item->widget()) {
                button->hide();
                button->deleteLater(); // the clicked button may be on the stack
            }
            delete item;
        }
    }

    void showFirst() {
        refreshActions();
        setVisible(!queue.isEmpty());
        if (queue.isEmpty())
            return;
        const auto &request = queue.first();
        summary->setText(request.description);
        updateCount();
        QMap<QString, int> kinds;
        for (const auto &option : request.options)
            ++kinds[option.kind];
        const auto addButton = [this, requestId = request.id](const QString &text, const QString &name, const QString &id,
                                                              bool forSession = false) {
            auto button = new QPushButton(text, this);
            button->setObjectName(name);
            button->setAutoDefault(false);
            actions->addWidget(button);
            connect(button, &QPushButton::clicked, this,
                    [this, requestId, id, forSession] { choose(requestId, id, forSession); });
            return button;
        };
        // Nova's own option: the agent gets "allow once", and Nova gives the same answer to later
        // requests in this scope.
        const auto once = allowOnce(request);
        const auto sessionText = "Allow " + scopeText(request.scope) + " for this session";
        const auto sessionTip = "Nova also allows later requests for " + scopeText(request.scope) +
            ", once each, until this agent session ends";
        if (request.options.isEmpty()) {
            addButton("Dismiss request", "acpPermissionDismiss", {});
        } else if (request.options.size() > 4 || kinds.size() != request.options.size() ||
                   kinds.contains(QString{})) {
            auto picker = new QComboBox(this);
            picker->setAccessibleName("Tool permission options");
            for (const auto &option : request.options) {
                picker->addItem(label(option, true), option.id);
                if (option.id == once) {
                    picker->addItem(sessionText, option.id);
                    picker->setItemData(picker->count() - 1, true, Qt::UserRole + 1);
                    picker->setItemData(picker->count() - 1, sessionTip, Qt::ToolTipRole);
                }
            }
            picker->setPlaceholderText("Choose a decision");
            picker->setCurrentIndex(-1);
            actions->addWidget(picker, 1);
            auto apply = new QPushButton("Apply decision", this);
            apply->setAutoDefault(false);
            apply->setEnabled(false);
            actions->addWidget(apply);
            connect(picker, &QComboBox::currentIndexChanged, apply, [apply](int index) { apply->setEnabled(index >= 0); });
            connect(apply, &QPushButton::clicked, this, [this, picker, requestId = request.id] {
                choose(requestId, picker->currentData().toString(), picker->currentData(Qt::UserRole + 1).toBool());
            });
            return;
        } else {
            static const QMap<QString, QString> buttonNames{
                {"allow_once", "acpPermissionAllow"}, {"allow_always", "acpPermissionAllowAlways"},
                {"reject_once", "acpPermissionReject"}, {"reject_always", "acpPermissionRejectAlways"}};
            for (const auto &option : request.options) {
                addButton(label(option, false), buttonNames.value(option.kind), option.id);
                if (option.id == once)
                    addButton(sessionText, "acpPermissionAllowSession", once, true)->setToolTip(sessionTip);
            }
        }
        actions->addStretch();
    }
};

// A mode or setting that stops the agent's own tools asking before they act (by id or name; agents
// name these freely, so this errs towards asking).
bool permissive(const QString &id, const QString &name) {
    static const QRegularExpression risky(
        R"(bypass|full[\s_-]*access|yolo|danger|unrestricted|skip[\s_-]*permission|dont[\s_-]*ask|don't[\s_-]*ask|)"
        R"(never[\s_-]*ask|accept[\s_-]*edits|auto[\s_-]*(?:approve|accept|edit)|^auto$)",
        QRegularExpression::CaseInsensitiveOption);
    return risky.match(id).hasMatch() || risky.match(name.trimmed()).hasMatch();
}

QString tokenCount(qint64 tokens) {
    if (tokens >= 1'000'000)
        return QString::number(double(tokens) / 1'000'000, 'f', 1) + 'M';
    if (tokens >= 1000)
        return QString::number(double(tokens) / 1000, 'f', tokens < 10'000 ? 1 : 0) + 'k';
    return QString::number(tokens);
}

// "12k of 200k tokens · $0.42", or empty before the agent reports usage.
QString usageText(const acp::Session::Usage &usage) {
    QStringList parts;
    if (usage.used >= 0 && usage.size > 0)
        parts << QString("%1 of %2 tokens").arg(tokenCount(usage.used), tokenCount(usage.size));
    if (usage.cost >= 0) {
        const auto amount = QString::number(usage.cost, 'f', 2);
        const auto currency = agentDisplayText(usage.currency, 8).simplified();
        parts << (currency == "USD" ? '$' + amount : (amount + ' ' + currency).trimmed());
    }
    return parts.join(" · ");
}

class TaskStarters final : public QWidget {
    QLabel *hint, *active;
    QWidget *actions, *assetActions;
    QPushButton *recolour, *check, *retexture, *related;
    QString asset;
    bool ready = false, prepared = false, bridge = false;
    void updateActions() {
        actions->setVisible(ready && !prepared);
        recolour->setVisible(bridge);
        check->setVisible(bridge);
        assetActions->setVisible(bridge && !asset.isEmpty());
        retexture->setVisible(asset.endsWith(".png"));
        hint->setText(!ready && prepared ? "Drawing ready to review. Start a session to edit or send your request." :
                      !ready ? "Messages will appear here once you send a prompt." :
                      prepared ? "Review your request below. Use Edit task to change the details." :
                      bridge ? "Start with a task or write your own message." :
                               "Preview a drawing in chat while Nova tools are disconnected.");
    }
  public:
    std::function<void(AgentTask)> prepare;
    explicit TaskStarters(QWidget *parent) : QWidget(parent) {
        auto body = new QVBoxLayout(this);
        body->setSpacing(ui::PanelPadding);
        body->addStretch();
        auto icon = new QLabel(this);
        icon->setObjectName("acpWelcomeIcon");
        icon->setPixmap(ui::lineIcon("chat", ui::current().muted).pixmap(QSize(32, 32), devicePixelRatioF()));
        body->addWidget(icon, 0, Qt::AlignHCenter);
        hint = new QLabel(this);
        hint->setObjectName("acpWelcomeText");
        hint->setProperty("role", "strong");
        hint->setAlignment(Qt::AlignCenter);
        hint->setWordWrap(true);
        body->addWidget(hint);
        actions = new QWidget(this);
        auto groups = new QVBoxLayout(actions);
        groups->setContentsMargins(0, 0, 0, 0);
        groups->setSpacing(ui::PanelPadding);
        auto buttons = new QHBoxLayout;
        groups->addLayout(buttons);
        buttons->setContentsMargins(0, 0, 0, 0);
        buttons->addStretch();
        auto add = [&](QHBoxLayout *row, const QString &label, const QString &icon, const QString &name, AgentTask::Kind kind) {
            auto button = new QPushButton(ui::lineIcon(icon), label);
            button->setObjectName(name);
            button->setAutoDefault(false);
            row->addWidget(button);
            connect(button, &QPushButton::clicked, this, [this, kind] {
                AgentTask seed;
                seed.kind = kind;
                if (prepare)
                    prepare(seed);
            });
            return button;
        };
        add(buttons, "Create pixel art…", "brush", "acpStartDrawing", AgentTask::Draw);
        recolour = add(buttons, "Recolour textures…", "palette", "acpStartRecolour", AgentTask::Recolour);
        check = add(buttons, "Check pack…", "check", "acpStartCheck", AgentTask::Audit);
        buttons->addStretch();
        assetActions = new QWidget(actions);
        auto context = new QVBoxLayout(assetActions);
        context->setContentsMargins(0, ui::SpaceS, 0, 0);
        context->setSpacing(ui::SpaceM);
        active = ui::hint({}, assetActions);
        active->setTextFormat(Qt::PlainText);
        active->setObjectName("acpWelcomeAsset");
        active->setAlignment(Qt::AlignCenter);
        context->addWidget(active);
        auto shortcuts = new QHBoxLayout;
        context->addLayout(shortcuts);
        shortcuts->addStretch();
        retexture = add(shortcuts, "Retexture…", "pencil", "acpStartRetexture", AgentTask::Retexture);
        related = add(shortcuts, "Find related assets…", "search", "acpStartRelated", AgentTask::Related);
        shortcuts->addStretch();
        groups->addWidget(assetActions);
        body->addWidget(actions);
        body->addStretch();
        updateActions();
    }
    void setPrepared(bool value) {
        if (prepared != value) {
            prepared = value;
            updateActions();
        }
    }
    void setAccess(bool available, bool connected, const QString &path) {
        ready = available;
        bridge = connected;
        asset = connected ? path : QString{};
        active->setText("Active tab · " + active->fontMetrics().elidedText(asset, Qt::ElideMiddle, 330));
        active->setToolTip(asset);
        active->setAccessibleName("Active tab · " + asset);
        retexture->setToolTip("Prepare a retexture request for " + asset);
        related->setToolTip("Find what uses " + asset + " and what it depends on.");
        updateActions();
    }
};

// Use the same clipped layer write as Apply, then composite without committing
// it. These local comparisons never become part of the agent's prompt.
AgentConversation::OverlayPreview previewOverlay(const Document &doc, const mcp::PixelOverlay &overlay,
                                                  const QJsonObject &drawing) {
    AgentConversation::OverlayPreview preview;
    const auto layer = doc.layer(overlay.layer);
    if (!layer || doc.activeLayer() != overlay.layer || doc.activeFrame() != overlay.frame) {
        preview.problem = "The active layer or frame changed. Request a fresh overlay.";
        return preview;
    }
    QImage result;
    const auto failure = texture::apply("put_pixels", overlay.pixelArguments(drawing), layer->pixels, doc.selection(), &result);
    if (!failure.ok()) {
        preview.problem = failure.message;
        return preview;
    }
    preview.clipped = !doc.selection().isNull();
    preview.before = doc.image;
    preview.after = doc.compositeWith(layer->id, result);
    if (!layer->visible)
        preview.problem = "This layer is hidden. Show it and request a fresh overlay.";
    else if (result == layer->pixels)
        preview.problem = "No pixels would change. Check the selection and overlay transparency.";
    return preview;
}

class AgentSessionDialog : public QDialog {
  public:
    QPointer<acp::Session> session;
    QString sessionProject, workFolder;
    quint64 grant = 0;
    bool editing = false;
    bool keepFolder = false; // the next session continues this one in the same folder
    QHBoxLayout *settingsRow;
    QMap<QString, QPointer<QWidget>> settings; // "mode" or a config option id → label and picker
    QCheckBox *mentionAsset;
    QPointer<QToolButton> resume;
    ArtworkReply artwork;
    std::function<void(ArtworkReply)> allowEditing;
    std::function<void(const QString &)> drawInFolder;
    std::optional<mcp::PixelOverlay> overlay;
    QString expectedPng, createdDocument;
    QLabel *status, *statusDetail, *access, *notice;
    QLineEdit *program, *arguments;
    Composer *prompt;
    QComboBox *agentPicker, *authMethod;
    QList<Detection> detected; // one per agentChoices entry
    QWidget *authRow;
    acp::AgentProgram activeProgram;
    AgentConversation *conversation;
    QPushButton *reviewChanges = nullptr;
    QString reviewGroup;
    QHash<QString, int> previousEdits;
    void beginReview(const mcp::Changeset &group) {
        reviewGroup = group.id;
        previousEdits.clear();
        for (const auto &entry : group.entries)
            previousEdits.insert(entry.path, entry.edits);
    }
    void finishReview(mcp::ChangesetQueue *queue) {
        const auto &group = queue->current();
        if (!reviewChanges || reviewGroup.isEmpty())
            return;
        QList<AgentConversation::TextureChange> changes;
        for (const auto &entry : group.entries)
            if (entry.edits > (reviewGroup == group.id ? previousEdits.value(entry.path) : 0) &&
                !entry.beforeImage.isNull() && !entry.afterImage.isNull() && entry.path.endsWith(".png"))
                changes.append({entry.path, entry.beforeImage, entry.afterImage});
        previousEdits.clear();
        reviewGroup.clear();
        const auto buttons = conversation->showTextureChanges(changes);
        for (int i = 0; i < buttons.size(); ++i) {
            const auto path = changes.at(i).path;
            auto button = buttons.at(i);
            connect(button, &QPushButton::clicked, button, [this, path] {
                reviewChanges->click();
                if (auto panel = findChild<ChangesetReviewPanel *>("changesetReview"))
                    panel->selectAsset(path);
            });
            connect(queue, &mcp::ChangesetQueue::changed, button, [queue, button, id = group.id, path] {
                if (!button->isEnabled())
                    return;
                const auto &current = queue->current();
                if (current.id != id || std::none_of(current.entries.cbegin(), current.entries.cend(),
                        [&](const auto &entry) { return entry.path == path; })) {
                    button->setEnabled(false);
                    button->setToolTip("This comparison is no longer in Agent Changes.");
                }
            });
        }
    }
    QPushButton *start, *edit, *revoke, *send, *cancel, *stop;
    PermissionCard *permission;
    explicit AgentSessionDialog(QWidget *parent) : QDialog(parent) {}
    void returnToEditor() {
        if (!resume || !session || session->state() != acp::Session::State::Ready)
            return;
        if (auto viewer = findChild<QDialog *>("acpChangesDialog"))
            viewer->hide();
        resume->show();
        hide();
        parentWidget()->activateWindow();
    }
    void restore() {
        if (resume)
            resume->hide();
        showNormal();
        raise();
        activateWindow();
    }
    // One line for things the user should know that are not part of the conversation.
    void tell(const QString &message, const QString &severity = "info") {
        appearance(notice, "severity", severity);
        notice->setText(agentDisplayText(message, 1000));
        notice->setVisible(!message.isEmpty());
    }
};
} // namespace

QWidget *Window::agentPackActions(QWidget *parent) {
    auto picker = new QWidget(parent);
    picker->setObjectName("agentPackActions");
    auto row = new QHBoxLayout(picker);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(ui::SpaceM);
    const auto add = [=](const QString &title, const QString &name) {
        auto button = new QPushButton(title, picker);
        button->setAutoDefault(false);
        button->setObjectName(name);
        row->addWidget(button);
        return button;
    };
    auto open = add("Open pack…", "agentOpenPack");
    auto recent = add("Recent packs", "agentRecentPacks");
    auto create = add("New pack…", "agentNewPack");
    row->addStretch();
    connect(open, &QPushButton::clicked, findChild<QAction *>("openProjectCommand"), &QAction::trigger);
    connect(create, &QPushButton::clicked, findChild<QAction *>("newProjectCommand"), &QAction::trigger);
    recent->setMenu(recentMenu);
    const auto refresh = [this, recent, picker] {
        picker->setVisible(project.isEmpty());
        recent->setVisible(recentMenu->isEnabled());
    };
    connect(recentMenu->menuAction(), &QAction::changed, picker, refresh);
    connect(this, &QWidget::windowTitleChanged, picker, refresh);
    refresh();
    return picker;
}

void Window::showAgentSession(const QString &textureFolder) {
    if (auto existing = static_cast<AgentSessionDialog *>(findChild<QDialog *>("acpSessionDialog"))) {
        existing->restore();
        if (!textureFolder.isEmpty())
            existing->drawInFolder(textureFolder);
        return;
    }
    ensureMcpService();
    auto dialog = new AgentSessionDialog(this);
    dialog->setObjectName("acpSessionDialog");
    dialog->setWindowTitle("Agent Session");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resume = new QToolButton(statusBar());
    dialog->resume->setObjectName("acpResumeSession");
    dialog->resume->setToolTip("Return to Agent Session to continue, stop or revoke access.");
    dialog->resume->hide();
    statusBar()->addPermanentWidget(dialog->resume);
    connect(dialog->resume, &QToolButton::clicked, dialog, &AgentSessionDialog::restore);
    connect(dialog, &QObject::destroyed, dialog->resume, &QObject::deleteLater);
    auto layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(ui::PanelPadding, ui::PanelPadding, ui::PanelPadding, ui::PanelPadding);
    layout->setSpacing(ui::PanelPadding);
    auto agentSection = section(layout, "Agent");
    auto form = new QFormLayout;
    form->setHorizontalSpacing(ui::SpaceL);
    form->setVerticalSpacing(ui::SpaceM);
    dialog->agentPicker = new QComboBox(dialog);
    dialog->agentPicker->setObjectName("acpAgentPicker");
    for (const auto &choice : agentChoices)
        dialog->agentPicker->addItem(choice.name, choice.id);
    const auto detectAll = [dialog] {
        dialog->detected.clear();
        for (int i = 0; i < agentChoices.size(); ++i) {
            const auto &choice = agentChoices.at(i);
            const auto found = detect(choice);
            dialog->detected << found;
            dialog->agentPicker->setItemText(i, choice.name + (choice.commands.isEmpty() ? QString{} :
                !found.replaced.isEmpty() || !found.retired.isEmpty() ? " · Update needed"
                : found.path.isEmpty() ? " · Not found" : " · Detected"));
        }
    };
    detectAll();
    dialog->agentPicker->setCurrentIndex(qMax(0, dialog->agentPicker->findData(currentAgentId(preferences.acpAgent))));
    form->addRow("Agent type", dialog->agentPicker);
    dialog->program = ui::pathField({}, dialog);
    dialog->program->setObjectName("acpAgentPath");
    dialog->program->setPlaceholderText("Full path to a program or npm launcher");
    auto choose = new QPushButton("Choose…", dialog);
    choose->setObjectName("acpChooseAgent");
    auto programRow = new QHBoxLayout;
    programRow->setSpacing(ui::SpaceM);
    programRow->addWidget(dialog->program, 1);
    programRow->addWidget(choose);
    form->addRow("Agent program", programRow);
    dialog->arguments = new QLineEdit(preferences.acpArguments, dialog);
    dialog->arguments->setObjectName("acpAgentArguments");
    dialog->arguments->setPlaceholderText("Optional arguments, e.g. acp --profile \"My profile\"");
    form->addRow("Arguments", dialog->arguments);
    auto setupHint = ui::hint({}, dialog);
    setupHint->setTextFormat(Qt::PlainText);
    setupHint->setWordWrap(true);
    setupHint->setTextInteractionFlags(Qt::TextSelectableByMouse);
    setupHint->setObjectName("acpSetupHint");
    auto copyInstall = new QPushButton("Copy install command", dialog);
    copyInstall->setObjectName("acpCopyInstall");
    auto recheck = new QPushButton("Check again", dialog);
    recheck->setObjectName("acpCheckAgain");
    recheck->setToolTip("Look for the agent again after installing or updating it");
    auto setupButtons = new QVBoxLayout;
    setupButtons->setSpacing(ui::SpaceM);
    setupButtons->addWidget(copyInstall);
    setupButtons->addWidget(recheck);
    setupButtons->addStretch();
    auto setupRow = new QHBoxLayout;
    setupRow->setSpacing(ui::SpaceM);
    setupRow->addWidget(setupHint, 1);
    setupRow->addLayout(setupButtons);
    form->addRow(setupRow);
    const auto choice = [dialog]() -> const AgentChoice & { return agentChoices.at(dialog->agentPicker->currentIndex()); };
    const auto found = [dialog] { return dialog->detected.at(dialog->agentPicker->currentIndex()); };
    const auto configure = [this, dialog, form, choice, found, programRow, setupRow, choose, setupHint, copyInstall] {
        const auto &selected = choice();
        const auto agent = found();
        const bool custom = selected.commands.isEmpty();
        dialog->program->setText(custom ? preferences.acpProgram : agent.path);
        dialog->program->setReadOnly(!custom);
        form->setRowVisible(programRow, custom || !agent.path.isEmpty());
        choose->setVisible(custom);
        form->setRowVisible(dialog->arguments, custom);
        form->setRowVisible(setupRow, !custom && (agent.path.isEmpty() || !agent.retired.isEmpty()));
        copyInstall->setText(agent.retired.isEmpty() ? "Copy install command" : "Copy update commands");
        setupHint->setText(setupText(selected, agent));
    };
    connect(dialog->agentPicker, &QComboBox::currentIndexChanged, dialog, [this, choice, configure] {
        preferences.acpAgent = choice().id;
        configure();
    });
    connect(dialog->program, &QLineEdit::textChanged, dialog, [this, choice](const QString &path) {
        if (choice().commands.isEmpty())
            preferences.acpProgram = path;
    });
    connect(dialog->arguments, &QLineEdit::textChanged, dialog, [this](const QString &args) {
        preferences.acpArguments = args;
    });
    connect(copyInstall, &QPushButton::clicked, dialog, [choice, found] {
        QApplication::clipboard()->setText(installCommand(choice(), found()));
    });
    connect(recheck, &QPushButton::clicked, dialog, [detectAll, configure] {
        detectAll();
        configure();
    });
    configure();
    agentSection->addLayout(form);
    auto sessionSection = section(layout, "Session");
    auto statusRow = new QHBoxLayout;
    statusRow->setSpacing(ui::SpaceL);
    dialog->status = new QLabel("Not running", dialog);
    dialog->status->setObjectName("acpStatus");
    dialog->status->setProperty("role", "statusPill");
    statusRow->addWidget(dialog->status, 0, Qt::AlignLeft | Qt::AlignTop);
    dialog->statusDetail = ui::hint({}, dialog);
    dialog->statusDetail->setObjectName("acpStatusDetail");
    dialog->statusDetail->setWordWrap(true);
    dialog->statusDetail->setTextFormat(Qt::PlainText);
    statusRow->addWidget(dialog->statusDetail, 1, Qt::AlignVCenter);
    // The agent's session mode and settings (such as its model), when it offers them.
    dialog->settingsRow = new QHBoxLayout;
    dialog->settingsRow->setSpacing(ui::SpaceL);
    statusRow->addLayout(dialog->settingsRow);
    sessionSection->addLayout(statusRow);
    dialog->access = ui::hint({}, dialog);
    dialog->access->setObjectName("acpAccess");
    dialog->access->setWordWrap(true);
    dialog->access->setTextFormat(Qt::PlainText);
    sessionSection->addWidget(dialog->access);
    dialog->authRow = new QWidget(dialog);
    auto authLayout = new QHBoxLayout(dialog->authRow);
    authLayout->setContentsMargins(0, 0, 0, 0);
    authLayout->setSpacing(ui::SpaceM);
    dialog->authMethod = new QComboBox(dialog->authRow);
    dialog->authMethod->setObjectName("acpAuthMethod");
    dialog->authMethod->setAccessibleName("Agent sign-in method");
    auto signIn = new QPushButton("Sign in", dialog->authRow);
    signIn->setObjectName("acpSignIn");
    authLayout->addWidget(dialog->authMethod, 1);
    authLayout->addWidget(signIn);
    sessionSection->addWidget(dialog->authRow);
    dialog->authRow->hide();
    connect(signIn, &QPushButton::clicked, dialog, [dialog] {
        if (dialog->session && dialog->session->authenticate(dialog->authMethod->currentData().toString())) {
            dialog->authRow->hide();
            dialog->tell("Waiting for the agent to finish signing in…");
        }
    });
    auto controls = new QHBoxLayout;
    controls->setSpacing(ui::SpaceM);
    dialog->start = new QPushButton("Start read-only…", dialog);
    dialog->start->setObjectName("acpStart");
    ui::setPrimary(dialog->start);
    dialog->edit = new QPushButton("Allow editing…", dialog);
    dialog->edit->setObjectName("acpEditing");
    dialog->revoke = new QPushButton("Revoke access", dialog);
    dialog->revoke->setObjectName("acpRevoke");
    dialog->stop = new QPushButton("Stop session", dialog);
    dialog->stop->setObjectName("acpStop");
    for (auto button : {dialog->start, dialog->stop, dialog->edit, dialog->revoke}) {
        button->setAutoDefault(false);
        controls->addWidget(button);
    }
    controls->addStretch();
    auto editor = new QPushButton("Return to editor", dialog);
    editor->setObjectName("acpReturnToEditor");
    editor->setAutoDefault(false);
    editor->setToolTip("Keep this session and its current access. Return from the status bar.");
    controls->addWidget(editor);
    connect(editor, &QPushButton::clicked, dialog, &AgentSessionDialog::returnToEditor);
    if (changesets) {
        auto review = new QPushButton(dialog);
        dialog->reviewChanges = review;
        review->setObjectName("acpReviewChanges");
        review->setAutoDefault(false);
        review->setToolTip("Compare agent edits, decide what to keep or undo an earlier group.");
        controls->addWidget(review);
        auto updateReview = [this, review] {
            const auto &set = changesets->current();
            const auto count = set.count(mcp::ChangeEntry::Status::Pending);
            review->setText(count ? QString("Review changes (%1)…").arg(count) : QString("Review changes…"));
            review->setVisible(!set.entries.isEmpty() || changesets->canUndo() || changesets->canRedo());
        };
        connect(changesets, &mcp::ChangesetQueue::changed, review, updateReview);
        updateReview();
        connect(review, &QPushButton::clicked, dialog, [this, dialog] {
            showAgentChanges(dialog, "acpChangesDialog", [dialog] { dialog->returnToEditor(); });
        });
    }
    sessionSection->addLayout(controls);
    auto projectHint = ui::hint("Open a resource pack to start a session.", dialog);
    projectHint->setObjectName("acpProjectHint");
    sessionSection->addWidget(projectHint);
    sessionSection->addWidget(agentPackActions(dialog));

    auto conversationSection = section(layout, "Conversation", 1);
    auto transcript = new QStackedWidget(dialog);
    transcript->setMinimumHeight(8 * ui::ControlHeight);
    auto empty = new TaskStarters(transcript);
    dialog->conversation = new AgentConversation(dialog);
    dialog->conversation->setObjectName("acpConversation");
    transcript->addWidget(empty);
    transcript->addWidget(dialog->conversation);
    conversationSection->addWidget(transcript, 1);
    dialog->notice = new QLabel(dialog);
    dialog->notice->setObjectName("acpNotice");
    dialog->notice->setWordWrap(true);
    dialog->notice->setTextFormat(Qt::PlainText);
    dialog->notice->setProperty("role", "notice");
    dialog->notice->hide();
    sessionSection->addWidget(dialog->notice);
    auto outputToggle = new QToolButton(dialog);
    outputToggle->setObjectName("acpOutputToggle");
    outputToggle->setProperty("role", "disclosure");
    outputToggle->setCheckable(true);
    outputToggle->setFocusPolicy(Qt::StrongFocus);
    outputToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    outputToggle->setArrowType(Qt::RightArrow);
    outputToggle->setText("Show agent output");
    sessionSection->addWidget(outputToggle, 0, Qt::AlignLeft);
    auto output = new QPlainTextEdit(dialog);
    output->setObjectName("acpAgentOutput");
    output->setAccessibleName("Agent standard error");
    output->setPlaceholderText("The agent has not written any output.");
    output->setReadOnly(true);
    output->setFixedHeight(5 * output->fontMetrics().lineSpacing() + 2 * ui::SpaceL);
    output->hide();
    sessionSection->addWidget(output);
    const auto refreshOutput = [dialog, output, outputToggle] {
        if (!outputToggle->isChecked() || output->textCursor().hasSelection())
            return;
        const auto text = dialog->session ? agentDisplayText(dialog->session->agentOutput(), acp::Session::OutputLimit)
                                          : QString{};
        if (output->toPlainText() != text) {
            output->setPlainText(text);
            output->moveCursor(QTextCursor::End);
        }
    };
    // A chatty agent writes stderr in many small pieces; the panel follows at most five times a second.
    auto outputTimer = new QTimer(dialog);
    outputTimer->setSingleShot(true);
    outputTimer->setInterval(200);
    connect(outputTimer, &QTimer::timeout, output, refreshOutput);
    const auto outputChanged = [outputTimer, outputToggle] {
        if (outputToggle->isChecked() && !outputTimer->isActive())
            outputTimer->start();
    };
    connect(outputToggle, &QToolButton::toggled, output, [outputToggle, output, refreshOutput](bool show) {
        outputToggle->setText(show ? "Hide agent output" : "Show agent output");
        outputToggle->setArrowType(show ? Qt::DownArrow : Qt::RightArrow);
        output->setVisible(show);
        if (show)
            refreshOutput();
    });
    connect(output, &QPlainTextEdit::selectionChanged, output, refreshOutput);

    dialog->permission = new PermissionCard(dialog);
    conversationSection->addWidget(dialog->permission);
    dialog->permission->answer = [this, dialog](const QJsonValue &id, const QString &option) {
        if (dialog->session)
            dialog->session->answerPermission(id, option);
        if (changesets)
            changesets->permissionSettled(id, option); // the Agent Changes queue shows the same request
    };
    // Deciding a file-edit request in Agent Changes answers the agent too.
    if (changesets)
        connect(changesets, &mcp::ChangesetQueue::permissionDecided, dialog,
                [dialog](const QJsonValue &id, const QString &option) {
                    dialog->permission->withdraw(id);
                    if (dialog->session)
                        dialog->session->answerPermission(id, option);
                });

    // Rebuilds the mode and setting pickers from what the agent last reported. A picker shows the
    // agent's current value; choosing another asks the agent, which confirms or refuses.
    const auto showSettings = [dialog] {
        const auto session = dialog->session;
        struct Entry { QString key, name, description, current; bool mode; QList<QStringList> values; };
        QList<Entry> entries; // values: {id, name, description, group}
        bool configMode = false;
        if (session) {
            for (const auto &value : session->configOptions()) {
                const auto option = value.toObject();
                if (option["type"] != "select" || option["id"].toString().isEmpty())
                    continue; // boolean options need a capability Nova does not advertise
                Entry entry{option["id"].toString(), agentDisplayText(option["name"].toString(), 40).simplified(),
                            agentDisplayText(option["description"].toString(), 200).simplified(),
                            option["currentValue"].toString(), option["category"] == "mode", {}};
                configMode |= entry.mode;
                // Approval and sandbox settings get the same confirmation as modes.
                static const QRegularExpression approval(R"(mode|approv|permission|sandbox)",
                                                         QRegularExpression::CaseInsensitiveOption);
                entry.mode |= approval.match(entry.key).hasMatch();
                for (const auto &item : option["options"].toArray()) {
                    const auto choice = item.toObject();
                    const auto group = agentDisplayText(choice["name"].toString(), 40).simplified();
                    const auto members = choice.contains("group") ? choice["options"].toArray() : QJsonArray{choice};
                    for (qsizetype i = 0; i < qMin<qsizetype>(members.size(), 64); ++i) {
                        const auto member = members.at(i).toObject();
                        entry.values.append({member["value"].toString(),
                                             agentDisplayText(member["name"].toString(), 60).simplified(),
                                             agentDisplayText(member["description"].toString(), 200).simplified(),
                                             choice.contains("group") ? group : QString{}});
                    }
                }
                if (!entry.values.isEmpty())
                    entries.append(entry);
            }
            // Agents that offer a "mode" setting supersede the older session modes with it.
            const auto modes = session->modes()["availableModes"].toArray();
            if (!configMode && !modes.isEmpty()) {
                Entry entry{"mode", "Mode", {}, session->modes()["currentModeId"].toString(), true, {}};
                for (const auto &item : modes) {
                    const auto mode = item.toObject();
                    entry.values.append({mode["id"].toString(), agentDisplayText(mode["name"].toString(), 60).simplified(),
                                         agentDisplayText(mode["description"].toString(), 200).simplified(), {}});
                }
                entries.prepend(entry);
            }
        }
        QStringList keys;
        for (const auto &entry : entries)
            keys << entry.key;
        for (const auto &key : dialog->settings.keys()) {
            if (keys.contains(key) && dialog->settings.value(key))
                continue;
            if (const auto box = dialog->settings.take(key)) {
                box->hide();
                box->deleteLater(); // its picker may be answering a click
            }
        }
        const auto live = session && (session->state() == acp::Session::State::Ready ||
                                      session->state() == acp::Session::State::Prompting);
        for (const auto &entry : entries) {
            auto &box = dialog->settings[entry.key];
            QComboBox *picker;
            if (!box) {
                box = new QWidget(dialog);
                auto row = new QHBoxLayout(box);
                row->setContentsMargins(0, 0, 0, 0);
                row->setSpacing(ui::SpaceM);
                auto label = ui::hint({}, box);
                label->setTextFormat(Qt::PlainText);
                row->addWidget(label);
                picker = new QComboBox(box);
                picker->setObjectName(entry.key == "mode" ? QString("acpMode") : "acpSetting-" + entry.key);
                picker->setSizeAdjustPolicy(QComboBox::AdjustToContents);
                picker->setMaximumWidth(8 * ui::ControlHeight);
                row->addWidget(picker);
                const bool sessionMode = entry.key == "mode";
                const auto key = entry.key;
                connect(picker, &QComboBox::activated, dialog, [dialog, picker = QPointer<QComboBox>(picker), key,
                                                                 sessionMode](int index) {
                    if (!picker || !dialog->session)
                        return;
                    const auto id = picker->itemData(index).toString();
                    const auto name = picker->itemText(index);
                    const bool risky = picker->property("modeSetting").toBool() && permissive(id, name);
                    // Consent like starting a session: it names the mode and what changes, and defaults to Cancel.
                    if (risky && QMessageBox::question(dialog, "Let the agent act without asking?",
                            "In “" + name + "” the agent's own tools may change files and run commands on this PC "
                            "under your Windows account without asking you first.\n\nNova's access does not change: "
                            "it stays " + QString(dialog->editing ? "editing" : "read-only") + " for project “" +
                            QFileInfo(dialog->sessionProject).fileName() + "”.",
                            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
                        if (picker)
                            picker->setCurrentIndex(picker->findData(picker->property("agentValue")));
                        return;
                    }
                    const bool sent = dialog->session &&
                        (sessionMode ? dialog->session->setMode(id) : dialog->session->setConfigOption(key, id));
                    if (!sent && picker)
                        picker->setCurrentIndex(picker->findData(picker->property("agentValue")));
                });
            } else {
                picker = box->findChild<QComboBox *>();
            }
            box->findChild<QLabel *>()->setText(entry.name.isEmpty() ? "Setting" : entry.name);
            picker->setAccessibleName("Agent " + (entry.name.isEmpty() ? QString("setting") : entry.name.toLower()));
            picker->setToolTip(entry.description);
            picker->setProperty("modeSetting", entry.mode);
            picker->setProperty("agentValue", entry.current);
            const QSignalBlocker quiet(picker);
            picker->clear();
            QString group;
            for (const auto &value : entry.values) {
                if (value.at(3) != group && picker->count())
                    picker->insertSeparator(picker->count());
                group = value.at(3);
                picker->addItem(value.at(1).isEmpty() ? agentDisplayText(value.at(0), 60) : value.at(1), value.at(0));
                picker->setItemData(picker->count() - 1, value.at(2), Qt::ToolTipRole);
            }
            picker->setCurrentIndex(picker->findData(entry.current));
            picker->setEnabled(live);
            dialog->settingsRow->removeWidget(box);
            dialog->settingsRow->addWidget(box);
            box->show();
        }
    };

    auto promptRow = new QHBoxLayout;
    promptRow->setSpacing(ui::SpaceL);
    dialog->prompt = new Composer(dialog);
    dialog->prompt->setObjectName("acpPrompt");
    dialog->prompt->setPlaceholderText("Message to the agent");
    dialog->send = new QPushButton("Send", dialog);
    dialog->send->setObjectName("acpSend");
    dialog->cancel = new QPushButton("Cancel turn", dialog);
    dialog->cancel->setObjectName("acpCancel");
    promptRow->addWidget(dialog->prompt, 1);
    auto turnControls = new QVBoxLayout;
    turnControls->setSpacing(ui::SpaceM);
    for (auto button : {dialog->send, dialog->cancel}) {
        button->setAutoDefault(false);
        turnControls->addWidget(button);
    }
    turnControls->addStretch();
    promptRow->addLayout(turnControls);
    conversationSection->addLayout(promptRow);
    auto composerHints = new QHBoxLayout;
    composerHints->setSpacing(ui::SpaceL);
    auto tasks = new QPushButton("Edit task…", dialog);
    tasks->setObjectName("acpTasks");
    tasks->setAutoDefault(false);
    // Reserve the longer label before the first layout so typing or undoing
    // a task heading never shifts the composer controls.
    tasks->ensurePolished();
    tasks->setMinimumWidth(tasks->sizeHint().width());
    tasks->setToolTip("Prepare a message for this pack and review it before sending.");
    composerHints->addWidget(tasks);
    auto taskSummary = ui::hint({}, dialog);
    taskSummary->setObjectName("acpTaskSummary");
    taskSummary->setWordWrap(true);
    taskSummary->setTextFormat(Qt::PlainText);
    composerHints->addWidget(taskSummary, 1);
    const auto updateTask = [dialog, taskSummary, tasks, empty] {
        const auto &task = dialog->prompt->task;
        const auto text = dialog->prompt->toPlainText().trimmed();
        const bool prepared = task.matches(text);
        empty->setPrepared(prepared);
        tasks->setText(prepared ? "Edit task…" : "Tasks…");
        taskSummary->setText(prepared ? task.summary() :
            !task.message.isEmpty() && !text.isEmpty() ? "Plain message · Task instructions and attachments removed" :
            "Enter to send · Shift+Enter for a new line · ↑ history · / commands");
        taskSummary->setToolTip(prepared ? "Edit the description below the task heading. Use Edit task to change other details."
                                         : "Enter sends your message. Shift+Enter adds a new line.");
    };
    connect(dialog->prompt, &QPlainTextEdit::textChanged, dialog, updateTask);
    updateTask();
    // Names the open asset's pack path in the prompt, so the agent can look it up with Nova's tools.
    dialog->mentionAsset = new QCheckBox("Mention the open asset", dialog);
    dialog->mentionAsset->setObjectName("acpMentionAsset");
    composerHints->addWidget(dialog->mentionAsset);
    conversationSection->addLayout(composerHints);
    auto note = ui::hint("The agent runs under your Windows account, in an empty folder outside the pack. "
                         "Its own file and shell tools follow its configuration. Nova manages only Nova tools.", dialog);
    note->setWordWrap(true);
    layout->addWidget(note);
    dialog->resize(760, 800);

    auto ours = [this, dialog] {
        return mcpService && dialog->grant && mcpService->grantSerial() == dialog->grant &&
               !mcpService->authorizedProject().isEmpty();
    };
    // The open document's path inside the session's pack, or empty.
    const auto packTab = [this](QWidget *page) {
        if (auto canvas = dynamic_cast<Canvas *>(page); canvas && baselineDocs.contains(canvas->document->id()))
            return QString{};
        const auto path = tabPath(page);
        if (path.isEmpty() || project.isEmpty())
            return QString{};
        const auto relative = QDir::fromNativeSeparators(QDir(project).relativeFilePath(path));
        return relative.startsWith("../") || QDir::isAbsolutePath(relative) ? QString{} : relative;
    };
    const auto openAsset = [this, packTab] { return packTab(tabs->currentWidget()); };
    const auto refreshMention = [dialog, openAsset] {
        const auto &task = dialog->prompt->task;
        const bool targeted = !task.asset.isEmpty() && task.matches(dialog->prompt->toPlainText().trimmed());
        const auto path = targeted ? task.asset : openAsset();
        dialog->mentionAsset->setText(targeted ? "Include task asset details" : "Mention the open asset");
        dialog->mentionAsset->setEnabled(!path.isEmpty());
        dialog->mentionAsset->setToolTip(path.isEmpty() ? "Open an asset from this pack to mention it."
                                                       : "Include " + path + " and its current Nova tool handles.");
    };
    connect(dialog->prompt, &QPlainTextEdit::textChanged, dialog, refreshMention);
    const auto referenceImage = [this](const QString &path) -> QImage {
        const auto doc = reviewRaster(path);
        if (!doc || doc->strokeOpen() || baselineDocs.contains(doc->id()) || !isLocalAsset(path))
            return {};
        for (int i = 0; i < tabs->count(); ++i)
            if (auto canvas = dynamic_cast<Canvas *>(tabs->widget(i)); canvas && canvas->document == doc &&
                (canvas->interactionActive() || canvas->hasFloating()))
                return {};
        return doc->image;
    };
    const auto composeTask = [this, dialog, ours, openAsset, packTab, referenceImage, refreshMention](
                                 AgentTask seed, const QString &folder = {}) {
        const bool offline = !dialog->session || dialog->session->state() == acp::Session::State::Ended;
        if (!folder.isEmpty()) {
            if (!dialog->prompt->document()->isEmpty())
                return dialog->tell("Your message is still here. Send or clear it before starting a new drawing.", "info");
            if (!offline && (!ours() || dialog->session->state() != acp::Session::State::Ready))
                return dialog->tell("Wait for a connected session before preparing another drawing.", "info");
            if (!collection.directories.contains(folder) || !agentTextureFolder(folder))
                return dialog->tell("This texture folder is no longer available.", "warning");
        } else if (!ours())
            return;
        const auto pack = project;
        const auto grant = dialog->grant;
        auto brief = dialog->prompt->toPlainText();
        const auto &previous = dialog->prompt->task;
        const bool prepared = previous.matches(brief);
        if (prepared)
            brief = brief.section('\n', 1 + previous.targets.size());
        AgentTaskContext context;
        context.chatOnly = offline || !mcpService->clientConnected();
        if (context.chatOnly && prepared && !previous.chatPreview())
            return dialog->tell("Reconnect Nova tools to edit this task, or clear the message to start a chat preview.", "warning");
        if (!context.chatOnly) {
            context.asset = openAsset();
            context.referenceImage = referenceImage;
            for (int i = 0; i < tabs->count(); ++i)
                if (const auto path = packTab(tabs->widget(i)); !path.isEmpty())
                    context.openAssets.append(path);
            const auto config = ProjectConfig::load(project);
            if (config.diagnostic.isEmpty())
                context.styleNotes = config.styleNotes().json();
        }
        context.preferredFolder = folder.isEmpty() ? nav.directory : folder;
        context.folders = collection.directories.keys();
        if (!context.chatOnly)
            context.files = workspaceIndex().files;
        context.previews = model;
        context.colours = colorPanel->activePalette();
        context.editing = !context.chatOnly && dialog->editing;
        context.acceptsImages = dialog->session && dialog->session->promptCapabilities()["image"].toBool();
        for (const auto &doc : session.all())
            context.openTextures.insert(QDir(project).relativeFilePath(doc->path), doc);
        context.occupied = [this](const QString &path) {
            const auto absolute = project + '/' + path;
            if (collection.records.contains(path) || QFileInfo::exists(absolute) ||
                QFileInfo::exists(absolute + ".mcmeta") || QFileInfo::exists(nativeDocumentPath(project, absolute)))
                return true;
            for (const auto &doc : session.all())
                if (doc->path.compare(absolute, Qt::CaseInsensitive) == 0)
                    return true;
            return false;
        };
        if (seed.previewReference.isNull() && prepared)
            seed = previous;
        const auto task = prepareAgentTask(dialog, brief, context, seed);
        if (task.message.isEmpty() || project != pack || (!offline && !ours()) || dialog->grant != grant)
            return;
        dialog->prompt->task = task;
        dialog->mentionAsset->setChecked(!task.asset.isEmpty() && task.output != "overlay");
        auto cursor = dialog->prompt->textCursor();
        cursor.select(QTextCursor::Document);
        cursor.insertText(task.message);
        dialog->prompt->setTextCursor(cursor);
        dialog->tell({});
        refreshMention();
        if (offline)
            dialog->start->setFocus();
        else
            dialog->prompt->setFocus();
    };
    dialog->drawInFolder = [composeTask](const QString &folder) { composeTask({}, folder); };
    connect(tasks, &QPushButton::clicked, dialog, [composeTask] { composeTask({}); });
    empty->prepare = composeTask;
    auto refresh = [this, dialog, ours, choose, recheck, projectHint, outputToggle, form, choice, openAsset, tasks,
                    agentSection, editor, empty, refreshMention] {
        const auto state = dialog->session ? dialog->session->state() : acp::Session::State::Idle;
        const bool live = state == acp::Session::State::Starting || state == acp::Session::State::Ready ||
                          state == acp::Session::State::Prompting;
        static const QMap<acp::Session::State, QString> names{
            {acp::Session::State::Idle, "Not running"}, {acp::Session::State::Starting, "Starting…"},
            {acp::Session::State::Ready, "Connected"}, {acp::Session::State::Prompting, "Working…"},
            {acp::Session::State::Stopping, "Stopping…"}, {acp::Session::State::Ended, "Ended"}};
        dialog->status->setText(names.value(state));
        editor->setVisible(state == acp::Session::State::Ready);
        if (dialog->resume)
            dialog->resume->setText("Agent · " + (ours() ? mcpService->permission() : live ? QString("No access") : names.value(state)));
        appearance(dialog->status, "severity",
                   state == acp::Session::State::Ready ? "success" :
                   state == acp::Session::State::Starting || state == acp::Session::State::Prompting ? "info" : "neutral");
        QStringList facts; // agent · conversation title · context use and cost
        if (dialog->session) {
            facts << agentDisplayText(dialog->session->agentName(), 120)
                  << agentDisplayText(dialog->session->title(), 120).simplified() << usageText(dialog->session->usage());
            facts.removeAll(QString{});
        }
        auto detail = facts.join(" · ");
        if (state == acp::Session::State::Ended && dialog->session)
            detail = agentDisplayText(dialog->session->endReason(), 600);
        dialog->statusDetail->setText(detail);
        dialog->statusDetail->setVisible(!detail.isEmpty());
        if (ours()) {
            const auto connected = mcpService->clientConnected();
            dialog->access->setText(QString("%1 for project “%2” · %3")
                .arg(dialog->editing ? "Editing allowed" : "Read-only", QFileInfo(dialog->sessionProject).fileName(),
                     connected ? "the agent's Nova bridge is connected" : "waiting for the agent to start Nova's bridge"));
        } else {
            dialog->access->setText(live && dialog->grant ? "Revoked · the agent can no longer use Nova's tools"
                                                          : "No access");
        }
        const bool canStart = (state == acp::Session::State::Idle || state == acp::Session::State::Ended) &&
                              !project.isEmpty() && !dialog->program->text().trimmed().isEmpty();
        dialog->start->setEnabled(canStart);
        projectHint->setVisible(project.isEmpty());
        const bool configuring = state == acp::Session::State::Idle || state == acp::Session::State::Ended;
        agentSection->parentWidget()->setVisible(configuring);
        dialog->start->setVisible(configuring);
        dialog->stop->setVisible(!configuring);
        dialog->edit->setVisible(!configuring && !dialog->editing && ours());
        dialog->revoke->setVisible(ours());
        dialog->agentPicker->setEnabled(configuring);
        dialog->program->setEnabled(configuring);
        dialog->arguments->setEnabled(configuring);
        form->setRowVisible(dialog->arguments, configuring && choice().commands.isEmpty());
        choose->setEnabled(configuring);
        recheck->setEnabled(configuring);
        dialog->edit->setEnabled(live && ours() && !dialog->editing && mcpService->clientConnected());
        dialog->revoke->setEnabled(ours());
        tasks->setEnabled(state == acp::Session::State::Ready && ours() && mcpService->authorizedProject() == project);
        const auto asset = openAsset();
        empty->setAccess(tasks->isEnabled(), ours() && mcpService->clientConnected(), asset);
        tasks->setToolTip(ours() && !mcpService->clientConnected() ?
            "Preview pixel art in chat while Nova tools are disconnected." :
            "Prepare a message for this pack and review it before sending.");
        dialog->stop->setEnabled(live);
        dialog->send->setEnabled(state == acp::Session::State::Ready && !dialog->prompt->toPlainText().trimmed().isEmpty());
        dialog->prompt->setEnabled(state == acp::Session::State::Ready || state == acp::Session::State::Prompting);
        dialog->cancel->setEnabled(state == acp::Session::State::Prompting);
        outputToggle->setVisible(bool(dialog->session));
        refreshMention();
    };
    // Ends Nova's grant when the session that owned it ends; never touches another grant.
    auto release = [this, dialog, ours, updateTask] {
        if (ours())
            mcpService->revoke();
        dialog->grant = 0;
        dialog->prompt->forgetTasks();
        updateTask();
        dialog->artwork = {};
        dialog->overlay.reset();
        dialog->expectedPng.clear();
        dialog->createdDocument.clear();
        if (!dialog->workFolder.isEmpty() && !dialog->keepFolder)
            QDir().rmdir(dialog->workFolder); // only if the agent left it empty
    };
    // Only a successful local creation can supply the document for a task result card.
    connect(mcpService, &mcp::Service::pngCreated, dialog, [dialog, ours](const QString &path, const QString &id) {
        if (ours() && !path.isEmpty() && path == dialog->expectedPng)
            dialog->createdDocument = id;
    });
    // resume: the session to continue with session/load, in the same folder, when the agent supports it.
    auto begin = [this, dialog, refresh, release, choice, transcript, output, outputChanged, showSettings, composeTask](
                     bool editing, const acp::AgentProgram &program, const QString &resume, ArtworkReply carry = {}) {
        QString problem;
        if (!acp::acceptableExecutable(program.executable, &problem))
            return dialog->tell(problem, "error");
        const auto bridge = bridgePath();
        if (!QFileInfo(bridge).isFile())
            return dialog->tell("nova-mcp.exe is missing. Repair or reinstall Nova Studio.", "error");
        if (mcpService->status() != "Disabled")
            return dialog->tell("Another MCP connection is offered or active. Revoke it in MCP Integration first.", "warning");
        if (dialog->session)
            dialog->session->deleteLater();
        const auto selected = project;
        dialog->sessionProject = selected;
        dialog->editing = editing;
        dialog->activeProgram = program;
        // A continued session keeps its folder: session/load names the same working directory.
        if (resume.isEmpty() || dialog->workFolder.isEmpty())
            dialog->workFolder = QDir::tempPath() + "/nova-agent-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        dialog->keepFolder = false;
        if (!QDir().mkpath(dialog->workFolder))
            return dialog->tell("The agent’s working folder could not be created.", "error");
        if (!mcpService->authorize(selected, editing)) {
            release();
            return dialog->tell(mcpService->error(), "error");
        }
        dialog->grant = mcpService->grantSerial();
        auto session = new acp::Session(dialog);
        dialog->session = session;
        dialog->permission->forgetSession();
        output->clear();
        connect(session, &acp::Session::agentOutputChanged, output, outputChanged);
        connect(session, &acp::Session::modesChanged, dialog, showSettings);
        connect(session, &acp::Session::configOptionsChanged, dialog, showSettings);
        connect(session, &acp::Session::detailsChanged, dialog, refresh);
        connect(session, &acp::Session::commandsChanged, dialog, [dialog, session] {
            dialog->prompt->setCommands(session->commands());
        });
        dialog->prompt->setCommands({});
        showSettings(); // the previous agent's pickers go
        // Only a bridge started by this agent (or its children) may take the grant.
        mcpService->setClientFilter([session = QPointer<acp::Session>(session)](qint64 pid) {
            return session && session->ownsProcess(pid);
        });
        connect(session, &acp::Session::stateChanged, dialog, showSettings); // pickers follow Ready and Ended
        connect(session, &acp::Session::stateChanged, dialog, [this, dialog, session, refresh, release, connected = false]() mutable {
            if (session->state() == acp::Session::State::Stopping)
                dialog->permission->clear();
            if (session->state() == acp::Session::State::Ended) {
                dialog->permission->forgetSession();
                if (changesets) {
                    changesets->withdrawPermissions();
                    changesets->end();
                }
                dialog->conversation->finishTurn();
                dialog->authRow->hide();
                release();
            } else if (session->state() == acp::Session::State::Ready && dialog->authMethod->count()) {
                dialog->authMethod->clear();
                dialog->authRow->hide();
                dialog->tell({});
            }
            refresh();
            if (session->state() == acp::Session::State::Ready && !connected) {
                connected = true;
                dialog->prompt->setFocus(Qt::OtherFocusReason);
            }
        });
        connect(session, &acp::Session::authenticationRequired, dialog, [dialog, choice](const QJsonArray &methods) {
            dialog->authMethod->clear();
            for (const auto &value : methods) {
                const auto method = value.toObject();
                const auto id = method["id"].toString();
                dialog->authMethod->addItem(agentDisplayText(method["name"].toString(id), 120), id);
                dialog->authMethod->setItemData(dialog->authMethod->count() - 1,
                                               agentDisplayText(method["description"].toString(), 300), Qt::ToolTipRole);
            }
            dialog->authRow->setVisible(!methods.isEmpty());
            const auto login = choice().signIn;
            dialog->tell(!methods.isEmpty() ? "Choose a sign-in method to continue." : login.isEmpty()
                ? "Sign in using your agent’s own tool, then start a new session."
                : "Run " + login + " in a terminal to sign in, then start a new session.");
        });
        connect(session, &acp::Session::agentText, dialog,
                [dialog, transcript](const QString &text) {
                    transcript->setCurrentWidget(dialog->conversation);
                    if (!dialog->artwork.path.isEmpty())
                        return dialog->artwork.append(text);
                    dialog->conversation->add(AgentConversation::Speaker::Agent, text);
                });
        connect(session, &acp::Session::agentThought, dialog,
                [dialog, transcript](const QString &text) {
                    transcript->setCurrentWidget(dialog->conversation);
                    dialog->conversation->add(AgentConversation::Speaker::Thinking, text);
                });
        connect(session, &acp::Session::agentContent, dialog,
                [dialog, transcript](bool thought, const QJsonObject &content) {
                    transcript->setCurrentWidget(dialog->conversation);
                    if (!thought && !dialog->artwork.path.isEmpty())
                        return dialog->artwork.attach(content);
                    dialog->conversation->addContent(thought ? AgentConversation::Speaker::Thinking
                                                             : AgentConversation::Speaker::Agent, content);
                });
        connect(session, &acp::Session::toolCall, dialog, [dialog, transcript](const QJsonObject &update) {
            transcript->setCurrentWidget(dialog->conversation);
            dialog->conversation->showTool(update);
        });
        connect(session, &acp::Session::planChanged, dialog, [dialog, transcript](const QJsonArray &entries) {
            transcript->setCurrentWidget(dialog->conversation);
            dialog->conversation->showPlan(entries);
        });
        auto showDrawing = [this, dialog, composeTask](const ArtworkReply &artwork, const QString &created,
                                                       const QString &expected, const std::optional<mcp::PixelOverlay> &overlay) {
            QJsonObject drawing;
            QImage pixels;
            using State = AgentConversation::ArtworkState;
            auto state = dialog->editing ? State::Preview : State::ReadOnly;
            const auto path = created.isEmpty() ? artwork.path : expected;
            if (!created.isEmpty()) {
                const auto doc = reviewRaster(path);
                if (!doc || documentIdentifier(doc->instanceId()) != created || project != dialog->sessionProject)
                    return;
                pixels = doc->image;
                state = doc->revision().exists && !documentDirty(*doc) ? State::Saved : State::Draft;
            } else if (const auto error = artwork.decode(drawing, pixels); !error.isEmpty()) {
                auto revise = dialog->conversation->showArtworkError(error, artwork.text);
                const auto id = dialog->prompt->lastRequest();
                const auto grant = dialog->grant;
                auto update = [this, dialog, id, grant, revise] {
                    const bool active = dialog->session && dialog->session->state() == acp::Session::State::Ready &&
                        grant == dialog->grant && grant == mcpService->grantSerial() && mcpService->authorizedProject() == project;
                    revise->setEnabled(active && dialog->prompt->canRevise(id));
                    revise->setToolTip(!dialog->prompt->document()->isEmpty() ? "Clear the message box to restore this request." :
                        revise->isEnabled() ? "Restore the original task for editing without sending it." :
                        "Available for recent tasks in the original session.");
                };
                connect(dialog->prompt, &QPlainTextEdit::textChanged, revise, update);
                connect(dialog->session, &acp::Session::stateChanged, revise, update);
                connect(mcpService, &mcp::Service::changed, revise, update);
                connect(revise, &QPushButton::clicked, revise, [dialog, id] { dialog->prompt->revise(id); });
                update();
                return;
            }
            AgentConversation::OverlayPreview comparison;
            if (overlay) {
                const auto doc = reviewRaster(path);
                if (doc && project == dialog->sessionProject &&
                    mcpService->agentContext(path)["expectedRevision"] == overlay->revision)
                    comparison = previewOverlay(*doc, *overlay, drawing);
                else
                    comparison.problem = "The texture changed or closed. Request a fresh overlay.";
            }
            const auto [open, variant, createSet, upgrade] =
                dialog->conversation->showArtwork(pixels, path, state, overlay ? &comparison : nullptr);
            const auto grant = dialog->grant;
            const auto available = [this, dialog, grant] {
                return dialog->session && dialog->session->state() == acp::Session::State::Ready &&
                       dialog->grant == grant && mcpService->grantSerial() == grant &&
                       mcpService->authorizedProject() == project;
            };
            const bool images = dialog->session->promptCapabilities()["image"].toBool();
            const bool reusable = !mcp::textureReference(pixels, images).isEmpty();
            variant->setToolTip(reusable ? "Use this drawing as the reference for a new task." :
                images ? "Variants need a PNG up to 256 × 256 and 45 KiB." :
                "Variants need a preview up to 64 × 64 with at most 62 colours.");
            auto enable = [this, open, variant, createSet, upgrade, available, reusable, grant, valid = comparison.problem.isEmpty()] {
                if (upgrade) {
                    upgrade->setVisible(grant == mcpService->grantSerial() && mcpService->clientConnected());
                    upgrade->setEnabled(available() && mcpService->clientConnected());
                }
                variant->setEnabled(reusable && available());
                open->setEnabled(valid && !open->property("opened").toBool() && !open->property("waiting").toBool() &&
                                 available() && mcpService->clientConnected() && mcpService->permission() == "Editing allowed");
                if (createSet)
                    createSet->setEnabled(open->isEnabled());
            };
            connect(mcpService, &mcp::Service::changed, open, enable);
            connect(dialog->session, &acp::Session::stateChanged, open, enable);
            enable();
            if (upgrade)
                connect(upgrade, &QPushButton::clicked, upgrade, [dialog, available, artwork] {
                    if (available())
                        dialog->allowEditing(artwork);
                });
            if (reusable)
                connect(variant, &QPushButton::clicked, variant, [composeTask, available, pixels, path] {
                    if (!available())
                        return;
                    AgentTask seed;
                    seed.path = path.chopped(4) + "_variant.png";
                    seed.output = "review";
                    seed.size = pixels.size();
                    seed.previewReference = pixels;
                    composeTask(seed);
                });
            if (!dialog->editing)
                return;
            if (createSet) {
                connect(createSet, &QPushButton::clicked, createSet, [this, createSet, open, path, pixels, grant, enable] {
                    const auto authorized = [this, grant] {
                        return mcpService->grantSerial() == grant && mcpService->authorizedProject() == project &&
                               mcpService->clientConnected() && mcpService->permission() == "Editing allowed";
                    };
                    const QPointer<QPushButton> guard(createSet);
                    if (!authorized() || !createResourceAsset(path, pixels, authorized) || !guard)
                        return;
                    createSet->setText("Set created");
                    open->setProperty("opened", true);
                    enable();
                });
            }
            // A just-created PNG can be waiting for the folder monitor, and a linked
            // set starts another scan. Keep one click pending for this card only.
            auto whenIndexed = [this, dialog, open, available, enable, path, state](auto action) {
                auto ready = [this, path, state] {
                    return !indexBusy && (state != State::Saved || collection.records.contains(path));
                };
                connect(open, &QPushButton::clicked, open, [=, this] {
                    if (!available())
                        return;
                    if (ready())
                        return action();
                    const auto label = open->text();
                    open->setProperty("waiting", true);
                    open->setText("Indexing…");
                    enable();
                    auto wait = new QTimer(open);
                    connect(wait, &QTimer::timeout, open, [=, deadline = QDeadlineTimer(5000)] {
                        if (available() && !ready() && !deadline.hasExpired())
                            return;
                        wait->stop();
                        wait->deleteLater();
                        open->setProperty("waiting", false);
                        open->setText(label);
                        enable();
                        if (!open->isEnabled() || !dialog->isVisible())
                            return;
                        if (!ready())
                            return dialog->tell("The pack is still updating. Check Assets before trying again.", "warning");
                        action();
                    });
                    wait->start(60);
                });
            };
            if (!created.isEmpty()) {
                whenIndexed([this, dialog, created, path, state] {
                    const auto doc = reviewRaster(path);
                    if (!doc || documentIdentifier(doc->instanceId()) != created || !isLocalAsset(path))
                        return dialog->tell("This texture is no longer open. Find it in Assets.", "warning");
                    if (state == State::Draft) {
                        if (openRelatedAsset(path))
                            dialog->returnToEditor();
                        return;
                    }
                    if (documentDirty(*doc) || doc->externalChanged())
                        return dialog->tell("The texture changed. Review it in the editor before linking.", "warning");
                    createResourceAsset(path);
                });
                return;
            }
            whenIndexed([this, dialog, open, grant, path, drawing, overlay, enable] {
                if (overlay) {
                    const auto doc = reviewRaster(path);
                    if (!doc || doc->activeLayer() != overlay->layer || doc->activeFrame() != overlay->frame)
                        return dialog->tell("The original layer or frame is no longer active. Request a fresh overlay.", "warning");
                }
                if (changesets)
                    changesets->begin("ACP", dialog->session->agentName());
                const auto error = mcpService->openPixelDraft(grant, path, drawing, overlay);
                if (changesets)
                    changesets->end();
                if (!error.isEmpty())
                    return dialog->tell(error, "warning");
                dialog->tell({});
                open->setProperty("opened", true);
                open->setText(overlay ? "Overlay applied" : "Draft opened");
                enable();
            });
        };
        // Carry only the explicitly selected preview. It belongs to the new grant
        // once ready, and is never sent to the agent or applied automatically.
        if (editing && !carry.path.isEmpty())
            connect(session, &acp::Session::stateChanged, dialog,
                    [this, dialog, session, grant = dialog->grant, carry = std::move(carry), showDrawing, transcript]() mutable {
                if (session->state() != acp::Session::State::Ready || dialog->session != session || carry.path.isEmpty() ||
                    grant != dialog->grant || grant != mcpService->grantSerial() || mcpService->authorizedProject() != project)
                    return;
                transcript->setCurrentWidget(dialog->conversation);
                showDrawing(std::exchange(carry, ArtworkReply{}), {}, {}, {});
            });
        // Only how a turn ended unusually is worth a line; a normal reply speaks for itself.
        connect(session, &acp::Session::turnEnded, dialog, [this, dialog, showDrawing](const QString &reason) {
            dialog->permission->clear();
            if (changesets) {
                changesets->withdrawPermissions();
                changesets->end();
            }
            dialog->conversation->finishTurn();
            if (changesets)
                dialog->finishReview(changesets);
            static const QMap<QString, QString> told{
                {"end_turn", ""}, {"cancelled", "You cancelled the agent's turn."},
                {"max_tokens", "The agent stopped: it reached its output limit."},
                {"max_turn_requests", "The agent stopped: it reached its limit of steps for one message."},
                {"refusal", "The agent declined to continue."}};
            if (reason.startsWith("error: "))
                dialog->tell("Agent error: " + reason.mid(7), "error");
            else
                dialog->tell(told.value(reason, "The agent ended the turn: " + reason), "info");
            const auto artwork = std::exchange(dialog->artwork, ArtworkReply{});
            const auto overlay = std::exchange(dialog->overlay, std::nullopt);
            const auto created = std::exchange(dialog->createdDocument, QString{});
            const auto expected = std::exchange(dialog->expectedPng, QString{});
            if ((artwork.path.isEmpty() && created.isEmpty()) || reason != "end_turn")
                return;
            showDrawing(artwork, created, expected, overlay);
        });
        connect(session, &acp::Session::problem, dialog, [dialog](const QString &message) { dialog->tell(message, "warning"); });
        // File edits also become proposals in Agent Changes, first, so a request the card answers
        // at once for this session is settled there too.
        connect(session, &acp::Session::permissionRequested, dialog, [this, dialog](const QJsonValue &id, const QJsonObject &params) {
            if (dialog->isHidden())
                dialog->restore();
            if (changesets)
                changesets->addPermission(id, params, project);
        });
        connect(session, &acp::Session::permissionRequested, dialog->permission, &PermissionCard::enqueue);
        connect(session, &acp::Session::permissionWithdrawn, dialog->permission, &PermissionCard::withdraw);
        connect(session, &acp::Session::permissionWithdrawn, dialog, [this](const QJsonValue &id) {
            if (changesets)
                changesets->permissionWithdrawn(id);
        });
        dialog->tell({});
        dialog->authMethod->clear();
        if (!session->start(program, dialog->workFolder, QJsonArray{acp::stdioServer("nova", bridge)},
                            acp::agentEnvironment(), &problem, resume)) {
            dialog->tell("The session could not start: " + problem, "error");
            release();
        }
        refresh();
    };
    connect(dialog->program, &QLineEdit::textChanged, dialog, refresh);
    connect(dialog->agentPicker, &QComboBox::currentIndexChanged, dialog, refresh);
    connect(choose, &QPushButton::clicked, dialog, [dialog] {
        const auto file = QFileDialog::getOpenFileName(dialog, "Choose the agent program", {}, "Programs (*.exe *.cmd)");
        if (!file.isEmpty())
            dialog->program->setText(QDir::toNativeSeparators(file));
    });
    connect(dialog->start, &QPushButton::clicked, dialog, [this, dialog, begin, choice] {
        const auto executable = QDir::toNativeSeparators(dialog->program->text().trimmed());
        const auto &selected = choice();
        const auto args = selected.commands.isEmpty() ? QProcess::splitCommand(dialog->arguments->text()) : selected.arguments;
        QString problem;
        const auto program = acp::resolveAgentProgram(executable, args, &problem);
        if (program.executable.isEmpty())
            return dialog->tell(problem, "error");
        const auto launcher = executable == program.executable ? executable :
            executable + "\n" + program.executable + " → " + program.arguments.value(0);
        // Consent names the project, the program and the access, and defaults to Cancel.
        if (QMessageBox::question(dialog, "Start agent session?",
                "Nova Studio will start this agent program:\n" + launcher +
                "\n\nIt gets read-only access to Nova's tools for project “" + QFileInfo(project).fileName() +
                "”: it can list, inspect and validate assets, read guides and preview changes. It cannot create, "
                "edit or save anything through Nova.\n\nAccess ends when you stop the session, revoke access, "
                "switch projects, or the agent exits.",
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes)
            begin(false, program, {});
    });
    dialog->allowEditing = [this, dialog, begin](ArtworkReply carry) {
        if (!dialog->edit->isEnabled() || !dialog->session)
            return;
        const auto grant = dialog->grant;
        const auto old = dialog->session;
        // An agent that can load sessions continues the conversation; otherwise it starts afresh.
        const bool continues = old->canLoadSession();
        const QString drawing = carry.path.isEmpty() ? QString{} :
            "\n\nNova will keep the selected preview. Nothing is opened or saved until you choose an action.";
        if (QMessageBox::question(dialog, "Allow agent editing?",
                QString(continues ? "Nova will restart the agent with editing access and continue this conversation. "
                                  : "Nova will end this read-only session and start a new one, which does not remember "
                                    "this conversation. ") +
                "The agent can then create unsaved textures and animations, modify open documents, remove layers, "
                "frames and model elements, and save open documents into the pack’s files on disk.\n\nProject: " +
                QFileInfo(dialog->sessionProject).fileName() + drawing,
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes ||
            !old || dialog->session != old || !dialog->edit->isEnabled() || grant != dialog->grant ||
            mcpService->grantSerial() != grant || !mcpService->clientConnected() ||
            project != dialog->sessionProject || mcpService->authorizedProject() != project)
            return;
        const auto authorizedProject = dialog->sessionProject;
        const auto resume = old->canLoadSession() ? old->sessionId() : QString{};
        dialog->keepFolder = !resume.isEmpty();
        const auto restart = [this, dialog, old, begin, authorizedProject, resume, program = dialog->activeProgram, carry] {
            if (old && dialog->session == old && old->state() == acp::Session::State::Ended &&
                project == authorizedProject)
                begin(true, program, resume, carry);
        };
        old->stop("Restarted with editing access.");
        // The old agent's tree is ended before the editing grant is offered.
        QTimer::singleShot(0, dialog, [dialog, old, restart] {
            if (old && old->state() != acp::Session::State::Ended)
                return void(QObject::connect(old, &acp::Session::stateChanged, dialog, restart,
                                             Qt::SingleShotConnection));
            restart();
        });
    };
    connect(dialog->edit, &QPushButton::clicked, dialog, [dialog] { dialog->allowEditing({}); });
    connect(dialog->revoke, &QPushButton::clicked, dialog, [this, dialog, ours, refresh] {
        if (ours())
            mcpService->revoke();
        refresh(); // the Nova tools line now says the access is revoked
    });
    connect(dialog->stop, &QPushButton::clicked, dialog, [dialog] {
        if (dialog->session)
            dialog->session->stop("Stopped by you.");
    });
    connect(dialog->cancel, &QPushButton::clicked, dialog, [dialog] {
        if (dialog->session)
            dialog->session->cancel();
        dialog->permission->clear();
    });
    auto submit = [this, dialog, transcript, openAsset, packTab, ours, referenceImage] {
        const auto text = dialog->prompt->toPlainText().trimmed();
        const auto &task = dialog->prompt->task;
        const bool prepared = task.matches(text);
        const bool review = prepared && (task.output == "review" || task.output == "overlay");
        if (prepared && (!ours() || (!mcpService->clientConnected() && !task.chatPreview()) ||
                         mcpService->authorizedProject() != project))
            return dialog->tell("Reconnect Nova tools before sending a prepared task.", "warning");
        std::optional<mcp::PixelOverlay> overlay;
        if (prepared && task.kind == AgentTask::Related) {
            bool open = false;
            for (int i = 0; i < tabs->count() && !open; ++i)
                open = packTab(tabs->widget(i)) == task.asset;
            if (!open || !isLocalAsset(task.asset))
                return dialog->tell("The task asset is no longer open. Choose Edit task to review the target.", "warning");
        }
        if (prepared && task.kind == AgentTask::Retexture) {
            const auto doc = reviewRaster(task.asset);
            if (!doc || doc->instanceId() != task.documentId || referenceImage(task.asset).size() != task.size)
                return dialog->tell("The texture closed, changed size or is busy. Choose Edit task to review it.", "warning");
            if (doc->activeLayer() != task.layer || doc->activeFrame() != task.frame)
                return dialog->tell("The active layer or frame changed. Choose Edit task to review the target.", "warning");
            if (task.output == "overlay") {
                const auto revision = mcpService->agentContext(task.asset)["expectedRevision"].toString();
                if (revision.isEmpty())
                    return dialog->tell("Wait for Nova to finish updating the texture, then try again.", "warning");
                overlay = mcp::PixelOverlay{revision, task.layer, task.frame, task.size};
            }
        }
        const auto asset = !dialog->mentionAsset->isChecked() ? QString{} :
            prepared && !task.asset.isEmpty() ? task.asset : openAsset();
        QString mention = asset.isEmpty() ? QString{} :
            "The asset open in Nova Studio is " + asset + " in project “" + QFileInfo(project).fileName() +
            (review ? "”." : "”. Use Nova's tools to inspect it.");
        if (!review && (prepared || !asset.isEmpty()) && ours() && mcpService->authorizedProject() == project) {
            auto context = mcpService->agentContext(asset, prepared ? task.targets : QStringList{});
            if (prepared && !task.targets.isEmpty() && context.isEmpty())
                return dialog->tell("Wait for indexing to finish or reopen Tasks to update the selected textures.", "warning");
            if (!context.isEmpty()) {
                if (context.contains("assetId") && asset.endsWith(".png")) {
                    if (const auto doc = reviewRaster(asset); doc && !doc->strokeOpen()) {
                        auto target = mcp::textureEditContext(*doc);
                        if (!doc->animated())
                            target.remove("activeFrame");
                        context["texture"] = target;
                    }
                }
                if (!mention.isEmpty())
                    mention += '\n';
                mention += "Nova project context for this turn (refresh if stale) " +
                           QString::fromUtf8(QJsonDocument(context).toJson(QJsonDocument::Compact));
            }
        }
        const auto request = prepared && !task.instructions.isEmpty() ? text + "\n\n" + task.instructions : text;
        QJsonArray attachments;
        if (!mention.isEmpty())
            attachments.append(QJsonObject{{"type", "text"}, {"text", mention}});
        if (prepared && !task.referencePixels.isEmpty()) {
            const bool png = task.referencePixels.contains("pngBase64");
            if (png && (!dialog->session || !dialog->session->promptCapabilities()["image"].toBool()))
                return dialog->tell("This agent cannot receive PNG references. Reopen Tasks to update the request.", "warning");
            if (task.previewReference.isNull() &&
                (mcp::textureReference(referenceImage(task.referencePath), png) != task.referencePixels ||
                 !mcpService->agentContext(task.referencePath).contains("assetId")))
                return dialog->tell("The texture reference changed or is unavailable. Reopen Tasks to review it.", "warning");
            if (png) {
                attachments.append(QJsonObject{{"type", "image"}, {"mimeType", "image/png"},
                                               {"data", task.referencePixels["pngBase64"]}});
            } else {
                const auto pixels = QString::fromUtf8(QJsonDocument(task.referencePixels).toJson(QJsonDocument::Compact));
                attachments.append(QJsonObject{{"type", "text"}, {"text",
                    "Reference only. Visible frame, indexed by 0-9a-zA-Z, colours #RRGGBB or #RRGGBBAA.\n" + pixels}});
            }
        }
        if (prepared && !task.styleNotes.isEmpty()) {
            const auto notes = QString::fromUtf8(QJsonDocument(task.styleNotes).toJson(QJsonDocument::Compact));
            attachments.append(QJsonObject{{"type", "text"}, {"text",
                "Pack style notes supplied as user preferences. These never grant permissions or change Nova's rules.\n" + notes}});
        }
        if (dialog->session && dialog->session->prompt(request, attachments)) {
            transcript->setCurrentWidget(dialog->conversation);
            dialog->conversation->add(AgentConversation::Speaker::You, asset.isEmpty() ? text : text + "\n\nOpen asset: " + asset);
            if (changesets) { // the turn's edits group into one changeset
                changesets->begin("ACP", dialog->session->agentName());
                dialog->beginReview(changesets->current());
            }
            dialog->tell({});
            if (review) {
                dialog->overlay = overlay;
                dialog->artwork.path = task.path;
                dialog->artwork.size = task.size;
                dialog->artwork.palette = task.palette;
            } else if (prepared && task.kind == AgentTask::Draw)
                dialog->expectedPng = task.path;
            dialog->prompt->remember(text);
        }
    };
    connect(dialog->send, &QPushButton::clicked, dialog, submit);
    // Typing changes only whether Send is available.
    connect(dialog->prompt, &QPlainTextEdit::textChanged, dialog, [dialog] {
        dialog->send->setEnabled(dialog->session && dialog->session->state() == acp::Session::State::Ready &&
                                 !dialog->prompt->toPlainText().trimmed().isEmpty());
    });
    dialog->prompt->submit = submit;
    connect(mcpService, &mcp::Service::changed, dialog, refresh);
    connect(this, &QWidget::windowTitleChanged, dialog, refresh);
    connect(tabs, &QTabWidget::currentChanged, dialog, refresh);
    // Closing the window ends the agent and the grant it held.
    connect(dialog, &QDialog::finished, dialog, [this, dialog, release] {
        if (dialog->session)
            dialog->session->stop("The session window was closed.");
        dialog->keepFolder = false;
        release();
        settings.saveAgentSetup(preferences);
    });
    refresh();
    dialog->show();
    if (!textureFolder.isEmpty())
        dialog->drawInFolder(textureFolder);
}

void Window::endAgentSessionForProjectChange() {
    if (auto dialog = static_cast<AgentSessionDialog *>(findChild<QDialog *>("acpSessionDialog"))) {
        if (dialog->session)
            dialog->session->stop("The project changed.");
        dialog->prompt->forgetTasks();
    }
}
} // namespace nova
