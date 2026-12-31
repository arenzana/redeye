// The GNOME part of Redeye. GNOME Shell tells no program which windows are open, and lets none place its
// own; this answers those two questions for Redeye and for nothing else. What that can and cannot
// promise is in docs/GNOME-EXTENSION.md.
//
//   Windows(titles) -> JSON   the windows now, the pointer, the displays; titles only when asked for
//   Place(title, x, y) -> ok  the caller's own window of that title goes there, above the others and
//                             without the keyboard, now or when it appears
//
// Rules for changes here: no method that runs what it is given, none that takes a picture, none that
// does anything to a window of another process. Raise PROTOCOL (here and in
// platform/linux/shell_linux.c) with every change that an older or newer Redeye would misread, and with
// every security fix.
import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Meta from 'gi://Meta';
import Shell from 'gi://Shell';

import * as Config from 'resource:///org/gnome/shell/misc/config.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';

const PROTOCOL = 1;
const NAME = 'org.arenzana.Redeye.Shell';
const PATH = '/org/arenzana/Redeye/Shell';
const IFACE = `<node><interface name="${NAME}">
  <method name="Windows"><arg type="b" direction="in" name="titles"/><arg type="s" direction="out" name="json"/></method>
  <method name="Place">
    <arg type="s" direction="in" name="title"/><arg type="i" direction="in" name="x"/><arg type="i" direction="in" name="y"/>
    <arg type="b" direction="out" name="ok"/>
  </method>
</interface></node>`;
// Places one process may have asked for at a time.
const MOST_PLACES = 256;

const ORDINARY = [Meta.WindowType.NORMAL, Meta.WindowType.DIALOG, Meta.WindowType.MODAL_DIALOG, Meta.WindowType.UTILITY];

/** What tells one file from another, whatever it is called and wherever it is mounted. */
function fileInfo(path) {
    return new Promise((resolve, reject) => {
        const file = Gio.File.new_for_path(path);
        file.query_info_async('standard::type,unix::device,unix::inode,unix::uid,unix::mode',
            Gio.FileQueryInfoFlags.NONE, GLib.PRIORITY_DEFAULT, null, (f, res) => {
                try {
                    const i = f.query_info_finish(res);
                    resolve({
                        regular: i.get_file_type() === Gio.FileType.REGULAR,
                        device: i.get_attribute_uint32('unix::device'),
                        inode: i.get_attribute_as_string('unix::inode'),
                        uid: i.get_attribute_uint32('unix::uid'),
                        mode: i.get_attribute_uint32('unix::mode'),
                    });
                } catch (e) {
                    reject(e);
                }
            });
    });
}

export default class RedeyeExtension extends Extension {
    enable() {
        this._on = {};             // this run of the extension: what outlives it does nothing
        this._places = new Map();  // sender -> {pid, watch, spots: Map(title -> {x, y})}
        this._placed = new Set();  // Redeye's own windows that were put somewhere
        this._coming = new Map();  // GNOME 46: new window -> timeout (_yield)
        // Counts everything that can change what is where on the screen. Redeye asks before and after it
        // takes a picture: the same number means that this list belongs to that picture.
        this._serial = GLib.get_monotonic_time();
        this._changed = 0;
        this._bump();

        const bump = () => this._bump();
        global.display.connectObject(
            'window-created', (_d, w) => { this._yield(w); this._watch(w); this._bump(); },
            'restacked', bump,
            'in-fullscreen-changed', bump,
            'notify::focus-window', () => this._keepFocus(), this);
        global.workspace_manager.connectObject('active-workspace-changed', bump, 'workspace-switched', bump, this);
        Main.layoutManager.connectObject('monitors-changed', bump, this);
        Main.overview.connectObject('showing', bump, 'hiding', bump, 'hidden', bump, this);
        this._windows().forEach(w => this._watch(w));

        // Which file Redeye is: written beside this one when it was installed.
        this._program = null;
        try {
            const [, text] = this.dir.get_child('program').load_contents(null);
            const path = new TextDecoder().decode(text).trim();
            if (path.startsWith('/'))
                this._program = path;
        } catch (e) {
            console.warn(`Redeye: not known where the program is: ${e.message}`);
        }
        this._open(this._on);
    }

