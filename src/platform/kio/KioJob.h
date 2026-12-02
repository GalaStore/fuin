// SPDX-License-Identifier: MIT
#pragma once

#include "../FileJobRunner.h"

#include <functional>

class KJob;

namespace platform {
// doneOnSuccess tells what a successful job did, for UndoStack.
Job *wrap(KJob *job, std::function<UrlPairs()> doneOnSuccess = {});
// Default KIO UI delegate: conflict ("already exists") dialogs, auth prompts, error handling.
void withUi(KJob *job);
}
