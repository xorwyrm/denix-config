#include "notificationstacks.h"
#include <algorithm>

void NotificationStacks::setHistory(QAbstractItemModel *model)
{
    if (m_history == model)
        return;
    if (m_history)
        disconnect(m_history, nullptr, this, nullptr);
    m_history = model;
    observe(model);
    refresh();
    Q_EMIT historyChanged();
}

void NotificationStacks::setBanners(QAbstractItemModel *model)
{
    if (m_banners == model)
        return;
    if (m_banners)
        disconnect(m_banners, nullptr, this, nullptr);
    m_banners = model;
    observe(model);
    refresh();
    Q_EMIT bannersChanged();
}

void NotificationStacks::observe(QAbstractItemModel *model)
{
    if (!model)
        return;
    connect(model, &QAbstractItemModel::rowsInserted, this, &NotificationStacks::update);
    connect(model, &QAbstractItemModel::rowsRemoved, this, &NotificationStacks::update);
    connect(model, &QAbstractItemModel::rowsMoved, this, &NotificationStacks::update);
    connect(model, &QAbstractItemModel::layoutChanged, this, &NotificationStacks::update);
    connect(model, &QAbstractItemModel::modelReset, this, &NotificationStacks::update);
    connect(model, &QObject::destroyed, this, &NotificationStacks::update);
    connect(model, &QAbstractItemModel::dataChanged, this,
            [this, model](const QModelIndex &first, const QModelIndex &last, const QList<int> &roles) {
        // Progress, text and actions can change without affecting the order.
        const auto names = model->roleNames();
        if (roles.isEmpty() || roles.contains(names.key("applicationName")) || roles.contains(names.key("desktopEntry"))
            || roles.contains(names.key("originName")) || roles.contains(names.key("notificationId"))) {
            update();
            return;
        }
        for (int i = 0; i < m_rows.size(); ++i) {
            const auto &source = m_rows.at(i).index;
            if (source.model() == model && source.row() >= first.row() && source.row() <= last.row())
                Q_EMIT dataChanged(index(i), index(i), {NoticeData});
        }
    });
}

QHash<int, QByteArray> NotificationStacks::roleNames() const
{
    return {{NoticeData, "noticeData"}};
}

int NotificationStacks::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_rows.size();
}

QVariantMap NotificationStacks::notificationData(const QModelIndex &item)
{
    if (!item.isValid())
        return {};
    // Both kinds of delegate can outlive Plasma's per-row QObject. Hand
    // them values, including the destination held by the transient job.
    QVariantMap data;
    const auto roles = item.model()->roleNames();
    for (auto it = roles.cbegin(); it != roles.cend(); ++it) {
        if (it.value() == "hints")
            continue;
        const auto value = item.data(it.key());
        if (it.value() == "jobDetails") {
            if (auto *job = value.value<QObject *>())
                data.insert(QStringLiteral("destination"), job->property("effectiveDestUrl"));
        } else if (value.isValid()) {
            data.insert(QString::fromLatin1(it.value()), value);
        }
    }
    return data;
}

QVariant NotificationStacks::data(const QModelIndex &idx, int role) const
{
    if (role != NoticeData || !idx.isValid() || idx.row() >= m_rows.size())
        return {};
    const auto &row = m_rows.at(idx.row());
    if (!row.index.isValid())
        return {};
    QVariantMap data = notificationData(row.index);
    data.insert(QStringLiteral("sourceRow"), row.index.row());
    data.insert(QStringLiteral("currentBanner"), row.isBanner);
    data.insert(QStringLiteral("startsHistory"), row.startsHistory);
    data.insert(QStringLiteral("stackCount"), row.count);
    data.insert(QStringLiteral("stackKey"), row.group);
    data.insert(QStringLiteral("stackIndex"), row.stackIndex);
    data.insert(QStringLiteral("stackOpen"), row.expanded);
    data.insert(QStringLiteral("startsStack"), row.startsStack);
    return data;
}

void NotificationStacks::update()
{
    // A single alert can change both models. Wait for their indexes to
    // settle before moving it between the live and saved sections.
    if (!m_pending) {
        m_pending = true;
        QMetaObject::invokeMethod(this, &NotificationStacks::refresh, Qt::QueuedConnection);
    }
}

