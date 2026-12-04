// SPDX-FileCopyrightText: 2023 Arjen Hiemstra <ahiemstra@heimr.nl>
//
// SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL

#pragma once

#include <memory>
#include <optional>

#include <QObject>
#include <QPoint>
#include <QVariantMap>

#include "krdp_export.h"

namespace KRdp
{

struct PortalSessionStream {
    uint nodeId;
    QVariantMap map;
};

}

Q_DECLARE_METATYPE(KRdp::PortalSessionStream)