    disable() {
        this._on = null;
        for (const p of this._places.values())
            Gio.bus_unwatch_name(p.watch);
        this._places = null;
        global.display.disconnectObject(this);
        global.workspace_manager.disconnectObject(this);
        Main.layoutManager.disconnectObject(this);
        Main.overview.disconnectObject(this);
        this._windows().forEach(w => w.disconnectObject(this));
        this._placed = null;
        for (const t of this._coming.values())
            GLib.source_remove(t);
        this._coming = null;
        this._impl?.unexport();
        this._impl = null;
        if (this._owner)
            Gio.bus_unown_name(this._owner);
        this._owner = 0;
        this._bus?.close(null, null);
        this._bus = null;
    }

    // -----------------------------------------------------------------------------------------
    // The bus. A connection of its own: GNOME Shell's holds names that sandboxed apps may talk to (the
    // tray, notifications), and with those they would reach whatever else is on it.

    _open(on) {
        const address = Gio.dbus_address_get_for_bus_sync(Gio.BusType.SESSION, null);
        const flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION;
        Gio.DBusConnection.new_for_address(address, flags, null, null, (_o, res) => {
            let bus;
            try {
                bus = Gio.DBusConnection.new_for_address_finish(res);
            } catch (e) {
                console.warn(`Redeye: no connection to the session bus: ${e.message}`);
                return;
            }
            if (this._on !== on) {
                bus.close(null, null);
                return;
            }
            this._bus = bus;
            this._impl = Gio.DBusExportedObject.wrapJSObject(IFACE, this);
            this._impl.export(bus, PATH);
            this._owner = Gio.bus_own_name_on_connection(bus, NAME, Gio.BusNameOwnerFlags.NONE, null, null);
        });
    }

    /**
     * The process id of whoever sent this, when that process runs the Redeye that was installed with
     * this extension; throws otherwise. Asked for every call: a process can become another program.
     */
    async _caller(sender) {
        const on = this._on;
        if (!this._program)
            throw new Error('the program is not known');
        const pid = await new Promise((resolve, reject) => {
            this._bus.call('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'GetConnectionUnixProcessID',
                new GLib.Variant('(s)', [sender]), new GLib.VariantType('(u)'), Gio.DBusCallFlags.NONE, 2000, null, (b, res) => {
                    try {
                        resolve(b.call_finish(res).deepUnpack()[0]);
                    } catch (e) {
                        reject(e);
                    }
                });
        });
        // By the file itself, not its name: a program can mount itself over a name of its choice.
        const [theirs, ours] = await Promise.all([fileInfo(`/proc/${pid}/exe`), fileInfo(this._program)]);
        const system = this._program.startsWith('/usr/');
        if (!ours.regular || ours.mode & 0o022 || (system && ours.uid !== 0))
            throw new Error('others can change the program');
        if (theirs.device !== ours.device || theirs.inode !== ours.inode)
            throw new Error('not Redeye');
        if (!on || this._on !== on)
            throw new Error('turned off');
        return pid;
    }

    async _answer(invocation, type, work) {
        let pid;
        try {
            pid = await this._caller(invocation.get_sender());
        } catch (e) {
            invocation.return_error_literal(Gio.DBusError, Gio.DBusError.ACCESS_DENIED, 'Only Redeye may ask this');
            console.debug(`Redeye: refused a caller: ${e.message}`);
            return;
        }
        try {
            invocation.return_value(new GLib.Variant(type, [work(pid)]));
        } catch (e) {
            invocation.return_error_literal(Gio.DBusError, Gio.DBusError.FAILED, 'Failed');
            console.warn(`Redeye: ${e.message}\n${e.stack}`);
        }
    }

    WindowsAsync([titles], invocation) {
        this._answer(invocation, '(s)', () => JSON.stringify(this._state(titles)));
    }

    PlaceAsync([title, x, y], invocation) {
        const sender = invocation.get_sender();
        this._answer(invocation, '(b)', pid => this._place(sender, pid, title, x, y));
    }

    // -----------------------------------------------------------------------------------------
    // What is on the screen

    _windows() {
        return global.get_window_actors().map(a => a.meta_window).filter(w => w);
    }

    _bump() {
        this._serial++;
        this._changed = GLib.get_monotonic_time();
    }

