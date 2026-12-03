#include "data/commandregistry.h"

#include <QSet>

#include <algorithm>

namespace {

bool isWordStart(const QString &text, int index)
{
    if (index <= 0)
        return true;
    const QChar previous = text.at(index - 1);
    const QChar current = text.at(index);
    if (previous.isSpace() || QStringLiteral(":：/\\-_.()（）「」[]").contains(previous))
        return true;
    // 驼峰：exportCsv 的 C；中英文交界(「导出CSV」的 C)
    if (current.isUpper() && previous.isLower())
        return true;
    return (current.unicode() < 128) != (previous.unicode() < 128);
}

// 一个词(不含空格)的匹配：连续子串优先，否则字母依次出现
int matchToken(const QString &text, const QString &token, QList<int> *positions)
{
    const QString lower = text.toLower();
    const QString needle = token.toLower();
    if (needle.isEmpty())
        return 0;

    // 连续子串：挑最好的一处(词首 > 其他，越靠前越好)
    int best = -1;
    int bestAt = -1;
    for (int at = lower.indexOf(needle); at >= 0; at = lower.indexOf(needle, at + 1)) {
        int score = 0;
        if (at == 0)
            score = 1000;
        else if (isWordStart(text, at))
            score = 800 - at;
        else
            score = 600 - at;
        if (score > best) {
            best = score;
            bestAt = at;
        }
    }
    if (bestAt >= 0) {
        if (positions) {
            for (int i = 0; i < needle.size(); ++i)
                positions->append(bestAt + i);
        }
        return best + needle.size() * 4;
    }

    // 字母依次出现：优先落在词首(「ec」→「Export Csv」)，连续的加分，跳得远的扣分
    QList<int> found;
    int score = 300;
    int from = 0;
    for (int n = 0; n < needle.size(); ++n) {
        const QChar ch = needle.at(n);
        int pick = -1;
        // 先找后面最近的词首，找不到再找最近的任意位置
        for (int i = from; i < lower.size(); ++i) {
            if (lower.at(i) == ch && isWordStart(text, i)) {
                pick = i;
                break;
            }
        }
        const int plain = lower.indexOf(ch, from);
        if (plain < 0)
            return -1;
        // 紧接着上一个字母的连续匹配比远处的词首好
        if (pick < 0 || (!found.isEmpty() && plain == found.last() + 1))
            pick = plain;
        if (isWordStart(text, pick))
            score += 12;
        if (!found.isEmpty()) {
            if (pick == found.last() + 1)
                score += 8;
            else
                score -= qMin(20, pick - found.last());
        }
        found.append(pick);
        from = pick + 1;
    }
    if (positions)
        positions->append(found);
    return qMax(1, score - found.first());
}

} // namespace

QString CommandRegistry::Command::label() const
{
    return category.isEmpty() ? title : category + QStringLiteral(": ") + title;
}

CommandRegistry::CommandRegistry(QObject *parent)
    : QObject(parent)
{
}

bool CommandRegistry::add(const Command &command)
{
    if (command.id.isEmpty() || contains(command.id))
        return false;
    m_entries.append({command, command.source, {}});
    return true;
}

void CommandRegistry::addProvider(const QString &source, const Provider &provider)
{
    if (provider)
        m_entries.append({{}, source, provider});
}

void CommandRegistry::removeSource(const QString &source)
{
    m_entries.removeIf([&source](const Entry &entry) { return entry.source == source; });
}

bool CommandRegistry::contains(const QString &id) const
{
    return std::any_of(m_entries.cbegin(), m_entries.cend(),
                       [&id](const Entry &entry) { return !entry.provider && entry.command.id == id; });
}

bool CommandRegistry::setKeyText(const QString &id, const QString &keyText)
{
    for (Entry &entry : m_entries) {
        if (!entry.provider && entry.command.id == id) {
            entry.command.keyText = keyText;
            return true;
        }
    }
    return false;
}

