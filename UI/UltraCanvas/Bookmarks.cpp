/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// LibWebView side of the bookmark bridge (see Bookmarks.h). This TU includes LibWebView
// (namespace GC) and so must stay X11-free — it never includes UltraCanvas window/app headers.
//
// Upstream moved bookmark storage out of LibWebView into each frontend, so the UltraCanvas
// frontend carries its own BookmarkStore (UI/UltraCanvas/BookmarkStore.{h,cpp}, a port of the Qt
// store). The store, its FaviconStore, and all AK/LibWebView types stay on this side of the
// firewall; the chrome only ever sees the plain std types declared in Bookmarks.h.

#include <AK/Base64.h>
#include <AK/LexicalPath.h>
#include <AK/OwnPtr.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebCommon/HTML/ActivateTab.h>
#include <LibWebView/Application.h>
#include <LibWebView/FaviconStore.h>
#include <LibWebView/Settings.h>
#include <LibWebView/URL.h>

#include <UI/UltraCanvas/BookmarkStore.h>
#include <UI/UltraCanvas/Bookmarks.h>

namespace Ladybird {

static std::function<void()> s_on_bookmarks_changed;
static std::function<void()> s_on_bookmarks_bar_visibility_changed;
static std::function<void()> s_on_menu_bar_visibility_changed;

static std::string to_std(StringView view)
{
    return std::string { view.characters_without_null_termination(), view.length() };
}

static StringView sv(std::string const& s)
{
    return StringView { s.data(), s.length() };
}

static String to_ak(std::string const& s)
{
    return MUST(String::from_utf8(sv(s)));
}

static Optional<String> to_optional_ak(std::string const& s)
{
    if (s.empty())
        return {};
    return to_ak(s);
}

// The store and its favicon store live here (LibWebView side of the firewall) for the process
// lifetime. The FaviconStore is the in-memory variant; bookmarks persist to a JSON file under the
// profile config directory. The store is created lazily on first bridge use — by then the chrome
// is up and the Application profile exists.
static OwnPtr<WebView::FaviconStore> s_favicon_store;
static OwnPtr<BookmarkStore> s_bookmark_store;

static BookmarkStore& store()
{
    if (!s_bookmark_store) {
        auto path = LexicalPath::join(WebView::Application::profile().paths().config, "Bookmarks.json"sv).string();
        s_favicon_store = WebView::FaviconStore::create();
        s_bookmark_store = make<BookmarkStore>(BookmarkStore::create(path, *s_favicon_store));
    }
    return *s_bookmark_store;
}

static BookmarkNode to_node(BookmarkItem const& item)
{
    BookmarkNode node;
    node.id = to_std(item.id.bytes_as_string_view());
    if (item.is_folder()) {
        node.is_folder = true;
        auto const& folder = item.folder();
        if (folder.title.has_value())
            node.title = to_std(folder.title->bytes_as_string_view());
        for (auto const& child : folder.children)
            node.children.push_back(to_node(child));
    } else {
        auto const& bookmark = item.bookmark();
        auto url = bookmark.url.serialize();
        node.url = to_std(url.bytes_as_string_view());
        node.title = bookmark.title.has_value() ? to_std(bookmark.title->bytes_as_string_view()) : node.url;
        if (bookmark.favicon_hash.has_value()) {
            if (auto favicon_png = store().favicon_png(*bookmark.favicon_hash); favicon_png.has_value()) {
                if (auto encoded = encode_base64(favicon_png->bytes()); !encoded.is_error())
                    node.favicon_base64 = to_std(encoded.value().bytes_as_string_view());
            }
        }
    }
    return node;
}

std::vector<BookmarkNode> get_bookmarks()
{
    std::vector<BookmarkNode> result;
    for (auto const& item : store().root_items())
        result.push_back(to_node(item));
    return result;
}

void toggle_bookmark_for_url(std::string const& url, std::string const& title)
{
    auto parsed = URL::create_with_url_or_path(sv(url));
    if (!parsed.has_value())
        return;
    auto& bookmark_store = store();
    // If this URL is already bookmarked, un-bookmark it; otherwise add a new bookmark. Replaces the
    // removed WebView::Application::toggle_bookmark_for_view() (bookmarks moved into the frontend).
    if (auto existing = bookmark_store.find_bookmark_by_url(*parsed); existing.has_value()) {
        auto id = existing->id;
        bookmark_store.remove_item(id.bytes_as_string_view());
        return;
    }
    bookmark_store.add_bookmark(parsed.release_value(), to_optional_ak(title), {});
}

void remove_bookmark(std::string const& id)
{
    store().remove_item(sv(id));
}

void edit_bookmark(std::string const& id, std::string const& url, std::string const& title)
{
    auto parsed = URL::create_with_url_or_path(sv(url));
    if (!parsed.has_value())
        return;
    store().edit_bookmark(sv(id), parsed.release_value(), to_optional_ak(title), {});
}

void edit_folder(std::string const& id, std::string const& title)
{
    store().edit_folder(sv(id), to_optional_ak(title));
}

void add_bookmarks_to_new_folder(std::string const& folder_title, std::vector<std::pair<std::string, std::string>> const& url_and_titles)
{
    auto& bookmark_store = store();
    auto folder_id = bookmark_store.add_folder(to_optional_ak(folder_title));
    for (auto const& [url, title] : url_and_titles) {
        auto parsed = URL::create_with_url_or_path(sv(url));
        if (!parsed.has_value())
            continue;
        bookmark_store.add_bookmark(parsed.release_value(), to_optional_ak(title), {}, folder_id);
    }
}

void open_bookmark_in_new_tab(std::string const& id)
{
    auto item = store().find_item_by_id(sv(id));
    if (!item.has_value() || !item->is_bookmark())
        return;
    WebView::Application::the().open_url_in_new_tab(item->bookmark().url, Web::HTML::ActivateTab::Yes);
}

void open_bookmark_in_new_window(std::string const& id)
{
    auto item = store().find_item_by_id(sv(id));
    if (!item.has_value() || !item->is_bookmark())
        return;
    WebView::Application::the().open_url_in_new_window(item->bookmark().url, WebView::IsPrivate::No);
}

void open_bookmark_folder_in_new_tabs(std::string const& id)
{
    auto folder = store().find_item_by_id(sv(id));
    if (!folder.has_value() || !folder->is_folder())
        return;

    Vector<URL::URL> urls;
    for (auto const& child : folder->folder().children) {
        if (child.is_bookmark())
            urls.append(child.bookmark().url);
    }
    WebView::Application::the().open_urls_in_new_tabs(urls);
}

// The chrome exposes a simple on/off toggle; upstream's show_bookmarks_bar is now a tri-state
// enum (Always / Never / OnHover / OnNewTabPage) living in the Appearance settings. Map on→Always
// and off→Never; treat anything other than Never as "visible".
bool bookmarks_bar_visible()
{
    return WebView::Application::settings().appearance().show_bookmarks_bar != WebView::ShowBookmarksBar::Never;
}

void set_bookmarks_bar_visible(bool visible)
{
    auto appearance = WebView::Application::settings().appearance();
    appearance.show_bookmarks_bar = visible ? WebView::ShowBookmarksBar::Always : WebView::ShowBookmarksBar::Never;
    WebView::Application::settings().set_appearance(move(appearance));
}

bool menu_bar_visible()
{
    return WebView::Application::settings().appearance().show_menu_bar;
}

void set_menu_bar_visible(bool visible)
{
    auto appearance = WebView::Application::settings().appearance();
    appearance.show_menu_bar = visible;
    WebView::Application::settings().set_appearance(move(appearance));
}

namespace {

// Bridges the store's observer and the Settings observer to the X11-side callbacks. Both
// auto-register in their constructors, so they are created lazily once the store/settings exist.
class BridgeBookmarkObserver final : public BookmarkStoreObserver {
public:
    explicit BridgeBookmarkObserver(BookmarkStore& bookmark_store)
        : BookmarkStoreObserver(bookmark_store)
    {
    }

private:
    virtual void bookmarks_changed() override
    {
        if (s_on_bookmarks_changed)
            s_on_bookmarks_changed();
    }
};

// Bookmarks-bar and menu-bar visibility now both live in the Appearance settings, so a single
// appearance_changed() hook covers both; fan it out to whichever callbacks are registered.
class BridgeSettingsObserver final : public WebView::SettingsObserver {
    virtual void appearance_changed() override
    {
        if (s_on_bookmarks_bar_visibility_changed)
            s_on_bookmarks_bar_visibility_changed();
        if (s_on_menu_bar_visibility_changed)
            s_on_menu_bar_visibility_changed();
    }
};

// Intentionally leaked (raw new, never deleted): these observers must live for the whole process
// and must NOT be destroyed at static-destruction time. Their base dtors call remove_observer() on
// the store/Settings — but by static teardown the Application (and our store) are already gone
// (main() returned), so owning them in an OwnPtr use-after-frees on exit (SIGSEGV). Leaking is
// harmless: the OS reclaims the memory.
static BridgeBookmarkObserver* s_bookmark_observer = nullptr;
static BridgeSettingsObserver* s_settings_observer = nullptr;

}

void set_on_bookmarks_changed(std::function<void()> callback)
{
    s_on_bookmarks_changed = move(callback);
    if (!s_bookmark_observer)
        s_bookmark_observer = new BridgeBookmarkObserver(store());
}

void set_on_bookmarks_bar_visibility_changed(std::function<void()> callback)
{
    s_on_bookmarks_bar_visibility_changed = move(callback);
    if (!s_settings_observer)
        s_settings_observer = new BridgeSettingsObserver;
}

void set_on_menu_bar_visibility_changed(std::function<void()> callback)
{
    s_on_menu_bar_visibility_changed = move(callback);
    if (!s_settings_observer)
        s_settings_observer = new BridgeSettingsObserver;
}

}