    _watch(w) {
        const bump = () => this._bump();
        w.connectObject(
            'position-changed', bump, 'size-changed', bump, 'workspace-changed', bump,
            'shown', () => { this._came(w); bump(); },
            'notify::minimized', bump, 'notify::wm-class', bump, 'notify::gtk-application-id', bump,
            'notify::title', () => this._settle(w),
            'unmanaging', () => {
                this._placed.delete(w);
                this._came(w);
                w.disconnectObject(this);
                this._bump();
            }, this);
        this._settle(w);
    }

    /** Everything that says which app a window belongs to, the most telling first. */
    _names(w) {
        const out = [];
        const add = v => {
            if (v && !v.startsWith('window:') && !out.includes(v))
                out.push(v);
        };
        const tracker = Shell.WindowTracker.get_default();
        // A menu or dialog belongs to the app of the window it hangs on.
        const seen = new Set();
        for (let at = w; at && !seen.has(at); at = at.get_transient_for()) {
            seen.add(at);
            const app = tracker.get_window_app(at);
            add(app?.get_id()?.replace(/\.desktop$/, ''));
            add(at.get_sandboxed_app_id());
            add(at.get_gtk_application_id());
            add(at.get_wm_class());
            add(at.get_wm_class_instance());
            add(app?.get_name());
        }
        return out;
    }

    /** The window actors that something else on the screen shows a second time (the overview, Alt+Tab). */
    _cloned(actors) {
        const found = new Set();
        const look = actor => {
            if (!actor.visible)
                return;
            if (actor instanceof Clutter.Clone && actor.mapped && actor.source) {
                for (const a of actors) {
                    if (!found.has(a) && (a === actor.source || a.contains(actor.source) || actor.source.contains(a)))
                        found.add(a);
                }
            }
            for (let c = actor.get_first_child(); c; c = c.get_next_sibling())
                look(c);
        };
        look(global.stage);
        return found;
    }

    /**
     * Where a window is drawn: [rectangle, whether it stays there]. It does not while it slides or grows.
     * GNOME's own rectangle leaves out the shadow and is the one to go by, unless the app draws somewhere
     * else: beyond its window, or in twice the size, which GNOME 46 does not notice on a second display.
     */
    _drawn(actor, w) {
        const near = (a, b) => Math.abs(a - b) <= 2;
        const r = w.get_buffer_rect(), [x, y] = actor.get_transformed_position(), [width, height] = actor.get_transformed_size();
        const stays = near(x, r.x) && near(y, r.y) && near(width, actor.width) && near(height, actor.height);
        let left = Infinity, top = Infinity, right = -Infinity, bottom = -Infinity;
        const look = a => {
            if (!a.visible)
                return;
            const first = a.get_first_child();
            if (!first && a !== actor && a.width > 0 && a.height > 0) {
                const e = a.get_transformed_extents();
                left = Math.min(left, e.origin.x);
                top = Math.min(top, e.origin.y);
                right = Math.max(right, e.origin.x + e.size.width);
                bottom = Math.max(bottom, e.origin.y + e.size.height);
            }
            for (let c = first; c; c = c.get_next_sibling())
                look(c);
        };
        look(actor);
        const f = w.get_frame_rect();
        // One that was opened in the overview has no place of its own yet: that is no number at all.
        const known = [left, top, right, bottom].every(v => Number.isFinite(v));
        const as = !known || (left >= r.x - 2 && top >= r.y - 2 && right <= r.x + r.width + 2 && bottom <= r.y + r.height + 2)
            ? f : {x: Math.floor(left), y: Math.floor(top), width: Math.ceil(right - left), height: Math.ceil(bottom - top)};
        return [as, stays && (known || left > right)];
    }

