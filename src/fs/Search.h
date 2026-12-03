// SPDX-License-Identifier: MIT
// Recursive search by name or content, in process: folders are listed through the native lister on a pool of
// threads that steal work from each other. Skips what fd and ripgrep skip by default: hidden entries unless asked,
// .git, and whatever .gitignore (inside a git repository), .git/info/exclude, the global git excludes file, .ignore and
// .fdignore (names) or .rgignore (content) ignore, from the searched folder and the folders above it. Symbolic links
// are reported but never followed or read.
#pragma once

#include "../platform/FileEntry.h"

#include <QFuture>

namespace Search {

enum class Match { Substring, Glob, Fuzzy }; // names, case-insensitive

struct Query {
    QString root; // local folder
    QString text;
    bool content = false; // search inside files instead of names
    Match match = Match::Substring;
    bool regex = false;       // content: text is a Perl-compatible regular expression instead of a literal, case-sensitive either way
    bool hidden = false;      // also hidden entries
    bool skipSecrets = false; // never report or read what SecretGuard::isSecretName flags (folders aside)
    int limit = 1000;
    int maxPerFile = 3; // content: matching lines per file
};

struct Hit {
    platform::FileEntry file;
    int line = 0; // content: 1-based
    QString text; // content: the matching line without its newline
};

// Results arrive in batches, in no particular order. Canceling the future stops the search.
QFuture<Hit> start(const Query &query);

}
