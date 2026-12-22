#pragma once

#include <QFile>
#include <QString>

inline void ensureK26ThemeResourcesInitialized()
{
    Q_INIT_RESOURCE(ui_theme);
}

namespace UiTheme {

inline QString loadVsCodeDarkStyleSheet()
{
    ensureK26ThemeResourcesInitialized();
    QFile f(QStringLiteral(":/styles/theme.qss"));
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QString::fromUtf8(f.readAll());
    }
    return QString();
}

} // namespace UiTheme
