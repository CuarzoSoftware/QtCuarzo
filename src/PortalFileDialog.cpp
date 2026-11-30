#include "PortalFileDialog.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QWindow>
#include <optional>
#include <QtGui/private/qguiapplication_p.h>
#if __has_include(<QtGui/private/qdesktopunixservices_p.h>)
#include <QtGui/private/qdesktopunixservices_p.h>
#else
// Qt < 6.9 (e.g. Debian 13, Fedora 42 as released): same class, older name
#include <QtGui/private/qgenericunixservices_p.h>
using QDesktopUnixServices = QGenericUnixServices;
#endif
#include <qpa/qplatformintegration.h>

static const QString PortalService { QStringLiteral("org.freedesktop.portal.Desktop") };
static const QString PortalPath { QStringLiteral("/org/freedesktop/portal/desktop") };
static const QString FileChooserInterface { QStringLiteral("org.freedesktop.portal.FileChooser") };
static const QString RequestInterface { QStringLiteral("org.freedesktop.portal.Request") };

/* -------------------------------- Filters: a(sa(us)) -------------------------------- */

namespace {

struct FilterPattern
{
    uint type { 0 }; // 0: glob, 1: MIME type
    QString pattern;
};

struct Filter
{
    QString name;
    QList<FilterPattern> patterns;
};

}

Q_DECLARE_METATYPE(FilterPattern)
Q_DECLARE_METATYPE(Filter)

static QDBusArgument &operator<<(QDBusArgument &arg, const FilterPattern &p)
{
    arg.beginStructure();
    arg << p.type << p.pattern;
    arg.endStructure();
    return arg;
}

static const QDBusArgument &operator>>(const QDBusArgument &arg, FilterPattern &p)
{
    arg.beginStructure();
    arg >> p.type >> p.pattern;
    arg.endStructure();
    return arg;
}

static QDBusArgument &operator<<(QDBusArgument &arg, const Filter &f)
{
    arg.beginStructure();
    arg << f.name << f.patterns;
    arg.endStructure();
    return arg;
}

static const QDBusArgument &operator>>(const QDBusArgument &arg, Filter &f)
{
    arg.beginStructure();
    arg >> f.name >> f.patterns;
    arg.endStructure();
    return arg;
}

static void RegisterTypes()
{
    static bool registered { false };

    if (registered)
        return;

    registered = true;
    qDBusRegisterMetaType<FilterPattern>();
    qDBusRegisterMetaType<QList<FilterPattern>>();
    qDBusRegisterMetaType<Filter>();
    qDBusRegisterMetaType<QList<Filter>>();
}

// "Images (*.png *.jpg)" → "Images", { *.png, *.jpg }
static Filter FilterFromNameFilter(const QString &nameFilter)
{
    static const QRegularExpression withPatterns { QStringLiteral("^(.*)\\(([^()]*)\\)\\s*$") };
    Filter filter;
    QString patterns { nameFilter };
    const auto match { withPatterns.match(nameFilter) };

    if (match.hasMatch())
    {
        filter.name = match.captured(1).trimmed();
        patterns = match.captured(2);
    }

    if (filter.name.isEmpty())
        filter.name = nameFilter.trimmed();

    for (const QString &glob : patterns.split(QLatin1Char(' '), Qt::SkipEmptyParts))
        filter.patterns.append({ 0, glob });

    return filter;
}

/* ------------------------------------------ Dialog ------------------------------------------ */

PortalFileDialog::PortalFileDialog()
{
    RegisterTypes();
}

PortalFileDialog::~PortalFileDialog()
{
    closeRequest();
}

bool PortalFileDialog::Available()
{
    auto *bus { QDBusConnection::sessionBus().interface() };

    if (!bus)
        return false;

    return bus->isServiceRegistered(PortalService) || bus->activatableServiceNames().value().contains(PortalService);
}

