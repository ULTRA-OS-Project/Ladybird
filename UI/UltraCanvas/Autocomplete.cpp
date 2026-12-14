/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// LibWebView side of the autocomplete bridge (see Autocomplete.h).
//
// FIXME: Address-bar autocomplete suggestions are temporarily disabled after the upstream
// 2026.50 merge. Upstream reworked WebView::Autocomplete to require an AutocompleteHost that
// supplies an AutocompleteService and a RequestServer-backed fetch_remote_suggestions() (see
// UI/Qt/Application.cpp for the reference host). Porting that host is deferred; until then the
// address bar still navigates typed input, it just shows no suggestion dropdown.

#include <UI/UltraCanvas/Autocomplete.h>

namespace Ladybird {

void request_autocomplete(std::string query, bool /*is_private*/,
    std::function<void(std::string query, std::vector<std::pair<std::string, std::string>> results,
        std::string completed_text, int selection_start)>
        on_results)
{
    // No suggestions and no inline completion until the AutocompleteHost port lands.
    if (on_results)
        on_results(std::move(query), {}, std::string {}, -1);
}

void cancel_autocomplete()
{
}

}
