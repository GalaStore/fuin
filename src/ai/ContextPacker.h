// SPDX-License-Identifier: MIT
// "Contexto para IA": turns files/folders into a single Markdown or XML document (tree + file
// contents) ready to paste into an LLM chat. Respects .gitignore (git ls-files), skips binaries,
// lockfiles, huge files and anything that looks like a secret, and estimates the token count.
#pragma once

#include <QStringList>
#include <QVariantMap>

namespace ContextPacker
{
struct Limits {
    qint64 maxFileBytes = 256 * 1024;
    qint64 maxTotalBytes = 2 * 1024 * 1024;
    int maxFiles = 400;
};
struct Result {
    QString text;
    QStringList included;
    QVariantList skipped; // [{path, reason}]
    qint64 bytes = 0;
    int tokens = 0;
    int secretsBlocked = 0;
    int summarized = 0; // data/model files included as schema summaries
    QString root;
    QVariantMap summary() const;
};
// format: "markdown" | "xml"
Result build(const QStringList &paths, const QString &format, const Limits &limits = {});
int estimateTokens(const QString &text);
}