void PortalFileDialog::exec()
{
    // Modal: until the portal answers (show() was called by QFileDialog first)
    if (m_requestPath.isEmpty() && !show(Qt::Dialog, Qt::ApplicationModal, nullptr))
    {
        Q_EMIT reject();
        return;
    }

    QEventLoop loop;
    connect(this, &PortalFileDialog::accept, &loop, &QEventLoop::quit);
    connect(this, &PortalFileDialog::reject, &loop, &QEventLoop::quit);
    loop.exec();
}

bool PortalFileDialog::show(Qt::WindowFlags, Qt::WindowModality modality, QWindow *parent)
{
    if (!m_requestPath.isEmpty())
        return true;

    if (!Available())
        return false;

    const auto opts { options() };

    if (!opts)
        return false;

    auto bus { QDBusConnection::sessionBus() };
    const bool saving { opts->acceptMode() == QFileDialogOptions::AcceptSave };
    const auto mode { opts->fileMode() };
    QVariantMap portalOptions;

    // The request's path is known before calling: its Response can't be missed
    const QString token { QStringLiteral("qtcuarzo%1").arg(QRandomGenerator::global()->generate()) };
    QString sender { bus.baseService().mid(1) };
    sender.replace(QLatin1Char('.'), QLatin1Char('_'));
    m_requestPath = PortalPath + QStringLiteral("/request/") + sender + QLatin1Char('/') + token;
    portalOptions.insert(QStringLiteral("handle_token"), token);

    bus.connect(PortalService, m_requestPath, RequestInterface, QStringLiteral("Response"),
                this, SLOT(gotResponse(uint,QVariantMap)));

    portalOptions.insert(QStringLiteral("modal"), modality != Qt::NonModal);

    if (opts->isLabelExplicitlySet(QFileDialogOptions::Accept))
        portalOptions.insert(QStringLiteral("accept_label"), opts->labelText(QFileDialogOptions::Accept));

    if (!saving)
    {
        portalOptions.insert(QStringLiteral("multiple"), mode == QFileDialogOptions::ExistingFiles);
        portalOptions.insert(QStringLiteral("directory"), mode == QFileDialogOptions::Directory || mode == QFileDialogOptions::DirectoryOnly);
    }

    // Where it starts: the folder set, or the file selected's
    QUrl folder { m_directory.isValid() ? m_directory : opts->initialDirectory() };
    QList<QUrl> files { !m_selectedFiles.isEmpty() ? m_selectedFiles : opts->initiallySelectedFiles() };

    if (!files.isEmpty() && files.first().isLocalFile())
    {
        const QFileInfo file { files.first().toLocalFile() };

        if (saving && !file.fileName().isEmpty())
            portalOptions.insert(QStringLiteral("current_name"), file.fileName());

        if (file.isAbsolute())
            folder = QUrl::fromLocalFile(file.absolutePath());
    }

    if (folder.isLocalFile() && !folder.toLocalFile().isEmpty())
        portalOptions.insert(QStringLiteral("current_folder"), QFile::encodeName(folder.toLocalFile()).append('\0'));

    // Filters: Qt's MIME type filters, else its name filters ("Images (*.png *.jpg)")
    QList<Filter> filters;
    std::optional<Filter> current;
    m_filters.clear();

    if (!opts->mimeTypeFilters().isEmpty())
    {
        QMimeDatabase db;

        for (const QString &type : opts->mimeTypeFilters())
        {
            const QMimeType mime { db.mimeTypeForName(type) };
            Filter filter;
            filter.name = mime.isValid() && !mime.comment().isEmpty() ? mime.comment() : type;

            // application/octet-stream: any file
            if (type == QLatin1String("application/octet-stream"))
                filter.patterns.append({ 0, QStringLiteral("*") });
            else
                filter.patterns.append({ 1, type });

            filters.append(filter);
            m_filters.append({ filter.name, type, true });

            if (type == m_mimeTypeFilter || type == opts->initiallySelectedMimeTypeFilter())
                current = filter;
        }
    }
    else
    {
        for (const QString &nameFilter : opts->nameFilters())
        {
            const Filter filter { FilterFromNameFilter(nameFilter) };

            if (filter.patterns.isEmpty())
                continue;

            filters.append(filter);
            m_filters.append({ filter.name, nameFilter, false });

            if (nameFilter == m_nameFilter || (m_nameFilter.isEmpty() && nameFilter == opts->initiallySelectedNameFilter()))
                current = filter;
        }
    }

    if (!filters.isEmpty())
    {
        portalOptions.insert(QStringLiteral("filters"), QVariant::fromValue(filters));

        if (current)
            portalOptions.insert(QStringLiteral("current_filter"), QVariant::fromValue(*current));
    }

    // Over the app's window ("wayland:<xdg-foreign handle>")
    QString parentId;

    if (parent)
        if (auto *services { dynamic_cast<QDesktopUnixServices*>(QGuiApplicationPrivate::platformIntegration()->services()) })
            parentId = services->portalWindowIdentifier(parent);

    QString title { opts->windowTitle() };

    if (title.isEmpty())
        title = saving ? QStringLiteral("Save") : QStringLiteral("Open");

    QDBusMessage call { QDBusMessage::createMethodCall(PortalService, PortalPath, FileChooserInterface,
                                                       saving ? QStringLiteral("SaveFile") : QStringLiteral("OpenFile")) };
    call << parentId << title << portalOptions;

    // The answer is the Response signal; a failed call rejects
    auto *watcher { new QDBusPendingCallWatcher(bus.asyncCall(call), this) };
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        QDBusPendingReply<QDBusObjectPath> reply { *w };
        w->deleteLater();

        if (!reply.isError())
            return;

        qWarning("qtcuarzo: the file chooser portal failed: %s", qPrintable(reply.error().message()));
        closeRequest();
        Q_EMIT reject();
    });

    return true;
}

