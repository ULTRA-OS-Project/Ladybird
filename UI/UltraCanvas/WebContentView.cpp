/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// LibWebView side of the X11 firewall: this TU includes LibWebView (namespace GC)
// and the X11-FREE UltraCanvas element/render/event headers, but NEVER the
// UltraCanvas window/application headers (which pull <X11/Xlib.h>).

#include <AK/Base64.h>
#include <AK/Utf8View.h>
#include <cstring>
#include <LibCore/AnonymousBuffer.h>
#include <LibCore/Resource.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/Cursor.h>
#include <LibGfx/Rect.h>
#include <LibGfx/ImageFormats/PNGWriter.h>
#include <LibGfx/ScalingMode.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibGfx/SystemTheme.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include <LibWebCommon/HTML/ColorPickerUpdateState.h>
#include <LibWebCommon/HTML/SelectedFile.h>
#include <LibWeb/Page/ScreenWakeLockHandle.h>
#include <LibWebView/Application.h>
#include <LibWebView/ContextMenuRequest.h>
#include <LibWebView/SearchEngine.h>
#include <LibWebView/Settings.h>
#include <LibWebView/URL.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>

#include <UI/UltraCanvas/UltraCanvasPlatform.h>
#include <UI/UltraCanvas/Application.h>
#include <UI/UltraCanvas/Bookmarks.h>
#include <UI/UltraCanvas/WebViewController.h>

#include <cairo/cairo.h>

#include <UltraCanvasEvent.h>
#include <UltraCanvasImage.h>
#include <UltraCanvasRenderContext.h>
#include <UltraCanvasUIElement.h>