void NotificationStacks::refresh()
{
    m_pending = false;
    QList<Row> rows;
    m_saved.clear();
    const auto roles = m_history ? m_history->roleNames() : QHash<int, QByteArray>{};
    const int idRole = roles.key("notificationId");
    const int typeRole = roles.key("type");
    const int nameRole = roles.key("applicationName");
    const int desktopRole = roles.key("desktopEntry");
    const int originRole = roles.key("originName");
    const auto key = [=](const QModelIndex &idx) {
        return idx.data(typeRole).toString() + u'/' + idx.data(idRole).toString();
    };
    QSet<QString> active;
    if (m_history && m_banners) {
        for (int i = 0; i < m_banners->rowCount(); ++i) {
            const auto idx = m_banners->index(i, 0);
            rows.append(Row{idx, {}, 1, true});
            active.insert(key(idx));
        }
    }
    // History is already sorted newest first. Group by app and account,
    // preserving the position of the first remaining message in each group.
    QHash<QString, QList<QPersistentModelIndex>> members;
    QStringList order;
    if (m_history) {
        for (int i = 0; i < m_history->rowCount(); ++i) {
            const auto idx = m_history->index(i, 0);
            if (active.contains(key(idx)))
                continue;
            const auto app = idx.data(nameRole).toString();
            const QString group = app.isEmpty() ? key(idx) :
                app + QChar(0x1f) + idx.data(desktopRole).toString() + QChar(0x1f) + idx.data(originRole).toString();
            auto &items = members[group];
            if (items.isEmpty())
                order.append(group);
            items.append(idx);
        }
    }
    for (const QString &group : std::as_const(order)) {
        const auto &items = members.constFind(group).value();
        const int count = items.size();
        const bool expanded = count > 1 && m_expanded.contains(group);
        for (int i = 0; i < count; ++i) {
            const Row row{items.at(i), group, count, false, m_saved.isEmpty(), expanded, expanded && i == 0, i};
            if (i == 0 || (expanded && (group != m_folding || i < m_visibleLimit)))
                rows.append(row);
            m_saved.append(row);
        }
    }
    m_expanded.removeIf([&members](const QString &group) { return members.value(group).size() < 2; });

    // Keep surviving delegates (and their reply fields) while groups open
    // and close or another application posts a banner.
    int first = 0;
    while (first < rows.size() && first < m_rows.size() && rows[first].index == m_rows[first].index)
        ++first;
    int tail = 0;
    while (tail < rows.size() - first && tail < m_rows.size() - first
           && rows[rows.size() - tail - 1].index == m_rows[m_rows.size() - tail - 1].index)
        ++tail;
    const int remove = m_rows.size() - first - tail;
    const int insert = rows.size() - first - tail;
    if (remove > 0) {
        beginRemoveRows({}, first, first + remove - 1);
        m_rows.remove(first, remove);
        endRemoveRows();
    }
    if (insert > 0)
        beginInsertRows({}, first, first + insert - 1);
    m_rows = std::move(rows);
    if (insert > 0)
        endInsertRows();
    if (!m_rows.isEmpty())
        Q_EMIT dataChanged(index(0), index(m_rows.size() - 1));
}

void NotificationStacks::setExpanded(const QString &group, bool expanded, int visibleLimit)
{
    if (group.isEmpty())
        return;
    // While the cards overlap, ListView would otherwise materialize every
    // message in the group. Only expose a screenful until it can virtualize
    // the fully spaced rows again. Always keep all source indexes in m_saved.
    m_folding = expanded && visibleLimit > 0 ? group : QString();
    m_visibleLimit = visibleLimit;
    const auto head = std::find_if(m_rows.cbegin(), m_rows.cend(),
                                   [&](const Row &row) { return row.group == group; });
    if (head == m_rows.cend() || head->count < 2)
        return;
    const int first = int(head - m_rows.cbegin());
    const int total = head->count;
    const int target = !expanded ? 1 : visibleLimit > 0 ? std::min(total, visibleLimit) : total;
    int current = 1;
    while (first + current < m_rows.size() && m_rows.at(first + current).group == group)
        ++current;
    // Avoid re-reading images, actions and text for unrelated rows.
    const bool changed = head->expanded != expanded;
    if (expanded)
        m_expanded.insert(group);
    else
        m_expanded.remove(group);
    if (current > target) {
        beginRemoveRows({}, first + target, first + current - 1);
        m_rows.remove(first + target, current - target);
        endRemoveRows();
    } else if (target > current) {
        const auto start = std::find_if(m_saved.cbegin(), m_saved.cend(),
                                       [&](const Row &row) { return row.group == group; });
        beginInsertRows({}, first + current, first + target - 1);
        for (int i = current; i < target; ++i) {
            Row row = *(start + i);
            row.expanded = true;
            m_rows.insert(first + i, row);
        }
        endInsertRows();
    }
    if (changed) {
        m_rows[first].expanded = m_rows[first].startsStack = expanded;
        Q_EMIT dataChanged(index(first), index(first), {NoticeData});
    }
}

QVariantList NotificationStacks::historyItems(int row) const
{
    // A negative row requests the full saved section, including collapsed
    // messages. A group action can never reach a current banner.
    QVariantList result;
    if (row >= m_rows.size() || (row >= 0 && m_rows[row].isBanner))
        return result;
    for (const auto &item : m_saved) {
        if (item.index.isValid() && (row < 0 || item.group == m_rows[row].group))
            result.append(QVariant::fromValue(item.index));
    }
    return result;
}
