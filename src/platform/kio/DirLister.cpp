// SPDX-License-Identifier: MIT
#include "../DirLister.h"

#include <KCoreDirLister>
#include <KIO/Global>
#include <KIO/Job>

namespace platform {

DirLister::DirLister(QObject *parent)
    : QObject(parent)
{
    auto *l = new KCoreDirLister(this);
    m_impl = l;
    l->setAutoErrorHandlingEnabled(false);
    l->setDelayedMimeTypes(true);
    l->setShowHiddenFiles(true);
    connect(l, &KCoreDirLister::started, this, &DirLister::started);
    connect(l, &KCoreDirLister::completed, this, &DirLister::completed);
    connect(l, &KCoreDirLister::canceled, this, &DirLister::canceled);
    connect(l, &KCoreDirLister::clear, this, &DirLister::cleared);
    connect(l, &KCoreDirLister::newItems, this, &DirLister::itemsAdded);
    connect(l, &KCoreDirLister::itemsDeleted, this, &DirLister::itemsDeleted);
    connect(l, &KCoreDirLister::refreshItems, this, &DirLister::itemsChanged);
    connect(l, &KCoreDirLister::redirection, this, [this](const QUrl &, const QUrl &newUrl) {
        Q_EMIT redirected(newUrl);
    });
    connect(l, &KCoreDirLister::jobError, this, [this](KIO::Job *job) {
        Q_EMIT failed(job->errorString());
    });
}

void DirLister::open(const QUrl &url)
{
    static_cast<KCoreDirLister *>(m_impl)->openUrl(url);
}

void DirLister::update(const QUrl &url)
{
    static_cast<KCoreDirLister *>(m_impl)->updateDirectory(url);
}

QUrl DirLister::upUrl(const QUrl &url)
{
    return KIO::upUrl(url);
}

}