void PortalFileDialog::hide()
{
    closeRequest();
}

void PortalFileDialog::closeRequest()
{
    if (m_requestPath.isEmpty())
        return;

    auto bus { QDBusConnection::sessionBus() };
    bus.disconnect(PortalService, m_requestPath, RequestInterface, QStringLiteral("Response"),
                   this, SLOT(gotResponse(uint,QVariantMap)));
    bus.asyncCall(QDBusMessage::createMethodCall(PortalService, m_requestPath, RequestInterface, QStringLiteral("Close")));
    m_requestPath.clear();
}

void PortalFileDialog::gotResponse(uint response, const QVariantMap &results)
{
    // Done: no Close needed
    QDBusConnection::sessionBus().disconnect(PortalService, m_requestPath, RequestInterface, QStringLiteral("Response"),
                                             this, SLOT(gotResponse(uint,QVariantMap)));
    m_requestPath.clear();

    if (response != 0)
    {
        Q_EMIT reject();
        return;
    }

    m_selectedFiles.clear();

    for (const QString &uri : results.value(QStringLiteral("uris")).toStringList())
        m_selectedFiles.append(QUrl(uri));

    if (!m_selectedFiles.isEmpty() && m_selectedFiles.first().isLocalFile())
        m_directory = QUrl::fromLocalFile(QFileInfo(m_selectedFiles.first().toLocalFile()).absolutePath());

    // The filter chosen, back to Qt's
    if (results.contains(QStringLiteral("current_filter")))
    {
        Filter chosen;
        results.value(QStringLiteral("current_filter")).value<QDBusArgument>() >> chosen;

        for (const auto &sent : std::as_const(m_filters))
        {
            if (sent.name != chosen.name)
                continue;

            if (sent.mime)
                m_mimeTypeFilter = sent.qtFilter;
            else
                m_nameFilter = sent.qtFilter;

            Q_EMIT filterSelected(sent.qtFilter);
            break;
        }
    }

    Q_EMIT accept();
}