QList<CommandRegistry::Command> CommandRegistry::all() const
{
    // 固定命令的 ID 先记下：动态命令跟它撞了不要(不管谁先登记)
    QSet<QString> seen;
    for (const Entry &entry : m_entries) {
        if (!entry.provider)
            seen.insert(entry.command.id);
    }
    QList<Command> ordered;
    for (const Entry &entry : m_entries) {
        if (!entry.provider) {
            ordered.append(entry.command);
            continue;
        }
        for (Command command : entry.provider()) {
            if (command.source.isEmpty())
                command.source = entry.source;
            // 动态命令跟固定命令(或前面的动态命令)撞了 ID 的不要
            if (command.id.isEmpty() || seen.contains(command.id))
                continue;
            seen.insert(command.id);
            ordered.append(command);
        }
    }
    return ordered;
}

bool CommandRegistry::find(const QString &id, Command *out) const
{
    for (const Command &command : all()) {
        if (command.id == id) {
            if (out)
                *out = command;
            return true;
        }
    }
    return false;
}

bool CommandRegistry::execute(const QString &id)
{
    Command command;
    if (!find(id, &command) || !command.run || !command.isEnabled())
        return false;
    // 先记最近使用再执行：执行里可能弹模态对话框，回来时列表已经是新的顺序
    m_recent.removeAll(id);
    m_recent.prepend(id);
    while (m_recent.size() > kMaxRecent)
        m_recent.removeLast();
    emit recentChanged();
    command.run();
    emit executed(id);
    return true;
}

void CommandRegistry::setRecent(const QStringList &ids)
{
    m_recent.clear();
    for (const QString &id : ids) {
        if (!id.isEmpty() && !m_recent.contains(id) && m_recent.size() < kMaxRecent)
            m_recent.append(id);
    }
}

int CommandRegistry::matchScore(const QString &text, const QString &query, QList<int> *positions)
{
    const QStringList tokens = query.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (tokens.isEmpty())
        return 0;
    int total = 0;
    QList<int> all;
    for (const QString &token : tokens) {
        QList<int> found;
        const int score = matchToken(text, token, &found);
        if (score < 0)
            return -1;
        total += score;
        all.append(found);
    }
    if (positions) {
        std::sort(all.begin(), all.end());
        all.erase(std::unique(all.begin(), all.end()), all.end());
        *positions = all;
    }
    return total;
}

QList<CommandRegistry::Match> CommandRegistry::search(const QString &text) const
{
    const QString query = text.trimmed();
    QList<Match> result;
    const QList<Command> commands = all();
    auto recentRank = [this](const QString &id) {
        const int at = int(m_recent.indexOf(id));
        return at < 0 ? int(m_recent.size()) : at;
    };

    if (query.isEmpty()) {
        for (const Command &command : commands) {
            if (command.isEnabled())
                result.append({command, 0, {}});
        }
        std::stable_sort(result.begin(), result.end(), [&recentRank](const Match &a, const Match &b) {
            return recentRank(a.command.id) < recentRank(b.command.id);
        });
        return result;
    }

    for (const Command &command : commands) {
        if (!command.isEnabled())
            continue;
        // 标题单独比一次：输入的是标题开头时，不因为前面有分类就算成「中间的子串」
        const QString label = command.label();
        QList<int> labelPositions;
        int score = matchScore(label, query, &labelPositions);
        if (!command.category.isEmpty()) {
            QList<int> titlePositions;
            const int titleScore = matchScore(command.title, query, &titlePositions);
            if (titleScore > score) {
                const int offset = int(label.size() - command.title.size());
                for (int &position : titlePositions)
                    position += offset;
                score = titleScore;
                labelPositions = titlePositions;
            }
        }
        // 名字对不上时也按命令 ID 找(acme.readAll、velix.exportCsv)：中文标题也能用英文搜到，排在名字匹配的后面
        if (score < 0) {
            const int idScore = matchScore(command.id, query);
            if (idScore < 0)
                continue;
            score = qMax(1, idScore / 4);
            labelPositions.clear();
        }
        result.append({command, score, labelPositions});
    }
    std::stable_sort(result.begin(), result.end(), [&recentRank](const Match &a, const Match &b) {
        if (a.score != b.score)
            return a.score > b.score;
        return recentRank(a.command.id) < recentRank(b.command.id);
    });
    return result;
}