    _state(titles) {
        const actors = global.get_window_actors().filter(a => a.meta_window);
        const cloned = this._cloned(actors);
        const windows = [];
        // The list goes from the bottom up; the answer from the front back.
        for (const a of actors.toReversed()) {
            const w = a.meta_window;
            // Redeye's own previews and panels are not windows a person would name.
            if ((!a.mapped && !cloned.has(a)) || this._placed.has(w))
                continue;
            const [r, stays] = this._drawn(a, w), names = this._names(w);
            // An app that does not say who it is may be known by another window of the same process.
            if (names.length === 0) {
                const pid = w.get_pid();
                for (const o of actors) {
                    if (pid > 0 && o !== a && o.meta_window.get_pid() === pid)
                        names.push(...this._names(o.meta_window));
                }
            }
            const one = {
                id: w.get_id(), apps: names, popup: !ORDINARY.includes(w.get_window_type()),
                astray: cloned.has(a) || !stays, x: r.x, y: r.y, w: r.width, h: r.height,
            };
            if (titles)
                one.title = w.get_title() ?? '';
            windows.push(one);
        }
        const [x, y] = global.get_pointer();
        const monitors = Main.layoutManager.monitors.map((m, i) => {
            const k = Main.layoutManager.getWorkAreaForMonitor(i);
            return {x: m.x, y: m.y, w: m.width, h: m.height, work: {x: k.x, y: k.y, w: k.width, h: k.height}};
        });
        return {
            protocol: PROTOCOL, version: this.metadata['version-name'] ?? '', serial: this._serial,
            quiet: Math.floor((GLib.get_monotonic_time() - this._changed) / 1000),
            // GNOME's own screenshot screen and its fade between looks are pictures of the windows.
            pictures: !!(Main.screenshotUI?.visible || Main.layoutManager.screenTransition?.visible),
            cursor: {x, y}, monitors, windows,
        };
    }

    // -----------------------------------------------------------------------------------------
    // Redeye's own windows

    _place(sender, pid, title, x, y) {
        let p = this._places.get(sender);
        if (!p) {
            const watch = Gio.bus_watch_name_on_connection(this._bus, sender, Gio.BusNameWatcherFlags.NONE, null, () => {
                Gio.bus_unwatch_name(watch);
                this._places?.delete(sender);
            });
            p = {pid, watch, spots: new Map()};
            this._places.set(sender, p);
        }
        if (!title || p.pid !== pid || (!p.spots.has(title) && p.spots.size >= MOST_PLACES))
            return false;
        p.spots.set(title, {x, y});
        this._windows().forEach(w => this._settle(w));
        return true;
    }

    /** Puts a window where its own process asked for, if it did. */
    _settle(w) {
        const pid = w.get_pid(), title = w.get_title();
        if (pid <= 0 || !title)
            return;
        for (const p of this._places.values()) {
            const spot = p.pid === pid ? p.spots.get(title) : null;
            if (!spot)
                continue;
            if (!this._placed.has(w)) {
                this._placed.add(w);
                // A dock is never given the keyboard, not even by a click. GNOME before 49 lets nobody
                // say so: there it goes straight back (_keepFocus).
                w.set_type?.(Meta.WindowType.DOCK);
                w.make_above();
                w.stick();
                // It has no size yet, and GNOME picks a place of its own as it comes up.
                // In front of those that were there: an agent's request comes over older previews.
                w.connectObject('shown', () => { this._settle(w); w.raise(); }, this);
            }
            const r = w.get_frame_rect();
            if (r.x !== spot.x || r.y !== spot.y)
                w.move_frame(true, spot.x, spot.y);
            return;
        }
    }

    /**
     * GNOME 46 gives a new window no keyboard when one that is kept above covers a part of it: for as long
     * as one is coming up, ours are ordinary windows.
     */
    _yield(w) {
        if (parseInt(Config.PACKAGE_VERSION) > 47 || this._placed.size === 0)
            return;
        this._placed.forEach(p => p.unmake_above());
        this._coming.set(w, GLib.timeout_add(GLib.PRIORITY_DEFAULT, 1000, () => {
            this._coming.set(w, 0);
            this._came(w);
            return GLib.SOURCE_REMOVE;
        }));
    }

    _came(w) {
        if (!this._coming.has(w))
            return;
        const t = this._coming.get(w);
        if (t)
            GLib.source_remove(t);
        this._coming.delete(w);
        if (this._coming.size === 0)
            this._placed.forEach(p => p.make_above());
    }

    /** GNOME before 49 gives a placed window the keyboard: back to the window that had it last. */
    _keepFocus() {
        const now = global.display.focus_window;
        if (!now || !this._placed.has(now))
            return;
        const back = global.display.get_tab_list(Meta.TabList.NORMAL_ALL, global.workspace_manager.get_active_workspace())
            .find(w => !this._placed.has(w) && !w.minimized);
        back?.focus(global.get_current_time());
    }
}
