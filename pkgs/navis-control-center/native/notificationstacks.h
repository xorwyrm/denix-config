#pragma once

#include <QAbstractListModel>
#include <QPointer>
#include <QSet>

// A presentation of Plasma's live popup and history models. Rows keep
// persistent source indexes, so actions still go to the original notification.
class NotificationStacks : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(QAbstractItemModel *history READ history WRITE setHistory NOTIFY historyChanged)
    Q_PROPERTY(QAbstractItemModel *banners READ banners WRITE setBanners NOTIFY bannersChanged)

public:
    using QAbstractListModel::QAbstractListModel;

    QAbstractItemModel *history() const { return m_history; }
    QAbstractItemModel *banners() const { return m_banners; }
    void setHistory(QAbstractItemModel *model);
    void setBanners(QAbstractItemModel *model);
    QHash<int, QByteArray> roleNames() const override;
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    static QVariantMap notificationData(const QModelIndex &item);

    Q_INVOKABLE void setExpanded(const QString &group, bool expanded, int visibleLimit);
    Q_INVOKABLE QVariantList historyItems(int row) const;

Q_SIGNALS:
    void historyChanged();
    void bannersChanged();

private:
    enum Role { NoticeData = Qt::UserRole + 1 };
    struct Row {
        QPersistentModelIndex index;
        QString group;
        int count = 1;
        bool isBanner = false;
        bool startsHistory = false;
        bool expanded = false;
        bool startsStack = false;
        int stackIndex = 0;
    };
    void observe(QAbstractItemModel *model);
    void update();
    void refresh();

    QPointer<QAbstractItemModel> m_history;
    QPointer<QAbstractItemModel> m_banners;
    QSet<QString> m_expanded;
    QString m_folding;
    int m_visibleLimit = 0;
    QList<Row> m_rows;
    QList<Row> m_saved;
    bool m_pending = false;
};
