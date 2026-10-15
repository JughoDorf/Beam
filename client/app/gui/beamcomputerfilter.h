#pragma once

#include <QSortFilterProxyModel>
#include <QStringList>

/** Filters the visible list without changing saved hosts or their action indices. */
class BeamComputerFilter : public QSortFilterProxyModel
{
    Q_OBJECT
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    Q_PROPERTY(QString addressMatch READ addressMatch WRITE setAddressMatch NOTIFY queryChanged)

public:
    explicit BeamComputerFilter(QObject* parent = nullptr) : QSortFilterProxyModel(parent)
    {
        connect(this, &QAbstractItemModel::layoutChanged, this, &BeamComputerFilter::mappingChanged);
    }

    QString query() const { return m_Query; }
    void setQuery(const QString& query)
    {
        if (m_Query == query) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
#endif
        m_Query = query;
        m_Words = query.simplified().split(' ', Qt::SkipEmptyParts);
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        endFilterChange(Direction::Rows);
#else
        invalidateFilter();
#endif
        emit queryChanged();
    }

    QString addressMatch() const { return m_AddressMatch; }
    void setAddressMatch(const QString& address) {
        if (m_AddressMatch == address) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
#endif
        m_AddressMatch = address;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        endFilterChange(Direction::Rows);
#else
        invalidateFilter();
#endif
        emit queryChanged();
    }

    void setSourceModel(QAbstractItemModel* source) override
    {
        if (sourceModel() == source) return;
        if (sourceModel()) disconnect(sourceModel(), nullptr, this, nullptr);
        QSortFilterProxyModel::setSourceModel(source);
        if (source) {
            connect(source, &QAbstractItemModel::dataChanged, this,
                    [this, source](const QModelIndex&, const QModelIndex&, const QList<int>& roles) {
                bool affectsSearch = roles.isEmpty();
                const auto names = source->roleNames();
                for (int role : roles)
                    affectsSearch |= names.value(role) == "name" || names.value(role) == "address" || names.value(role) == "beamUser";
                if (!affectsSearch || m_Words.isEmpty()) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
                beginFilterChange();
                endFilterChange(Direction::Rows);
#else
                invalidateFilter();
#endif
            });
            // Even a hidden source row can change the source index of a visible row.
            connect(source, &QAbstractItemModel::rowsInserted, this, &BeamComputerFilter::mappingChanged);
            connect(source, &QAbstractItemModel::rowsRemoved, this, &BeamComputerFilter::mappingChanged);
            connect(source, &QAbstractItemModel::modelReset, this, &BeamComputerFilter::mappingChanged);
        }
    }

    QHash<int, QByteArray> roleNames() const override
    {
        auto names = QSortFilterProxyModel::roleNames();
        names[SourceRowRole] = "sourceRow";
        return names;
    }

    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override
    {
        return role == SourceRowRole ? QVariant(mapToSource(index).row()) : QSortFilterProxyModel::data(index, role);
    }

signals:
    void queryChanged();

protected:
    bool filterAcceptsRow(int row, const QModelIndex& parent) const override
    {
        if (m_Words.isEmpty()) return true;
        QStringList fields;
        const auto roles = sourceModel()->roleNames();
        const auto index = sourceModel()->index(row, 0, parent);
        for (auto it = roles.cbegin(); it != roles.cend(); ++it)
            if (it.value() == "name" || it.value() == "address" || it.value() == "beamUser")
            {
                const auto value = sourceModel()->data(index, it.key()).toString();
                if (it.value() == "address" && !m_AddressMatch.isEmpty() && value == m_AddressMatch) return true;
                fields.append(value);
            }
        const auto searchable = fields.join(' ');
        for (const auto& word : m_Words)
            if (!searchable.contains(word, Qt::CaseInsensitive)) return false;
        return true;
    }

private:
    void mappingChanged()
    {
        if (rowCount() > 0) emit dataChanged(index(0, 0), index(rowCount()-1, 0), {SourceRowRole});
    }
    static constexpr int SourceRowRole = Qt::UserRole + 1000;
    QString m_Query, m_AddressMatch;
    QStringList m_Words;
};
