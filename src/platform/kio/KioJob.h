// SPDX-License-Identifier: MIT
#pragma once

#include "../FileJobRunner.h"

class KJob;

namespace platform {
Job *wrap(KJob *job);
// Default KIO UI delegate: conflict ("already exists") dialogs, auth prompts, error handling.
void withUi(KJob *job);
}
