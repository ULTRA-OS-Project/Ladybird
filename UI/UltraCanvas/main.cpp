/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// NOTE (Milestone 3 — MVP render + input):
// Bootstraps the Ladybird::Application (which installs the UltraCanvas ↔
// Core::EventLoop bridge), creates a WebContentView, opens a BrowserWindow hosting
// it, and navigates to the first command-line URL (or about:blank).
//
// This TU is on the LibWebView side of the X11 firewall (see UltraCanvasPlatform.h):
// it creates the view via the X11-free WebViewController factory and opens the
// window via the X11-free open_browser_window() declaration.
#include <AK/String.h>
#include <LibMain/Main.h>
#include <LibWebView/Application.h>

#include <UI/UltraCanvas/Application.h>
#include <UI/UltraCanvas/BrowserWindow.h>
#include <UI/UltraCanvas/GeolocationProvider.h>
#include <UI/UltraCanvas/WebViewController.h>

#if defined(AK_OS_WINDOWS)
namespace Ladybird {
// Redirects stdout/stderr (dbgln/warnln + crash traces) to a log file so the windowed (no-console)
// build still records diagnostics. Defined in WindowsDebugLog.cpp. Consumes a --debug-log <path>
// argument if present; otherwise logs to <exe_dir>\debug.log.
void setup_windows_debug_log(Main::Arguments&);
}
#endif

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
#if defined(AK_OS_WINDOWS)
    // Do this first, before any logging or child-process launches, so everything is captured.
    Ladybird::setup_windows_debug_log(arguments);
#endif

    auto app = TRY(Ladybird::Application::create(arguments));

    // Register a geolocation provider so navigator.geolocation requests get a deliberate
    // response (currently PermissionDenied) instead of relying on the missing platform default.
    Ladybird::install_ultracanvas_geolocation_provider();

    // Default to a search engine so non-URL text typed in the address bar performs a web search.
    // Only set it when the user hasn't already chosen one (persisted in Settings.json and
    // changeable in about:settings).
    if (!WebView::Application::settings().search_engine_settings().engine.has_value()) {
        auto engine_settings = WebView::Application::settings().search_engine_settings();
        engine_settings.engine = WebView::Application::settings().find_search_engine_by_name("Google"sv);
        WebView::Application::settings().set_search_engine_settings(move(engine_settings));
    }

    if (!WebView::Application::browser_options().headless_mode.has_value()) {
        auto const& urls = WebView::Application::browser_options().urls;
        String initial_url = urls.is_empty() ? "about:blank"_string : urls.first().serialize();

        auto view = Ladybird::create_web_content_view();
        Ladybird::open_browser_window(view, initial_url.bytes_as_string_view());
    }

    return app->execute();
}