namespace Ladybird {

namespace {

Web::UIEvents::KeyModifier modifiers_from(UltraCanvas::UCEvent const& event)
{
    int mods = Web::UIEvents::Mod_None;
    if (event.ctrl)
        mods |= Web::UIEvents::Mod_Ctrl;
    if (event.shift)
        mods |= Web::UIEvents::Mod_Shift;
    if (event.alt)
        mods |= Web::UIEvents::Mod_Alt;
    if (event.meta)
        mods |= Web::UIEvents::Mod_Super;
    return static_cast<Web::UIEvents::KeyModifier>(mods);
}

Web::UIEvents::MouseButton button_from(UltraCanvas::UCMouseButton button)
{
    using UltraCanvas::UCMouseButton;
    switch (button) {
    case UCMouseButton::Left:
        return Web::UIEvents::MouseButton::Primary;
    case UCMouseButton::Right:
        return Web::UIEvents::MouseButton::Secondary;
    case UCMouseButton::Middle:
        return Web::UIEvents::MouseButton::Middle;
    case UCMouseButton::Back:
        return Web::UIEvents::MouseButton::Backward;
    case UCMouseButton::Forward:
        return Web::UIEvents::MouseButton::Forward;
    default:
        return Web::UIEvents::MouseButton::None;
    }
}

Web::UIEvents::KeyCode keycode_from(UltraCanvas::UCKeys key)
{
    using UltraCanvas::UCKeys;
    using namespace Web::UIEvents;
    switch (key) {
    case UCKeys::Return: // also UCKeys::Enter (same value)
        return Key_Return;
    case UCKeys::Tab:
        return Key_Tab;
    case UCKeys::Escape:
        return Key_Escape;
    case UCKeys::Space:
        return Key_Space;
    case UCKeys::Backspace:
        return Key_Backspace;
    case UCKeys::Delete:
        return Key_Delete;
    case UCKeys::Left:
        return Key_Left;
    case UCKeys::Right:
        return Key_Right;
    case UCKeys::Up:
        return Key_Up;
    case UCKeys::Down:
        return Key_Down;
    case UCKeys::Home:
        return Key_Home;
    case UCKeys::End:
        return Key_End;
    case UCKeys::PageUp:
        return Key_PageUp;
    case UCKeys::PageDown:
        return Key_PageDown;
    case UCKeys::Insert:
        return Key_Insert;
    default:
        break;
    }
    // Letters (0x41-0x5A) and digits (0x30-0x39) share values with Web::KeyCode.
    auto value = static_cast<int>(key);
    if ((value >= 0x30 && value <= 0x39) || (value >= 0x41 && value <= 0x5A))
        return static_cast<KeyCode>(value);
    return Key_Invalid;
}

u32 code_point_from(UltraCanvas::UCEvent const& event)
{
    if (!event.text.empty()) {
        Utf8View view { StringView { event.text.data(), event.text.length() } };
        if (!view.is_empty())
            return *view.begin();
    }
    if (event.character != 0)
        return static_cast<u32>(static_cast<unsigned char>(event.character));
    return 0;
}

UltraCanvas::UCMouseCursor cursor_from(Gfx::Cursor const& cursor)
{
    using UltraCanvas::UCMouseCursor;
    // Custom bitmap cursors (CSS url()) fall back to the arrow for now; UltraCanvas
    // supports file-backed cursors but WebContent hands us a shared bitmap, not a path.
    if (cursor.has<Gfx::ImageCursor>())
        return UCMouseCursor::Default;
    switch (cursor.get<Gfx::StandardCursor>()) {
    case Gfx::StandardCursor::Hidden:             return UCMouseCursor::NoCursor;
    case Gfx::StandardCursor::Crosshair:          return UCMouseCursor::Cross;
    case Gfx::StandardCursor::IBeam:              return UCMouseCursor::Text;
    case Gfx::StandardCursor::ResizeHorizontal:   return UCMouseCursor::SizeWE;
    case Gfx::StandardCursor::ResizeVertical:     return UCMouseCursor::SizeNS;
    case Gfx::StandardCursor::ResizeDiagonalTLBR: return UCMouseCursor::SizeNWSE;
    case Gfx::StandardCursor::ResizeDiagonalBLTR: return UCMouseCursor::SizeNESW;
    case Gfx::StandardCursor::ResizeColumn:       return UCMouseCursor::SizeWE;
    case Gfx::StandardCursor::ResizeRow:          return UCMouseCursor::SizeNS;
    case Gfx::StandardCursor::Hand:               return UCMouseCursor::Hand;
    case Gfx::StandardCursor::OpenHand:           return UCMouseCursor::Hand;
    case Gfx::StandardCursor::Help:               return UCMouseCursor::Help;
    case Gfx::StandardCursor::Drag:               return UCMouseCursor::SizeAll;
    case Gfx::StandardCursor::DragCopy:           return UCMouseCursor::SizeAll;
    case Gfx::StandardCursor::Move:               return UCMouseCursor::SizeAll;
    case Gfx::StandardCursor::Wait:               return UCMouseCursor::Wait;
    case Gfx::StandardCursor::Disallowed:         return UCMouseCursor::NotAllowed;
    // Upstream split StandardCursor::Zoom into ZoomIn/ZoomOut; both map to the magnifier.
    case Gfx::StandardCursor::ZoomIn:             return UCMouseCursor::LookingGlass;
    case Gfx::StandardCursor::ZoomOut:            return UCMouseCursor::LookingGlass;
    case Gfx::StandardCursor::Eyedropper:         return UCMouseCursor::Cross;
    case Gfx::StandardCursor::None:
    case Gfx::StandardCursor::Arrow:
    default:                                      return UCMouseCursor::Default;
    }
}

// Encode a favicon bitmap to a base64-encoded PNG (the firewall's tab-icon format). Empty string
// when there is no favicon or encoding fails — the chrome treats empty as "clear the icon".
String favicon_to_base64_png(Optional<Gfx::Bitmap const&> bitmap)
{
    if (!bitmap.has_value())
        return String {};
    auto png = Gfx::PNGWriter::encode(*bitmap);
    if (png.is_error())
        return String {};
    auto encoded = encode_base64(png.value().bytes());
    if (encoded.is_error())
        return String {};
    return encoded.release_value();
}

std::string to_utf8_std(Utf16String const& string)
{
    auto utf8 = string.to_utf8();
    auto view = utf8.bytes_as_string_view();
    return std::string { view.characters_without_null_termination(), view.length() };
}

// Append a non-checkable action item. A label with no on_activate is still clickable but
// does nothing; pass enabled=false for inert header/placeholder rows.
void add_menu_item(std::vector<ContextMenuItem>& items, std::string label, std::function<void()> on_activate, bool enabled = true)
{
    ContextMenuItem item;
    item.label = move(label);
    item.enabled = enabled;
    item.on_activate = move(on_activate);
    items.push_back(move(item));
}

// Append a separator, but only if the list is non-empty and does not already end in one
// (so leading/double separators from omitted sections never show).
void add_separator(std::vector<ContextMenuItem>& items)
{
    if (items.empty() || items.back().is_separator)
        return;
    ContextMenuItem item;
    item.is_separator = true;
    items.push_back(move(item));
}

}

// A web-content view: an UltraCanvas element that blits the page's backing store
// and forwards input, and a WebView::ViewImplementation that owns the WebContent
// connection. Also implements the X11-free WebViewController the chrome drives.
class WebContentView final
    : public UltraCanvas::UltraCanvasUIElement
    , public WebView::ViewImplementation
    , public WebViewController {
public:
    explicit WebContentView(bool is_private)
        // Constructing the ViewImplementation base as private makes initialize_client() below
        // launch a private WebContent client (private cookie jar, ephemeral storage, no history).
        : UltraCanvas::UltraCanvasUIElement("web-content-view")
        , WebView::ViewImplementation(is_private ? WebView::IsPrivate::Yes : WebView::IsPrivate::No)
    {
        // Explicit pixel size, kept in sync with the window by set_viewport_size().
        // (Vw/Vh percentages fed back through the layout and made the size oscillate.)
        SetElementSize(UltraCanvas::CSSLayout::Dimension::Px(1024), UltraCanvas::CSSLayout::Dimension::Px(768));

        // Repaint when WebContent presents a new frame. Fires from our IPC fd-watch;
        // RequestRedraw() marks this element dirty, and the next UpdateAndRender() (run
        // each event-loop iteration) blits the new front bitmap and composites to X11.
        on_ready_to_paint = [this]() { RequestRedraw(); };

        // Bridge ViewImplementation notifications to the chrome (X11-free strings).
        ViewImplementation::on_url_change = [this](URL::URL const& url) {
            if (WebViewController::on_url_change)
                WebViewController::on_url_change(url.serialize());
        };
        ViewImplementation::on_title_change = [this](Utf16String const& title) {
            if (WebViewController::on_title_change)
                WebViewController::on_title_change(title.to_utf8());
        };
        // Upstream removed the view's favicon_base64_png() accessor and changed the hook signature
        // to hand us the bitmap (and its icon URL) directly. Encode it to a base64 PNG ourselves
        // and forward it (or empty to clear) to the chrome for the tab icon.
        ViewImplementation::on_favicon_change = [this](Optional<Gfx::Bitmap const&> bitmap, Optional<URL::URL const&>) {
            if (WebViewController::on_favicon_change)
                WebViewController::on_favicon_change(favicon_to_base64_png(bitmap));
        };
        ViewImplementation::on_loading_state_change = [this](bool loading) {
            if (WebViewController::on_loading_state_change)
                WebViewController::on_loading_state_change(loading);
        };
        // https→http fallback: when a scheme-less address was navigated as https:// (see load()),
        // the first finished network request is the main document. If it failed at the network
        // level (DNS/refused/TLS — not a normal 4xx/5xx, which carry no network_error), retry the
        // http:// version once. Acting on the first request only (release_value) avoids loops and
        // false-positives from later subresource failures. Only DevTools otherwise uses this hook.
        on_network_request_finished = [this](u64, u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> const& network_error) {
            if (!m_scheme_probe_fallback.has_value())
                return;
            auto fallback = m_scheme_probe_fallback.release_value();
            if (network_error.has_value())
                load(fallback.bytes_as_string_view());
        };

        on_find_in_page = [this](size_t current_match_index, Optional<size_t> const& total_match_count) {
            if (WebViewController::on_find_result) {
                auto total = total_match_count.value_or(0);
                // The engine reports a 0-based index; present it 1-based, and 0 when empty.
                WebViewController::on_find_result(total == 0 ? 0 : current_match_index + 1, total);
            }
        };

        // Window manipulation (Fullscreen API, window.moveTo/resizeTo, minimize/maximize).
        // Forward to the chrome, which drives the top-level UltraCanvas window across the firewall.
        // (Qualify the left side: on_resize_window exists on both base classes.)
        ViewImplementation::on_fullscreen_window = [this] { if (WebViewController::on_enter_fullscreen) WebViewController::on_enter_fullscreen(); };
        ViewImplementation::on_exit_fullscreen_window = [this] { if (WebViewController::on_exit_fullscreen) WebViewController::on_exit_fullscreen(); };
        ViewImplementation::on_minimize_window = [this] { if (WebViewController::on_minimize) WebViewController::on_minimize(); };
        ViewImplementation::on_maximize_window = [this] { if (WebViewController::on_maximize) WebViewController::on_maximize(); };
        ViewImplementation::on_restore_window = [this] { if (WebViewController::on_restore) WebViewController::on_restore(); };
        ViewImplementation::on_reposition_window = [this](Gfx::IntPoint position) { if (WebViewController::on_move_window) WebViewController::on_move_window(position.x(), position.y()); };
        ViewImplementation::on_resize_window = [this](Gfx::IntSize size) { if (WebViewController::on_resize_window) WebViewController::on_resize_window(size.width(), size.height()); };

        // Hovered-link status display: forward the URL (empty on unhover) to the chrome.
        on_link_hover = [this](URL::URL const& url) { if (WebViewController::on_link_hover_change) WebViewController::on_link_hover_change(url.serialize()); };
        on_link_unhover = [this] { if (WebViewController::on_link_hover_change) WebViewController::on_link_hover_change(String {}); };

        // Upstream removed the dedicated on_audio_play_state_changed hook (and the AudioPlayState
        // enum). Audio activity is now one of several per-tab indicators, reported through
        // on_tab_indicator_change; react to the PlayingAudio indicator and re-derive our state.
        ViewImplementation::on_tab_indicator_change = [this](WebView::TabIndicator indicator, bool) {
            if (indicator == WebView::TabIndicator::PlayingAudio)
                notify_audio_state();
        };

        ViewImplementation::on_screen_wake_lock_state_changed = [this](Web::ScreenWakeLockState state) {
            if (WebViewController::on_wake_lock_change)
                WebViewController::on_wake_lock_change(state == Web::ScreenWakeLockState::Acquired);
        };
        // Upstream replaced on_request_tooltip_override/on_stop_tooltip_override (which carried a
        // position) with on_enter_tooltip_area(title)/on_leave_tooltip_area(), which do not. The
        // firewall's on_tooltip_override still takes a position, so pass (0,0); the chrome shows
        // the tooltip at the current pointer position anyway.
        on_enter_tooltip_area = [this](ByteString const& tooltip) {
            if (WebViewController::on_tooltip_override)
                WebViewController::on_tooltip_override(0, 0, MUST(String::from_byte_string(tooltip)));
        };
        on_leave_tooltip_area = [this] {
            if (WebViewController::on_tooltip_override_end)
                WebViewController::on_tooltip_override_end();
        };
        on_input_method_state_change = [] {
            // UltraCanvas manages composition/caret inside its text-input element (see OnEvent) and
            // exposes no separate platform input-context to notify, so there is nothing to do here.
            // Wired explicitly to document that this hook is intentionally a no-op for UltraCanvas.
        };

        // Reflect the page's hover cursor (pointer over links, I-beam over text, ...).
        // SetMouseCursor() is X11-free; the UltraCanvas app applies the hovered
        // element's cursor to the native window on the next pointer update.
        on_cursor_change = [this](Gfx::Cursor const& cursor) {
            SetMouseCursor(cursor_from(cursor));
        };

        // JavaScript dialogs (window.alert/confirm/prompt). Each shows an UltraCanvas
        // modal via the X11 firewall and reports the result back through the matching
        // *_closed() method so WebContent can resume the blocked script.
        on_request_alert = [this](Utf16String const& message) {
            show_alert_dialog(to_utf8_std(message), [this] { alert_closed(); });
        };
        on_request_confirm = [this](Utf16String const& message) {
            show_confirm_dialog(to_utf8_std(message), [this](bool accepted) { confirm_closed(accepted); });
        };
        on_request_prompt = [this](Utf16String const& message, Utf16String const& default_value) {
            show_prompt_dialog(to_utf8_std(message), to_utf8_std(default_value),
                [this](bool accepted, std::string const& text) {
                    if (accepted)
                        prompt_closed(Utf16String::from_utf8(StringView { text.data(), text.length() }));
                    else
                        prompt_closed({});
                });
        };

        // Context menus are delivered via the did_request_context_menu() override below: the
        // engine calls it on a right-click with a ContextMenuRequest describing the target
        // (page/link/image/media + selection/misspelling/etc.), and we build the firewall's
        // ContextMenuItem tree from it and pop it up. Nothing to wire here anymore.

        // HTML <select> dropdowns: the engine hands us the option list and blocks until we
        // report the chosen option id (or {} on dismiss) via select_dropdown_closed(). Show the
        // options as a native popup at the select's on-screen position.
        on_request_select_dropdown = [this](Gfx::IntPoint content_position, i32 minimum_width, Vector<Web::HTML::SelectItem> items) {
            std::vector<ContextMenuItem> menu_items;

            auto add_option = [&](Web::HTML::SelectItemOption const& option, bool in_group) {
                ContextMenuItem item;
                // Options are Action items (they close the popup on click, unlike checkboxes), so
                // mark the current selection with a checkmark and indent option-group members.
                std::string prefix = option.selected ? "\xe2\x9c\x94 " : "";
                if (in_group)
                    prefix = "    " + prefix;
                item.label = prefix + to_utf8_std(option.label);
                item.enabled = !option.disabled;
                auto id = option.id;
                item.on_activate = [this, id] { select_dropdown_closed(id); };
                menu_items.push_back(move(item));
            };

            for (auto const& select_item : items) {
                select_item.visit(
                    [&](Web::HTML::SelectItemOption const& option) { add_option(option, false); },
                    [&](Web::HTML::SelectItemOptionGroup const& group) {
                        ContextMenuItem header;
                        header.label = to_utf8_std(group.label);
                        header.enabled = false; // group label, not selectable
                        menu_items.push_back(move(header));
                        for (auto const& option : group.items)
                            add_option(option, true);
                    },
                    [&](Web::HTML::SelectItemSeparator const&) {
                        ContextMenuItem separator;
                        separator.is_separator = true;
                        menu_items.push_back(move(separator));
                    });
            }

            // content_position is relative to this view; offset by the view's window position.
            auto bounds = GetBoundsInWindow();
            int window_x = static_cast<int>(bounds.x) + content_position.x();
            int window_y = static_cast<int>(bounds.y) + content_position.y();
            show_select_dropdown(move(menu_items), window_x, window_y, minimum_width, [this] { select_dropdown_closed({}); });
        };

        // <input type=file>: show a native open dialog (single or multiple) and hand the chosen
        // files back to the engine. File filters are ignored for now (all files shown).
        on_request_file_picker = [this](auto const&, Web::HTML::AllowMultipleFiles allow_multiple) {
            Vector<Web::HTML::SelectedFile> selected_files;
            auto add_path = [&](std::string const& path) {
                if (path.empty())
                    return;
                if (auto file = WebView::create_selected_file(ByteString { path.data(), path.length() }); !file.is_error())
                    selected_files.append(file.release_value());
            };
            if (allow_multiple == Web::HTML::AllowMultipleFiles::Yes) {
                for (auto const& path : show_open_files_dialog("Select Files", std::string {}))
                    add_path(path);
            } else {
                add_path(show_open_file_dialog("Select File", std::string {}));
            }
            file_picker_closed(move(selected_files));
        };

        // <input type=color>: show a modal color picker seeded with the current value; report the
        // chosen color (or the unchanged one on cancel) back via color_picker_update(..., Closed).
        on_request_color_picker = [this](Gfx::Color current_color) {
            show_color_picker(current_color.red(), current_color.green(), current_color.blue(),
                [this](bool accepted, u8 r, u8 g, u8 b) {
                    color_picker_update(
                        accepted ? Optional<Gfx::Color>(Gfx::Color(r, g, b)) : Optional<Gfx::Color> {},
                        Web::HTML::ColorPickerUpdateState::Closed);
                });
        };

        // Seed a non-zero viewport before initialize_tab(): the base reads viewport_size()
        // (which returns m_viewport_size) when it first displays the traversable and registers
        // the compositor context, which would otherwise be 0x0 until the first layout pass —
        // leaving WebContent with a zero viewport and no backing stores to present. The real
        // size follows from the window via set_viewport_size() -> handle_resize().
        m_viewport_size = { 1024, 768 };
        m_window_size = m_viewport_size;

        // Upstream replaced initialize_client(CreateNewClient::Yes) with initialize_tab(), which
        // opens the WebContent page/traversable, marks the given visibility state, and wires up the
        // compositor context internally (there is no more per-view client()/m_client_state to reach
        // into). It also pushes the system theme via our system_theme() override below.
        MUST(initialize_tab(Web::HTML::VisibilityState::Visible));

        // This backend presents CPU/shareable bitmaps (it blits the displayed frame through Cairo)
        // and has no GPU/DMABuf present path. Mark the compositor context as presenting from CPU
        // memory so the Compositor shares frames as CPU bitmaps (which we consume in Render via
        // backing_stores().displayed_frame()) rather than GPU images we never read. Replaces the
        // old Application::notify_compositor_gpu_presentation_unavailable() wiring.
        set_presents_from_cpu_memory(true);

        // Give the Compositor a display + refresh rate. Presents are driven by a per-display vsync
        // scheduler keyed on the context's refresh rate; with no metadata the rate is 0, the vsync
        // never ticks, and no frame is ever presented. No real display id here (single X11 screen);
        // the default 60 fps is fine. Replaces the old update_compositor_display_metadata() call.
        set_display_metadata({}, m_maximum_frames_per_second, {});

        // DROPPED: there is no longer a per-view user style sheet API on ViewImplementation. The
        // former user-origin "::selection { background:#3584e4; color:#fff }" rule (a readable
        // desktop-style text-selection highlight) can no longer be injected, so selected text uses
        // the engine's default (themed) selection color. If upstream reintroduces a user-stylesheet
        // hook, restore that rule here.

        // A freshly-created view is the one the user is looking at.
        static_cast<Application&>(WebView::Application::the()).set_active_view(this);
    }

    virtual ~WebContentView() override
    {
        static_cast<Application&>(WebView::Application::the()).clear_active_view_if(this);
    }

    // ===== WebViewController =====
    virtual void load(StringView url) override
    {
        // sanitize_url turns user input into a URL like a real address bar: a bare host such as
        // "google.com" (no scheme) becomes "https://google.com", and non-URL text (e.g. a search
        // phrase) becomes a query on the configured search engine.
        auto sanitized = WebView::sanitize_url(url, WebView::Application::settings().search_engine_settings().engine);
        if (!sanitized.has_value())
            return;

        // If we guessed https:// for a scheme-less host, remember an http:// fallback so we can
        // retry once if the https navigation fails at the network level (some hosts are
        // http-only) — matching mainstream browsers. Cleared on any explicitly-schemed load. Only
        // arm it for a genuine host-guess (the sanitized URL is "https://<input>"), not a search
        // query that merely happens to be https.
        m_scheme_probe_fallback = {};
        auto trimmed = url.trim_whitespace();
        if (sanitized->scheme() == "https"sv && !trimmed.contains("://"sv)) {
            auto guessed_https = MUST(String::formatted("https://{}", trimmed));
            auto serialized = sanitized->serialize();
            if (serialized.bytes_as_string_view().starts_with(guessed_https.bytes_as_string_view()))
                m_scheme_probe_fallback = MUST(String::formatted("http://{}", trimmed));
        }

        // ViewImplementation::load() now takes a prepared navigation descriptor, not a URL.
        // load_from_browser_ui() is the URL entry point: it builds the descriptor from the URL via
        // traversable().prepare_navigation() (the same way the address bar navigates).
        load_from_browser_ui(sanitized.release_value());
    }
    virtual void reload() override { ViewImplementation::reload(); }
    virtual void navigate_back() override { (void)traverse_the_history_by_delta(-1); }
    virtual void navigate_forward() override { (void)traverse_the_history_by_delta(1); }
    virtual void zoom_in() override { ViewImplementation::zoom_in(); }
    virtual void zoom_out() override { ViewImplementation::zoom_out(); }
    virtual void reset_zoom() override { ViewImplementation::reset_zoom(); }
    virtual void set_zoom(double factor) override { ViewImplementation::set_zoom(factor); }
    virtual double current_zoom() const override { return zoom_level(); }
    virtual void start_find(StringView query, bool case_sensitive) override { ViewImplementation::find_in_page(Utf16String::from_utf8(query), case_sensitive ? CaseSensitivity::CaseSensitive : CaseSensitivity::CaseInsensitive); }
    virtual void find_next() override { find_in_page_next_match(); }
    virtual void find_previous() override { find_in_page_previous_match(); }
    virtual void stop_find() override { ViewImplementation::find_in_page(Utf16String {}); }
    virtual void toggle_bookmark() override
    {
        // WebView::Application::toggle_bookmark_for_view() was removed (bookmarks moved into the
        // frontend). Toggle via the frontend BookmarkStore bridge instead, keyed on this view's URL.
        auto page_url = url().serialize();
        auto page_title = title().to_utf8();
        toggle_bookmark_for_url(
            std::string { page_url.bytes_as_string_view().characters_without_null_termination(), page_url.bytes_as_string_view().length() },
            std::string { page_title.bytes_as_string_view().characters_without_null_termination(), page_title.bytes_as_string_view().length() });
    }
    virtual std::shared_ptr<UltraCanvas::UCImageRaster> capture_thumbnail(int max_w, int max_h) override
    {
        // Use the latest painted frame (front buffer, or the retained backup for a hidden/background
        // tab) and re-encode it as PNG so UCImageRaster can load it (it has no raw-pixel constructor).
        // Only happens on hover, so the per-call PNG round-trip is fine.
        // (backing_stores().displayed_frame() replaces the old m_client_state / m_backup_shared_image_buffer.)
        auto frame = backing_stores().displayed_frame();
        if (!frame.has_value() || !frame->shared_image_buffer)
            return nullptr;
        Gfx::SharedImageBuffer const* image_buffer = frame->shared_image_buffer;
        auto bitmap = image_buffer->bitmap();
        int sw = bitmap->width();
        int sh = bitmap->height();
        if (sw <= 0 || sh <= 0 || max_w <= 0 || max_h <= 0)
            return nullptr;
        // APPROXIMATED: upstream removed Gfx::Bitmap::scaled() (bitmap scaling moved into the
        // Rust-based painting pipeline and is no longer exposed here), so we can no longer downscale
        // to max_w x max_h before encoding. Encode the frame at full size instead; UCImageRaster
        // scales it to the hover-preview box on display. The max_w/max_h args are now only an
        // upper-bound hint honored by the display-side scaling, not here.
        (void)max_w;
        (void)max_h;
        auto png = Gfx::PNGWriter::encode(*bitmap);
        if (png.is_error())
            return nullptr;
        return UltraCanvas::UCImageRaster::LoadFromMemory(png.value().data(), png.value().size());
    }
    virtual void toggle_mute() override
    {
        toggle_page_mute_state();
        // The engine only fires on_audio_play_state_changed when the play state changes, not
        // when mute toggles — so push the new state to the chrome ourselves.
        notify_audio_state();
    }

    virtual void set_visible(bool visible) override
    {
        set_system_visibility_state(visible ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
        // The visible tab is the active one; report it so active_web_view()-based flows
        // (bookmarks, context menus) target this view.
        if (visible)
            static_cast<Application&>(WebView::Application::the()).set_active_view(this);
    }

    virtual void set_viewport_size(int width, int height) override
    {
        if (width <= 0 || height <= 0)
            return;
        SetElementSize(UltraCanvas::CSSLayout::Dimension::Px(static_cast<float>(width)),
            UltraCanvas::CSSLayout::Dimension::Px(static_cast<float>(height)));
        if (m_viewport_size == Gfx::IntSize { width, height })
            return;
        m_viewport_size = { width, height };
        m_window_size = m_viewport_size;
        // The per-view client()/m_client_state and the manual async_set_viewport/
        // update_compositor_viewport calls are gone upstream. handle_resize() now does both (sends
        // the viewport to the page and updates the compositor viewport). It signals the resize as
        // in-progress (WindowResizingInProgress::Yes), so follow it with a resize-complete viewport
        // update (::No, the default) via the page's compositor context so the Compositor presents
        // the new size immediately instead of deferring.
        handle_resize();
        WebView::Application::the().update_compositor_viewport(
            page().compositor_context_id(),
            viewport_size().to_type<int>(),
            m_device_pixel_ratio);
    }

    // ===== UltraCanvasUIElement =====
    virtual void Render(UltraCanvas::IRenderContext* ctx, UltraCanvas::Rect2Df const&) override
    {
        auto* cr = static_cast<cairo_t*>(ctx->GetNativeContext());
        if (!cr)
            return;

        // NOTE: the viewport is driven by set_viewport_size() from the window size, not
        // from GetWidth() here — reading the laid-out width per-frame fed back through
        // the layout and made the viewport grow without bound.

        // Upstream moved backing-store state into PageBackingStores: backing_stores().displayed_frame()
        // yields the frame to show (the front backing store's, or the retained backup's), with its
        // shared_image_buffer — replacing the old m_client_state.front_bitmap / m_backup_shared_image_buffer.
        Gfx::SharedImageBuffer const* image_buffer = nullptr;
        if (auto frame = backing_stores().displayed_frame(); frame.has_value())
            image_buffer = frame->shared_image_buffer;

        cairo_save(cr);
        cairo_rectangle(cr, 0, 0, GetWidth(), GetHeight());
        cairo_clip(cr);

        if (image_buffer) {
            auto bitmap = image_buffer->bitmap();
            // Gfx RGB32 and Cairo RGB24 share byte layout (BGRX) on little-endian,
            // so this wraps the shared scanlines with no per-pixel conversion. Cairo
            // requires the stride to equal cairo_format_stride_for_width(); if the Gfx
            // pitch differs the surface is created in an error state and paints nothing,
            // so fall back to a matched-stride copy in that case.
            auto width = bitmap->width();
            auto height = bitmap->height();
            auto pitch = static_cast<int>(bitmap->pitch());
            auto cairo_stride = cairo_format_stride_for_width(CAIRO_FORMAT_RGB24, width);

            cairo_surface_t* surface = nullptr;
            if (pitch == cairo_stride) {
                surface = cairo_image_surface_create_for_data(
                    bitmap->scanline_u8(0), CAIRO_FORMAT_RGB24, width, height, pitch);
            } else {
                surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, width, height);
                if (cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS) {
                    auto* dst = cairo_image_surface_get_data(surface);
                    auto dst_stride = cairo_image_surface_get_stride(surface);
                    auto row_bytes = min(pitch, dst_stride);
                    for (int y = 0; y < height; ++y)
                        memcpy(dst + static_cast<size_t>(y) * dst_stride, bitmap->scanline_u8(0) + static_cast<size_t>(y) * pitch, row_bytes);
                    cairo_surface_mark_dirty(surface);
                }
            }

            cairo_set_source_surface(cr, surface, 0, 0);
            cairo_paint(cr);
            cairo_surface_destroy(surface);
        } else {
            auto color = page_background_color();
            cairo_set_source_rgb(cr, color.red() / 255.0, color.green() / 255.0, color.blue() / 255.0);
            cairo_paint(cr);
        }

        cairo_restore(cr);
    }

    virtual bool OnEvent(UltraCanvas::UCEvent const& event) override
    {
        using UltraCanvas::UCEventType;
        switch (event.type) {
        case UCEventType::MouseDown:
            SetFocus(true);
            enqueue_mouse_event(Web::MouseEvent::Type::MouseDown, event);
            return true;
        case UCEventType::MouseUp:
            enqueue_mouse_event(Web::MouseEvent::Type::MouseUp, event);
            return true;
        case UCEventType::MouseMove:
            enqueue_mouse_event(Web::MouseEvent::Type::MouseMove, event);
            return true;
        case UCEventType::MouseWheel:
            enqueue_mouse_event(Web::MouseEvent::Type::MouseWheel, event);
            return true;
        case UCEventType::TextInput: {
            // IME / composed text (e.g. CJK): a commit of more than one code point can't
            // be expressed as a single key event, so commit it directly through the
            // input-method path. Single code points fall through to the key-event path so
            // shortcuts and page keydown handlers still observe them.
            Utf8View text_view { StringView { event.text.data(), event.text.length() } };
            size_t code_points = 0;
            for (auto it = text_view.begin(); it != text_view.end() && code_points < 2; ++it)
                ++code_points;
            if (code_points > 1) {
                commit_text_from_input_method(Utf16String::from_utf8(StringView { event.text.data(), event.text.length() }));
                return true;
            }
            [[fallthrough]];
        }
        case UCEventType::KeyDown:
            enqueue_key_event(Web::KeyEvent::Type::KeyDown, event);
            return true;
        case UCEventType::KeyUp:
            enqueue_key_event(Web::KeyEvent::Type::KeyUp, event);
            return true;
        default:
            return UltraCanvas::UltraCanvasUIElement::OnEvent(event);
        }
    }

    virtual bool AcceptsFocus() const override { return true; }

    // ===== WebView::ViewImplementation =====
    virtual Web::DevicePixelSize viewport_size() const override
    {
        return m_viewport_size.to_type<Web::DevicePixels>();
    }
    virtual Gfx::IntPoint to_content_position(Gfx::IntPoint widget_position) const override { return widget_position; }
    virtual Gfx::IntPoint to_widget_position(Gfx::IntPoint content_position) const override { return content_position; }

private:
    // Push the current audio play/mute state to the chrome (tab badge + mute menu label).
    void notify_audio_state()
    {
        if (!WebViewController::on_audio_play_state_changed)
            return;
        // "Playing" is now derived from the PlayingAudio tab indicator rather than a dedicated
        // audio-play-state enum (both were removed upstream).
        bool playing = is_playing_audio();
        bool muted = page_mute_state() == Web::HTML::MuteState::Muted;
        WebViewController::on_audio_play_state_changed(playing, muted);
    }

    // Provide WebContent the system theme/palette. The base calls this (via system_theme()) for
    // every page that comes to host the tab's documents — replacing the old explicit
    // client().async_update_system_theme() push, which reached into the now-removed per-view
    // client()/m_client_state. Without a valid palette the default text-selection highlight color
    // (palette.selection()) is transparent and selections are invisible except on pages with their
    // own ::selection CSS. Loaded lazily once and cached; best-effort (an invalid buffer on failure
    // simply leaves the palette empty, never breaking page loading).
    virtual Core::AnonymousBuffer system_theme() override
    {
        if (!m_system_theme.is_valid()) {
            auto theme_ini = Core::Resource::load_from_uri("resource://themes/Default.ini"sv);
            if (theme_ini.is_error())
                return {};
            auto theme = Gfx::load_system_theme(theme_ini.value()->filesystem_path().to_byte_string());
            if (theme.is_error())
                return {};
            m_system_theme = theme.release_value();
        }
        return m_system_theme;
    }

    // ===== Context menus (new callback model) =====
    //
    // Upstream removed WebView::Menu/Action; the engine now calls did_request_context_menu()
    // with a ContextMenuRequest describing the target, and the frontend builds the menu. We
    // translate the request into the firewall's std-only ContextMenuItem tree (so no LibWebView
    // type crosses to the X11 side) and show it at the right-click position.
    //
    // Modelled on UI/Qt/ContextMenus.cpp. Intentionally dropped vs. the Qt menu (kept to the
    // common, high-value actions): dictionary "Look Up", "Search <engine> for …", spelling
    // ignore/learn beyond the suggestion list, "Copy Link to Highlight", "Report Website Issue",
    // "Take Screenshot…", "Paste and Match Style", media "Statistics"/playback-rate row, and the
    // private-window link variant. Inspect Element appears only when a DevTools hook is wired.

    // Copy a URL to the system clipboard in the same text form Qt uses (url_text_to_copy).
    void copy_url_to_clipboard(URL::URL const& url)
    {
        auto text = WebView::url_text_to_copy(url);
        if (!text.is_empty())
            WebView::Application::the().set_clipboard_text(MUST(String::from_byte_string(text)));
    }

    // Open-in-new-tab / new-window for a page/link/image/media URL. A prepared navigation (from
    // the page) is preferred so the initiator/referrer are correct; otherwise fall back to the URL.
    void add_open_url_actions(std::vector<ContextMenuItem>& items, URL::URL const& url,
        Optional<Web::HTML::PreparedNavigationDescriptor> const& navigation, std::string const& label)
    {
        add_menu_item(items, label, [this, url, navigation] {
            if (navigation.has_value())
                open_navigation_in_new_tab(*navigation, Web::HTML::ActivateTab::No);
            else
                open_url_in_new_tab(url, Web::HTML::ActivateTab::No);
        });
        if (is_private() == WebView::IsPrivate::No) {
            add_menu_item(items, "Open Link in New Window", [this, url, navigation] {
                if (navigation.has_value())
                    open_navigation_in_new_window(*navigation, WebView::IsPrivate::No);
                else
                    open_url_in_new_window(url, WebView::IsPrivate::No);
            });
        }
    }

    // Link actions (shared by link + image-with-link menus): open in new tab/window, copy the
    // address (labelled per URL type), download, and "Save Link As…".
    void add_link_actions(std::vector<ContextMenuItem>& items, Web::HTML::PreparedNavigationDescriptor const& navigation)
    {
        auto url = navigation.url;
        auto copy_label = [&]() -> std::string {
            switch (WebView::url_type(url)) {
            case WebView::URLType::Email:
                return "Copy Email Address";
            case WebView::URLType::Telephone:
                return "Copy Phone Number";
            case WebView::URLType::Other:
            default:
                return "Copy Link";
            }
        }();
        add_open_url_actions(items, url, navigation, "Open Link in New Tab");
        add_separator(items);
        add_menu_item(items, move(copy_label), [this, url] { copy_url_to_clipboard(url); });
        add_menu_item(items, "Download Linked File", [this, url] { download_url(url, PromptForPath::No); });
        add_menu_item(items, "Save Link As…", [this, url] { download_url(url, PromptForPath::Yes); });
    }

    // Cut (editable only), Copy (editable or with a selection), Paste + Select All (editable only).
    void add_text_edit_actions(std::vector<ContextMenuItem>& items, bool is_editable, bool has_selection)
    {
        if (is_editable)
            add_menu_item(items, "Cut", [this] { (void)cut_selected_text(); });
        if (is_editable || has_selection)
            add_menu_item(items, "Copy", [this] {
                selected_text()->when_resolved([](ByteString const& text) {
                    if (!text.is_empty())
                        WebView::Application::the().set_clipboard_text(MUST(String::from_byte_string(text)));
                });
            });
        if (is_editable) {
            add_menu_item(items, "Paste", [this] { paste_from_clipboard(Web::Clipboard::PasteMode::AllMimeTypes); });
            add_menu_item(items, "Select All", [this] { select_all(); });
        }
    }

    // Misspelled-word suggestions (replace via replace_context_menu_misspelling), or a disabled
    // "No Guesses Found" row when there are none.
    void add_spelling_actions(std::vector<ContextMenuItem>& items, WebView::ContextMenuRequest const& request)
    {
        if (!request.misspelled_word.has_value())
            return;
        if (request.spelling_guesses.is_empty()) {
            add_menu_item(items, "No Guesses Found", nullptr, false);
        } else {
            for (auto const& guess : request.spelling_guesses) {
                add_menu_item(items, to_utf8_std(guess), [this, guess] { replace_context_menu_misspelling(guess); });
            }
        }
    }

    // Inspect Element — only when the engine reported the element inspectable (which it does only
    // when a DevTools inspect hook is wired via on_inspect_element_request).
    void add_inspect_element_action(std::vector<ContextMenuItem>& items, WebView::ContextMenuRequest const& request)
    {
        if (!request.can_inspect_element)
            return;
        add_separator(items);
        add_menu_item(items, "Inspect Element", [this] { inspect_context_menu_element(); });
    }

    std::vector<ContextMenuItem> build_page_context_menu(WebView::ContextMenuRequest const& request)
    {
        std::vector<ContextMenuItem> items;
        bool has_selection = request.selected_text.has_value();
        bool is_about_page = !request.is_editable && !has_selection;

        add_spelling_actions(items, request);
        add_separator(items);
        if (is_about_page) {
            add_menu_item(items, "Back", [this] { (void)traverse_the_history_by_delta(-1); }, can_navigate_back());
            add_menu_item(items, "Forward", [this] { (void)traverse_the_history_by_delta(1); }, can_navigate_forward());
            add_menu_item(items, "Reload", [this] { reload(); });
        }
        add_separator(items);
        add_text_edit_actions(items, request.is_editable, has_selection);
        add_separator(items);
        if (is_about_page)
            add_menu_item(items, "View Source", [this] { get_source(); }, can_view_source());
        add_inspect_element_action(items, request);
        return items;
    }

    std::vector<ContextMenuItem> build_selected_text_link_context_menu(WebView::ContextMenuRequest const& request, URL::URL const& url)
    {
        std::vector<ContextMenuItem> items;
        add_open_url_actions(items, url, {}, "Open Link in New Tab");
        add_separator(items);
        add_text_edit_actions(items, request.is_editable, true);
        add_inspect_element_action(items, request);
        return items;
    }

    std::vector<ContextMenuItem> build_link_context_menu(WebView::ContextMenuRequest const& request)
    {
        std::vector<ContextMenuItem> items;
        add_link_actions(items, *request.link_navigation);
        add_inspect_element_action(items, request);
        return items;
    }

    std::vector<ContextMenuItem> build_image_context_menu(WebView::ContextMenuRequest const& request)
    {
        std::vector<ContextMenuItem> items;
        auto const& navigation = *request.navigation;
        auto url = navigation.url;

        if (request.link_navigation.has_value()) {
            add_link_actions(items, *request.link_navigation);
            add_separator(items);
        }
        add_menu_item(items, "Open Image in New Tab", [this, url, navigation] {
            open_navigation_in_new_tab(navigation, Web::HTML::ActivateTab::No);
        });
        add_menu_item(items, "Open Image", [this, navigation] { ViewImplementation::load(navigation); });
        add_separator(items);
        add_menu_item(items, "Copy Image", [this] { copy_context_menu_image(); }, request.image_can_be_copied);
        add_menu_item(items, "Copy Image Address", [this, url] { copy_url_to_clipboard(url); });
        add_menu_item(items, "Save Image As…", [this, url, mime = request.image_mime_type] {
            download_url(url, PromptForPath::Yes, mime);
        });
        add_inspect_element_action(items, request);
        return items;
    }

    std::vector<ContextMenuItem> build_media_context_menu(WebView::ContextMenuRequest const& request)
    {
        using WebView::ContextMenuMediaAction;
        std::vector<ContextMenuItem> items;
        auto const& media = *request.media;
        auto media_action = [this](ContextMenuMediaAction action) {
            return [this, action] { do_context_menu_media_action(action); };
        };

        add_menu_item(items, media.is_playing ? "Pause" : "Play", media_action(ContextMenuMediaAction::TogglePlay));
        add_menu_item(items, media.is_muted ? "Unmute" : "Mute", media_action(ContextMenuMediaAction::ToggleMute));
        add_menu_item(items, media.has_user_agent_controls ? "Hide Controls" : "Show Controls", media_action(ContextMenuMediaAction::ToggleControls));
        {
            // "Loop" as a checkable toggle (checkmark reflects the current state).
            ContextMenuItem loop;
            loop.label = "Loop";
            loop.checkable = true;
            loop.checked = media.is_looping;
            loop.on_activate = media_action(ContextMenuMediaAction::ToggleLoop);
            items.push_back(move(loop));
        }
        add_separator(items);
        if (media.is_picture_in_picture)
            add_menu_item(items, "Exit Picture in Picture", media_action(ContextMenuMediaAction::TogglePictureInPicture));
        else if (media.can_enter_picture_in_picture)
            add_menu_item(items, "Picture in Picture", media_action(ContextMenuMediaAction::TogglePictureInPicture));
        if (media.is_video && media.is_fullscreen)
            add_menu_item(items, "Exit Full Screen", media_action(ContextMenuMediaAction::ToggleFullscreen));
        else if (media.is_video)
            add_menu_item(items, "Full Screen", media_action(ContextMenuMediaAction::ToggleFullscreen));
        add_separator(items);
        if (media.media_url.has_value()) {
            auto url = *media.media_url;
            if (request.navigation.has_value()) {
                auto navigation = *request.navigation;
                add_menu_item(items, media.is_video ? "Open Video in New Tab" : "Open Audio in New Tab", [this, navigation] {
                    open_navigation_in_new_tab(navigation, Web::HTML::ActivateTab::No);
                });
                add_menu_item(items, media.is_video ? "Open Video" : "Open Audio", [this, navigation] { ViewImplementation::load(navigation); });
            }
            add_menu_item(items, media.is_video ? "Copy Video Address" : "Copy Audio Address", [this, url] { copy_url_to_clipboard(url); });
        }
        add_inspect_element_action(items, request);
        return items;
    }

    // The engine's context-menu entry point (new upstream model). Builds the appropriate menu
    // variant and shows it via the X11-side popup at the last right-click position.
    virtual void did_request_context_menu(WebView::ContextMenuRequest request) override
    {
        std::vector<ContextMenuItem> items;
        switch (request.kind) {
        case WebView::ContextMenuKind::Page:
            // A selected run of text that is itself a URL gets the link-style menu.
            if (request.selected_text.has_value()) {
                if (auto url = WebView::url_from_text(*request.selected_text); url.has_value()) {
                    items = build_selected_text_link_context_menu(request, *url);
                    break;
                }
            }
            items = build_page_context_menu(request);
            break;
        case WebView::ContextMenuKind::Link:
            items = request.link_navigation.has_value() ? build_link_context_menu(request) : build_page_context_menu(request);
            break;
        case WebView::ContextMenuKind::Image:
            items = request.navigation.has_value() ? build_image_context_menu(request) : build_page_context_menu(request);
            break;
        case WebView::ContextMenuKind::Media:
            items = request.media.has_value() ? build_media_context_menu(request) : build_page_context_menu(request);
            break;
        }

        // Drop a trailing separator left by an omitted final section.
        if (!items.empty() && items.back().is_separator)
            items.pop_back();

        show_context_menu(move(items), m_last_pointer_window.x(), m_last_pointer_window.y());
    }

    void enqueue_mouse_event(Web::MouseEvent::Type type, UltraCanvas::UCEvent const& event)
    {
        // Remember where the pointer is (window-relative) so a context-menu request that
        // arrives asynchronously from WebContent can pop up at the click position.
        m_last_pointer_window = { event.pointerWindow.x, event.pointerWindow.y };

        Web::DevicePixelPoint position = { event.pointer.x, event.pointer.y };
        Web::DevicePixelPoint screen_position = { event.pointerGlobal.x, event.pointerGlobal.y };
        auto button = button_from(event.button);
        auto buttons = (type == Web::MouseEvent::Type::MouseDown) ? button : Web::UIEvents::MouseButton::None;

        if (button == Web::UIEvents::MouseButton::None
            && (type == Web::MouseEvent::Type::MouseDown || type == Web::MouseEvent::Type::MouseUp)) {
            return;
        }

        // UltraCanvas reports ±1 per wheel notch (X11 Button4/5), and WebContent
        // applies wheel_delta_y as device pixels — so a raw delta scrolls just 1px.
        // Scale by a per-notch step to get a Chrome-like speed (Qt's backend uses 40px).
        static constexpr double wheel_scroll_step_px = 40;
        double wheel_delta_y = 0;
        if (type == Web::MouseEvent::Type::MouseWheel)
            wheel_delta_y = -static_cast<double>(event.wheelDelta) * wheel_scroll_step_px;

        // The MouseEvent aggregate gained fields upstream (wheel tick 120ths, wheel-delta
        // precision, scroll gesture phase) between modifiers and click_count. Spell them out
        // explicitly: wheel_delta_x/y, tick_120ths_x/y, Discrete precision, no gesture phase,
        // click_count = 1, no browser data.
        enqueue_input_event(Web::MouseEvent {
            type, position, screen_position, button, buttons, modifiers_from(event),
            0, wheel_delta_y, 0, 0,
            Web::WheelDeltaPrecision::Discrete, Web::ScrollGesturePhase::None, 1, nullptr });
    }

    void enqueue_key_event(Web::KeyEvent::Type type, UltraCanvas::UCEvent const& event)
    {
        auto keycode = keycode_from(event.virtualKey);
        auto modifiers = modifiers_from(event);
        auto code_point = code_point_from(event);

        if (event.virtualKey == UltraCanvas::UCKeys::Return || event.virtualKey == UltraCanvas::UCKeys::Enter)
            code_point = '\n';

        bool should_insert_text = type == Web::KeyEvent::Type::KeyDown && code_point != 0;
        enqueue_input_event(Web::KeyEvent { type, keycode, modifiers, code_point, false, should_insert_text, nullptr });
    }

    Gfx::IntSize m_viewport_size;
    Gfx::IntPoint m_last_pointer_window;
    // Cached system theme/palette, loaded lazily in system_theme() and reused for every hosting page.
    Core::AnonymousBuffer m_system_theme;
    // Set when load() guessed https:// for a scheme-less host; holds the http:// URL to retry
    // once if the https navigation fails at the network level. See the on_network_request_finished
    // handler and load().
    Optional<String> m_scheme_probe_fallback;
};

WebViewHandle create_web_content_view(bool is_private)
{
    auto view = std::make_shared<WebContentView>(is_private);
    return WebViewHandle {
        std::static_pointer_cast<WebViewController>(view),
        std::static_pointer_cast<UltraCanvas::UltraCanvasUIElement>(view),
    };
}

}
