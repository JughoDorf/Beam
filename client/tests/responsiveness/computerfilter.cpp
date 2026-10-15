#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../../app/gui/beamcomputerfilter.h"
#include <QCoreApplication>
#include <QStandardItemModel>
#include <QSignalSpy>
#include <QAbstractItemModelTester>
#include <cassert>
#include <cstdio>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QStandardItemModel source;
    source.setItemRoleNames({{Qt::UserRole, "name"}, {Qt::UserRole+1, "address"}, {Qt::UserRole+2, "beamUser"}});
    for (const auto& name : {"Offline", "Studio", "Gaming", "Backup"}) {
        auto item = new QStandardItem;
        item->setData(name, Qt::UserRole);
        item->setData(QString("192.168.100.%1").arg(source.rowCount()+10), Qt::UserRole+1);
        item->setData("admin", Qt::UserRole+2);
        source.appendRow(item);
    }
    BeamComputerFilter filter;
    filter.setSourceModel(&source);
    filter.setSourceModel(&source); // Rebinding the same source must retain all model connections.
    QAbstractItemModelTester tester(&filter, QAbstractItemModelTester::FailureReportingMode::Fatal);
    const int rowRole = filter.roleNames().key("sourceRow");
    assert(filter.rowCount() == 4);
    filter.setQuery("studio ADMIN");
    assert(filter.rowCount() == 1 && filter.data(filter.index(0,0), rowRole).toInt() == 1);
    source.item(1)->setData("Renamed", Qt::UserRole); assert(filter.rowCount() == 0);
    source.item(1)->setData("Studio", Qt::UserRole); assert(filter.rowCount() == 1);
    QSignalSpy mapping(&filter, &QAbstractItemModel::dataChanged);
    source.removeRow(0); // hidden row removed: action must still target Studio, not Gaming.
    assert(filter.rowCount() == 1 && filter.data(filter.index(0,0), rowRole).toInt() == 0 && !mapping.empty());
    filter.setQuery("192.168.100.12");
    assert(filter.rowCount() == 1 && filter.data(filter.index(0,0), rowRole).toInt() == 1);
    filter.setQuery("482 913 557"); assert(filter.rowCount() == 0);
    filter.setAddressMatch("192.168.100.12"); assert(filter.rowCount() == 1);
    filter.setAddressMatch(""); assert(filter.rowCount() == 0);
    source.item(1)->setData("New name", Qt::UserRole);
    filter.setQuery("gaming"); assert(filter.rowCount() == 0);
    filter.setQuery("  new   admin  "); assert(filter.rowCount() == 1);
    filter.setQuery(""); assert(filter.rowCount() == 3);
    source.removeRow(1); assert(filter.rowCount() == 2);
    filter.setQuery("admin"); assert(filter.rowCount() == 2);
    source.clear(); assert(filter.rowCount() == 0);
    filter.setSourceModel(nullptr); assert(filter.rowCount() == 0);
    std::puts("PASS: search, case/words/IP/user matching, live updates, filtered action mapping, deletion, reset and model invariants");
}
