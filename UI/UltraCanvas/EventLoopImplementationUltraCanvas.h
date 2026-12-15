/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/OwnPtr.h>
#include <AK/Platform.h>
#include <AK/ThreadID.h>
#include <AK/Types.h>
#include <LibCore/EventLoopImplementation.h>
#if defined(AK_OS_WINDOWS)
#    include <LibCore/EventLoopImplementationWindows.h>
#else
#    include <LibCore/EventLoopImplementationUnix.h>
#endif

// Forward-declared so this header stays free of the UltraCanvas headers (and the
// <X11/Xlib.h> macros they drag in). The bridge only uses the cross-platform base
// class API (StartTimer/AddFdWatch/PostToUIThread/Run/RunOnce/Exit).
namespace UltraCanvas {
class UltraCanvasApplicationBase;
}

namespace Ladybird {

class EventLoopImplementationUltraCanvas;

// Bridges Ladybird's Core::EventLoop onto the UltraCanvas toolkit's event loop, so
// the single UltraCanvas loop drives both the UI and all of Ladybird's IPC/timers.
// Mirrors the Qt (EventLoopManagerQt) and AppKit (EventLoopManagerMacOS) backends.
class EventLoopManagerUltraCanvas final : public Core::EventLoopManager {
public:
    explicit EventLoopManagerUltraCanvas(UltraCanvas::UltraCanvasApplicationBase&);
    virtual ~EventLoopManagerUltraCanvas() override;

    virtual NonnullOwnPtr<Core::EventLoopImplementation> make_implementation() override;

    virtual intptr_t register_timer(Core::EventReceiver&, AK::Duration interval, bool should_reload) override;
    virtual void unregister_timer(intptr_t timer_id) override;

    virtual void register_notifier(Core::Notifier&) override;
    virtual void unregister_notifier(Core::Notifier&) override;

    virtual void did_post_event() override;

    virtual int register_signal(int signal_number, Function<void(int)> handler) override;
    virtual void unregister_signal(int handler_id) override;

#if defined(AK_OS_WINDOWS)
    // Monitors a spawned child process (WebContent, etc.) for exit. Only used on Windows, exactly
    // like EventLoopManagerQt (on Unix the base class default is never reached for this backend).
    virtual ErrorOr<void> register_process(Core::Process const&, ESCAPING Function<void(pid_t, Optional<int> exit_code)> exit_handler) override;
    virtual void unregister_process(pid_t) override;

    // Services the UI thread's notifiers and processes, which LibCore's Windows event loop holds
    // (see m_platform_loop), without waiting.
    void pump_platform_loop();
#endif

    UltraCanvas::UltraCanvasApplicationBase& app() { return m_app; }

private:
    UltraCanvas::UltraCanvasApplicationBase& m_app;

    // Maps each Core::Notifier to the UltraCanvas fd-watch id backing it, so
    // unregister_notifier can tear down the right watch. FdWatchId is u64.
    HashMap<Core::Notifier*, u64> m_notifier_watch_ids;

    // The single UltraCanvas/X11 app loop can only run on its own thread. Other threads that
    // spin a Core::EventLoop (e.g. LibWebView's FontServiceHost worker) must not drive m_app,
    // or they would service another thread's IPC connections and trip Connection's
    // owner-thread VERIFY. Route those threads to LibCore's own manager for the platform so each
    // loop services only its own thread's timers/notifiers (the Qt backend is likewise
    // per-thread). Only the thread that constructed this manager (the UI thread) uses the
    // UltraCanvas path.
    Core::EventLoopManagerPlatform m_fallback_manager;
    AK::ThreadID m_main_thread_id { AK::ThreadID::current() };
    bool on_main_thread() const { return AK::ThreadID::current() == m_main_thread_id; }

#if defined(AK_OS_WINDOWS)
    // On Windows a notifier watches a socket, a pipe or a waitable object, and UltraCanvas can
    // watch only sockets (its fd-watches are a Winsock select()). So the UI thread's notifiers and
    // processes are registered with LibCore's Windows manager like a worker thread's, which queues
    // their events on the thread's I/O completion port, and the UltraCanvas loop pumps a LibCore
    // loop of the UI thread without waiting: from a repeating timer, as UltraCanvas polls its own
    // fd-watches on Windows, and from each nested pump.
    void start_platform_polling();
    OwnPtr<Core::EventLoopImplementation> m_platform_loop;
    bool m_platform_polling { false };
#endif
};

class EventLoopImplementationUltraCanvas final : public Core::EventLoopImplementation {
public:
    static NonnullOwnPtr<EventLoopImplementationUltraCanvas> create(EventLoopManagerUltraCanvas& manager)
    {
        return adopt_own(*new EventLoopImplementationUltraCanvas(manager));
    }

    virtual ~EventLoopImplementationUltraCanvas() override;

    virtual int exec() override;
    virtual size_t pump(PumpMode) override;
    virtual void quit(int) override;
    virtual void wake() override;
    virtual bool was_exit_requested() const override;

    // Called on the main event loop's implementation (see Application::
    // create_platform_event_loop) so exec() drives the real UltraCanvas Run(),
    // while nested Core::EventLoops pump one iteration at a time.
    void set_main_loop() { m_main_loop = true; }

private:
    explicit EventLoopImplementationUltraCanvas(EventLoopManagerUltraCanvas&);

    EventLoopManagerUltraCanvas& m_manager;
    bool m_main_loop { false };
    bool m_exit_requested { false };
    int m_exit_code { 0 };
};

}
