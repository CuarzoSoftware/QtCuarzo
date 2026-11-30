#ifndef PORTALFILEDIALOG_H
#define PORTALFILEDIALOG_H

#include <qpa/qplatformdialoghelper.h>
#include <QDBusObjectPath>
#include <QList>
#include <QUrl>
#include <QVariantMap>

QT_BEGIN_NAMESPACE

/**
 * @brief QFileDialog's native dialog: the file chooser portal (org.freedesktop.portal.FileChooser),
 *        Desk's file picker in Cuarzo.
 *
 * Qt only uses the portal with its own xdgdesktopportal platform theme; apps with the cuarzo theme
 * get it through this helper instead. The dialog is kept over the app's window (its xdg-foreign
 * handle, see QDesktopUnixServices::portalWindowIdentifier(), QGenericUnixServices before Qt 6.9).
 *
 * If the portal isn't there, show() fails and QFileDialog shows its own (widget) dialog.
 */
class PortalFileDialog final : public QPlatformFileDialogHelper
{
    Q_OBJECT

public:
    PortalFileDialog();
    ~PortalFileDialog() override;

    /// Whether xdg-desktop-portal is running or can be started.
    static bool Available();

    void exec() override;
    bool show(Qt::WindowFlags flags, Qt::WindowModality modality, QWindow *parent) override;
    void hide() override;

    bool defaultNameFilterDisables() const override { return false; }
    void setDirectory(const QUrl &directory) override { m_directory = directory; }
    QUrl directory() const override { return m_directory; }
    void selectFile(const QUrl &file) override { m_selectedFiles = { file }; }
    QList<QUrl> selectedFiles() const override { return m_selectedFiles; }
    void setFilter() override {}
    void selectNameFilter(const QString &filter) override { m_nameFilter = filter; }
    QString selectedNameFilter() const override { return m_nameFilter; }
    void selectMimeTypeFilter(const QString &filter) override { m_mimeTypeFilter = filter; }
    QString selectedMimeTypeFilter() const override { return m_mimeTypeFilter; }

private Q_SLOTS:
    void gotResponse(uint response, const QVariantMap &results);

private:
    void closeRequest();

    QUrl m_directory;
    QList<QUrl> m_selectedFiles;
    QString m_nameFilter, m_mimeTypeFilter;
    QString m_requestPath; // The portal request in progress (empty: none)

    // The filters sent (portal name), and the Qt filter each one is (a name filter or a MIME type)
    struct SentFilter { QString name, qtFilter; bool mime; };
    QList<SentFilter> m_filters;
};

QT_END_NAMESPACE

#endif // PORTALFILEDIALOG_H
