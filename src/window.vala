[DBus (name = "net.hadess.SensorProxy")]
interface CameraPpp.SensorProxy : DBusProxy {
	public abstract string accelerometer_orientation { owned get; }
	public abstract async void claim_accelerometer () throws Error;
}

[DBus (name = "org.sigxcpu.Feedback")]
interface CameraPpp.Feedback : DBusProxy {
	public abstract async uint32 trigger_feedback (string app, string event, HashTable<string, Variant> hints, int timeout) throws Error;
}

[DBus (name = "org.gnome.ScreenSaver")]
interface CameraPpp.ScreenSaver : DBusProxy {
	public abstract async void set_active (bool active) throws Error;
}

public class CameraPpp.Window : Adw.ApplicationWindow {
	private const int VIDEO = 0;
	private const int PHOTO = 1;
	private const string TORCH = "/sys/class/leds/white:flash/brightness";
	private const string[] MODES = { "Видео", "Фото", "Ночь", "Штатив", "Звёзды" };
	/* long shots speak the same way everywhere: what to expect when the mode is chosen, what to do while it lasts */
	private const string[] ABOUT = { "", "", "Ночь: 2–3 с, держите ровно", "Штатив: 3–4 с на опоре", "Звёзды: около минуты на опоре" };
	private const string[] HINTS = { "", "Темно, держите ровно", "Держите ровно", "Не трогайте телефон", "Не трогайте телефон" };
	/* the film ignores zoom until video.c narrows its window: see docs/ux-research.md */
	private const bool VIDEO_ZOOM = false;

	private Ppp.Camera? camera;
	private Settings settings = new Settings ();
	private Viewfinder view;
	private Gtk.AspectFrame frame;
	private Gtk.Box page;
	private Gtk.Box tools;
	private Gtk.Box modes;
	private Gtk.ToggleButton[] mode_buttons = {};
	private Dial zoom;
	private Dial bright;
	private Gtk.Button ev_button;
	private Gtk.Box held;
	private Turn[] turns = {};
	private int sideways;
	private uint sideways_soon;
	private string long_text = "";
	private bool exposing;
	private int64 exposed_from;
	private uint hint_gone;
	private bool key_down;
	private int forced = -1;
	private Gtk.CenterBox controls;
	private Gtk.Stack stack;
	private Adw.StatusPage problem;
	private Adw.ToastOverlay toasts;
	private Gtk.Button shutter;
	private Gtk.DrawingArea shutter_ring;
	private Gtk.ToggleButton torch;
	private Gtk.Button timer;
	private Gtk.Label details;
	private Gtk.Label hint;
	private Gtk.Button last;
	private Adw.Avatar thumb;
	private Gtk.DrawingArea busy;
	private string? last_path;
	private SensorProxy? sensor;
	private Feedback? feedback;
	private int mode = PHOTO;
	private int slow_shots;
	private uint slow_awake;
	private bool front;
	private Gtk.Button flip;
	private uint seen;
	private uint tick;
	private uint count_source;
	private bool landscape;
	private uint awake;

	/* Gallery-PPP opens a picture in a few hundredths of a second; without it, whatever the system has for the file */
	private void show_file (string path) {
		string gallery = Environment.find_program_in_path ("gallery-ppp") ?? Path.build_filename (Environment.get_home_dir (), ".local", "bin", "gallery-ppp");
		if (FileUtils.test (gallery, FileTest.IS_EXECUTABLE)) {
			try {
				Process.spawn_async (null, { gallery, path }, null, 0, null, null);
				return;
			} catch (SpawnError e) {
				warning ("gallery: %s", e.message);
			}
		}
		new Gtk.FileLauncher (File.new_for_path (path)).launch.begin (this, null);
	}

	public Window (Gtk.Application app) {
		Object (application: app, title: "Camera-PPP", default_width: 360, default_height: 720);
		add_css_class ("camera");
		build ();
		add_actions ();

		/* the camera heats the phone and blocks other apps: hold it only while visible */
		notify["suspended"].connect (() => {
			if (suspended)
				stop ();
			else
				start ();
		});
		close_request.connect (() => {
			stop ();
			var host = application; /* the window is gone when the queue is done */
			host.hold ();
			Timeout.add (250, () => {
				if (Ppp.pending () > 0)
					return Source.CONTINUE;
				host.release ();
				return Source.REMOVE;
			});
			return false;
		});
		map.connect (start);
		connect_services.begin ();
		find_last.begin ();
	}

	private void build () {
		view = new Viewfinder (settings);
		view.swiped.connect ((d) => select_mode ((mode + d).clamp (0, MODES.length - 1)));
		view.zoomed.connect ((z, by_pinch) => {
			zoom.value = z;
			if (by_pinch)
				zoom.reveal ();
		});
		view.tapped_twice.connect (() => {
			if (!zoom.visible)
				return;
			buzz ();
			zoom.go (view.get_zoom () < 1.5 ? 2 : 1);
		});
		view.notify["ev"].connect (show_ev);
		view.notify["locked"].connect (() => {
			held.visible = view.locked;
			if (view.locked)
				buzz ();
		});
		view.broken.connect ((text) => {
			stop ();
			fail (text);
		});

		/* notes at the top of the picture: none of them takes a touch */
		details = new Gtk.Label ("") { halign = CENTER };
		details.add_css_class ("details");
		settings.bind_property ("details", details, "visible", SYNC_CREATE);
		held = new Gtk.Box (HORIZONTAL, 6) { halign = CENTER, visible = false };
		held.add_css_class ("held");
		held.append (new Gtk.Image.from_icon_name ("changes-prevent-symbolic"));
		held.append (new Gtk.Label ("Фокус и экспозиция"));
		hint = new Gtk.Label ("") { halign = CENTER, visible = false };
		hint.add_css_class ("hint");
		var notes = new Gtk.Box (VERTICAL, 6) { halign = CENTER, valign = START, margin_top = 10, can_target = false };
		notes.append (details);
		notes.append (held);
		notes.append (hint);

		zoom = new Dial (1, 8, true, { 1, 2, 4, 8 }, 3, (z) => {
			return (Math.fabs (z - Math.round (z)) < 0.05 ? "%.0f×".printf (z) : "%.1f×".printf (z)).replace (".", ",");
		});
		zoom.moved.connect ((z) => view.set_zoom (z));
		zoom.click.connect (buzz);
		bright = new Dial (-2, 2, false, { -2, -1, 0, 1, 2 }, 0, stops_text);
		bright.moved.connect ((e) => view.set_stops (e));
		bright.click.connect (buzz);
		bright.notify["open"].connect (show_dials);

		var layers = new Gtk.Overlay () { child = view };
		layers.add_overlay (notes);
		layers.add_overlay (zoom);
		layers.add_overlay (bright);
		frame = new Gtk.AspectFrame (0.5f, 0.5f, 3f / 4f, false) { child = layers };

		problem = new Adw.StatusPage () { icon_name = "camera-disabled-symbolic", title = "Камера недоступна" };
		problem.add_css_class ("compact");
		var retry = new Gtk.Button.with_label ("Повторить") { halign = CENTER };
		retry.add_css_class ("pill");
		retry.clicked.connect (start);
		problem.child = retry;
		stack = new Gtk.Stack () { vexpand = true, hexpand = true };
		stack.add_named (frame, "view");
		stack.add_named (problem, "problem");

		/* what is changed between shots, one tap away; the rest lives in the settings */
		torch = new Gtk.ToggleButton () { tooltip_text = "Подсветка" };
		glyph (torch, "ppp-flash-symbolic");
		torch.toggled.connect (() => light (torch.active));
		timer = new Gtk.Button () { tooltip_text = "Таймер" };
		timer.clicked.connect (() => settings.timer = (settings.timer + 1) % 3);
		settings.notify["timer"].connect (show_timer);
		show_timer ();
		ev_button = new Gtk.Button () { tooltip_text = "Яркость" };
		ev_button.clicked.connect (() => {
			if (!bright.open) {
				bright.reveal ();
				return;
			}
			/* a second tap: back to the camera's own choice */
			view.set_stops (0);
			bright.close ();
		});
		show_ev ();
		var grid = new Gtk.ToggleButton () { tooltip_text = "Сетка" };
		glyph (grid, "view-grid-symbolic");
		settings.bind_property ("grid", grid, "active", BIDIRECTIONAL | SYNC_CREATE);
		var menu = new Gtk.Button () { tooltip_text = "Настройки" };
		glyph (menu, "emblem-system-symbolic");
		menu.clicked.connect (open_settings);
		tools = new Gtk.Box (HORIZONTAL, 0) { homogeneous = true };
		tools.add_css_class ("tools");
		foreach (var b in new Gtk.Button[] { torch, timer, ev_button, grid, menu }) {
			b.halign = b.valign = CENTER;
			tools.append (b);
		}

		modes = new Gtk.Box (HORIZONTAL, 0) { halign = CENTER, valign = CENTER };
		modes.add_css_class ("modes");
		for (int i = 0; i < MODES.length; i++) {
			var n = i;
			var b = new Gtk.ToggleButton.with_label (MODES[i]);
			b.child.valign = CENTER;
			b.clicked.connect (() => select_mode (n));
			mode_buttons += b;
			modes.append (b);
		}

		shutter = new Gtk.Button () { halign = CENTER, valign = CENTER, tooltip_text = "Снять" };
		shutter.add_css_class ("shutter");
		shutter.update_property (Gtk.AccessibleProperty.LABEL, "Снять", -1);
		shutter.clicked.connect (press);
		shutter_ring = new Gtk.DrawingArea () { can_target = false };
		shutter_ring.set_draw_func (draw_shutter);
		var shutter_box = new Gtk.Overlay () { child = shutter, halign = CENTER, valign = CENTER, width_request = 84, height_request = 84 };
		shutter_box.add_overlay (shutter_ring);

		thumb = new Adw.Avatar (54, null, false) { icon_name = "image-x-generic-symbolic" };
		var thumb_turn = new Turn (thumb);
		turns += thumb_turn;
		last = new Gtk.Button () { child = thumb_turn, halign = CENTER, valign = CENTER, sensitive = false, tooltip_text = "Открыть последний снимок" };
		last.add_css_class ("thumb");
		last.clicked.connect (() => {
			if (last_path != null)
				show_file (last_path);
		});
		busy = new Gtk.DrawingArea () { can_target = false };
		busy.set_draw_func (draw_busy);
		var last_box = new Gtk.Overlay () { child = last, halign = CENTER, valign = CENTER, width_request = 64, height_request = 64 };
		last_box.add_overlay (busy);

		flip = new Gtk.Button () { halign = CENTER, valign = CENTER, width_request = 54, height_request = 54, tooltip_text = "Другая камера" };
		glyph (flip, "camera-switch-symbolic");
		flip.add_css_class ("round");
		flip.clicked.connect (() => {
			front = !front;
			buzz ();
			restart ();
		});
		var flip_box = new Adw.Bin () { child = flip, halign = CENTER, valign = CENTER, width_request = 64, height_request = 64 };

		controls = new Gtk.CenterBox () { start_widget = last_box, center_widget = shutter_box, end_widget = flip_box };
		controls.add_css_class ("controls");

		page = new Gtk.Box (VERTICAL, 0);
		page.append (tools);
		page.append (stack);
		page.append (modes);
		page.append (controls);
		toasts = new Adw.ToastOverlay () { child = page };
		content = toasts;
		mode_buttons[mode].active = true;
		place_dials ();

		/* volume keys: see grab_keys */
		var keys = new Gtk.EventControllerKey () { propagation_phase = CAPTURE };
		keys.key_pressed.connect ((val) => {
			var volume = val == Gdk.Key.AudioRaiseVolume || val == Gdk.Key.AudioLowerVolume;
			if (!settings.volume_keys || !(volume || val == Gdk.Key.PowerOff))
				return false;
			if (!key_down && volume)
				press ();
			if (!key_down && !volume)
				blank.begin ();
			key_down = true; /* a held key repeats: one shot a press */
			return true;
		});
		keys.key_released.connect (() => {
			key_down = false;
		});
		((Gtk.Widget) this).add_controller (keys);
		notify["is-active"].connect (grab_keys);
		settings.notify["volume-keys"].connect (grab_keys);
	}

	/* an icon or a few letters on a button, turned upright with the phone */
	private void glyph (Gtk.Button b, string? icon, string? text = null) {
		var t = b.child as Turn;
		var letters = t != null ? t.child as Gtk.Label : null;
		if (icon == null && letters != null) {
			letters.label = text; /* brightness follows the finger: no new widget for every step */
			return;
		}
		var w = icon != null ? (Gtk.Widget) new Gtk.Image.from_icon_name (icon) : new Gtk.Label (text);
		if (t != null) {
			t.child = w;
			return;
		}
		t = new Turn (w) { angle = sideways };
		turns += t;
		b.child = t;
	}

	private static string stops_text (double e) {
		return Math.fabs (e) < 0.05 ? "0" : "%+.1f".printf (e).replace (".", ",").replace ("-", "−").replace (",0", "");
	}

	private void add_actions () {
		var a = new SimpleAction ("shoot", null);
		a.activate.connect (press);
		add_action (a);
		a = new SimpleAction ("focus-at", new VariantType ("(dd)"));
		a.activate.connect ((v) => {
			double x, y;
			v.get ("(dd)", out x, out y);
			view.focus_at (x * view.get_width (), y * view.get_height ());
		});
		add_action (a);
		a = new SimpleAction ("mode", VariantType.INT32);
		a.activate.connect ((v) => select_mode (v.get_int32 ().clamp (0, MODES.length - 1)));
		add_action (a);
		a = new SimpleAction ("zoom", VariantType.DOUBLE);
		a.activate.connect ((v) => view.set_zoom (v.get_double ()));
		add_action (a);
		/* for tests: throw the lens out of focus */
		a = new SimpleAction ("lens", VariantType.INT32);
		a.activate.connect ((v) => {
			if (camera != null)
				camera.move_lens (v.get_int32 ());
		});
		add_action (a);
		a = new SimpleAction ("steadiness", VariantType.INT32);
		a.activate.connect ((v) => {
			settings.steadiness = v.get_int32 ().clamp (0, 2);
			steady ();
		});
		add_action (a);
		a = new SimpleAction ("flip", null);
		a.activate.connect (() => flip.clicked ());
		add_action (a);
		a = new SimpleAction ("settings", null);
		a.activate.connect (open_settings);
		add_action (a);
		add_action (new PropertyAction ("raw", settings, "raw"));
		add_action (new PropertyAction ("details", settings, "details"));
		add_action (new PropertyAction ("grid", settings, "grid"));
		/* the same things a finger can do, for tools/act.sh */
		add_action (new PropertyAction ("volume-keys", settings, "volume-keys"));
		add_action (new PropertyAction ("timer", settings, "timer"));
		add_action (new PropertyAction ("torch", torch, "active"));
		a = new SimpleAction ("ev", VariantType.DOUBLE);
		a.activate.connect ((v) => view.set_stops (v.get_double ()));
		add_action (a);
		/* 0 closes the rulers, 1 opens the zoom ruler, 2 the brightness ruler */
		a = new SimpleAction ("ruler", VariantType.INT32);
		a.activate.connect ((v) => {
			zoom.close ();
			bright.close ();
			if (v.get_int32 () == 1)
				zoom.reveal ();
			if (v.get_int32 () == 2)
				bright.reveal ();
		});
		add_action (a);
		a = new SimpleAction ("lock-at", new VariantType ("(dd)"));
		a.activate.connect ((v) => {
			double x, y;
			v.get ("(dd)", out x, out y);
			view.hold_at (x * view.get_width (), y * view.get_height ());
		});
		add_action (a);
		a = new SimpleAction ("unlock", null);
		a.activate.connect (() => view.let_go ());
		add_action (a);
		/* letters and icons turned by so many degrees, as with the phone on its side and the screen not rotated; -1: follow the sensor again */
		a = new SimpleAction ("turn", VariantType.INT32);
		a.activate.connect ((v) => {
			forced = v.get_int32 ();
			upright ();
		});
		add_action (a);
	}

	private async void connect_services () {
		try {
			feedback = yield Bus.get_proxy (BusType.SESSION, "org.sigxcpu.Feedback", "/org/sigxcpu/Feedback");
		} catch (Error e) {
			message ("no haptics: %s", e.message);
		}
		try {
			sensor = yield Bus.get_proxy (BusType.SYSTEM, "net.hadess.SensorProxy", "/net/hadess/SensorProxy");
			yield sensor.claim_accelerometer ();
			sensor.g_properties_changed.connect (() => {
				/* the shell may be about to rotate the screen itself: wait and see */
				if (sideways_soon == 0)
					sideways_soon = Timeout.add (600, () => {
						sideways_soon = 0;
						upright ();
						return Source.REMOVE;
					});
			});
		} catch (Error e) {
			message ("no orientation sensor: %s", e.message);
		}
	}

	private void buzz () {
		if (feedback != null)
			feedback.trigger_feedback.begin (application.application_id, "button-pressed", new HashTable<string, Variant> (str_hash, str_equal), -1);
	}

	/* The shell takes the volume keys before any app sees them (phoc gives subscribed keys to phosh
	 * first). An app gets them only while it asks the compositor to hold back its shortcuts; then the
	 * power key comes here as well, so it is passed on by hand. Off unless chosen in the settings. */
	private void grab_keys () {
		var top = get_surface () as Gdk.Toplevel;
		if (top == null)
			return;
		if (settings.volume_keys && is_active)
			top.inhibit_system_shortcuts (null);
		else
			top.restore_system_shortcuts ();
	}

	private async void blank () {
		try {
			ScreenSaver saver = yield Bus.get_proxy (BusType.SESSION, "org.gnome.ScreenSaver", "/org/gnome/ScreenSaver");
			yield saver.set_active (true);
		} catch (Error e) {
			warning ("power key: %s", e.message);
		}
	}

	/* ---- layout ---- */
	public override void size_allocate (int w, int h, int baseline) {
		base.size_allocate (w, h, baseline);
		if ((w > h) != landscape) {
			landscape = w > h;
			Idle.add (() => {
				arrange ();
				return Source.REMOVE;
			});
		}
	}

	/* Turned screen: the same order, left to right instead of top to bottom. */
	private void arrange () {
		var along = landscape ? Gtk.Orientation.HORIZONTAL : Gtk.Orientation.VERTICAL;
		var across = landscape ? Gtk.Orientation.VERTICAL : Gtk.Orientation.HORIZONTAL;
		page.orientation = along;
		tools.orientation = modes.orientation = controls.orientation = across;
		/* On its side the right thumb has the shutter, and the zoom on the edge of the picture right
		 * beside it. Modes go to the far side: a swipe over the picture changes them as well. */
		page.reorder_child_after (modes, landscape ? (Gtk.Widget) tools : stack);
		place_dials ();
		upright ();
		if (landscape)
			add_css_class ("landscape");
		else
			remove_css_class ("landscape");
		var wide = mode == VIDEO ? 16f / 9f : 4f / 3f;
		frame.ratio = landscape ? wide : 1 / wide;
		turn ();
	}

	private void place_dials () {
		foreach (var d in new Dial[] { zoom, bright }) {
			d.vertical = landscape;
			d.halign = landscape ? Gtk.Align.END : Gtk.Align.FILL;
			d.valign = landscape ? Gtk.Align.FILL : Gtk.Align.END;
			d.margin_bottom = d.margin_top = landscape ? 8 : 6;
			d.margin_end = d.margin_start = landscape ? 6 : 8;
		}
		show_dials ();
	}

	/* one ruler at a time under the thumb */
	private void show_dials () {
		zoom.visible = (mode != VIDEO || VIDEO_ZOOM) && !bright.open;
	}

	/* The screen did not turn with the phone (rotation is locked): the layout stays, the icons and
	 * numbers turn on the spot, as on other phones. */
	private void upright () {
		var o = sensor != null ? sensor.accelerometer_orientation : "normal";
		var a = forced >= 0 ? forced : landscape ? 0 : o == "left-up" ? -90 : o == "right-up" ? 90 : o == "bottom-up" ? 180 : 0;
		if (a == sideways)
			return;
		sideways = a;
		foreach (var t in turns)
			t.angle = a;
		zoom.turned = bright.turned = view.turned = a;
	}

	private void turn () {
		if (camera != null)
			camera.set_rotation (!landscape ? 1 : exif_orientation () == 3 ? 2 : 0);
	}

	/* The sensors are mounted a quarter turn off, the front one the other way round. */
	private int exif_orientation () {
		switch (sensor != null ? sensor.accelerometer_orientation : "normal") {
			case "right-up": return 1;
			case "left-up": return 3;
			case "bottom-up": return front ? 6 : 8;
			default: return front ? 8 : 6;
		}
	}

	private void select_mode (int m) {
		if (camera != null && camera.get_recorded () >= 0)
			m = mode;
		var pipeline = (m == VIDEO) != (mode == VIDEO);
		if (m != mode) {
			buzz ();
			say (ABOUT[m], 3);
		}
		mode = m;
		for (int i = 0; i < mode_buttons.length; i++)
			mode_buttons[i].active = i == m;
		if (pipeline)
			restart ();
	}

	/* photo and video use the sensor in different ways */
	private void restart () {
		stop ();
		if (!suspended)
			start ();
	}

	/* not while a film is being written: it is applied when the film ends */
	private void steady () {
		if (camera != null && camera.get_recorded () < 0)
			camera.set_steadiness (settings.steadiness);
	}

	private void show_timer () {
		int s = settings.seconds ();
		glyph (timer, s == 0 ? "ppp-timer-symbolic" : null, "%d с".printf (s));
		if (s > 0)
			timer.add_css_class ("on");
		else
			timer.remove_css_class ("on");
	}

	private void show_ev () {
		var e = view.ev;
		bright.value = e;
		glyph (ev_button, e == 0 ? "display-brightness-symbolic" : null, stops_text (e));
		if (e != 0)
			ev_button.add_css_class ("on");
		else
			ev_button.remove_css_class ("on");
	}

	/* a note at the top of the picture; with seconds it goes away by itself */
	private void say (string text, int seconds = 0) {
		if (hint_gone != 0)
			Source.remove (hint_gone);
		hint_gone = 0;
		if (hint.label != text)
			hint.label = text;
		hint.visible = text != "";
		if (seconds > 0 && text != "")
			hint_gone = Timeout.add_seconds (seconds, () => {
				hint_gone = 0;
				hint.visible = false;
				return Source.REMOVE;
			});
	}

	private void open_settings () {
		var group = new Adw.PreferencesGroup ();
		group.add (switch_row ("Сетка", "Правило третей", "grid"));
		group.add (switch_row ("Параметры съёмки", "Выдержка, ISO и фокус на экране", "details"));
		group.add (switch_row ("Сохранять RAW", "Исходная серия рядом со снимком, 100–200 МБ", "raw"));
		group.add (switch_row ("Снимать кнопками громкости", "Пока камера открыта, они не меняют громкость", "volume-keys"));
		/* chosen once, not between shots: it used to lie over the picture */
		var video_group = new Adw.PreferencesGroup ();
		var level = new Adw.ComboRow () { title = "Стабилизация видео", subtitle = "Чем сильнее, тем уже кадр", model = new Gtk.StringList ({ "Выключена", "Стандартная", "Максимальная" }), selected = settings.steadiness };
		level.notify["selected"].connect (() => {
			settings.steadiness = (int) level.selected;
			steady ();
		});
		video_group.add (level);
		var sensor_group = new Adw.PreferencesGroup ();
		var dark = new Adw.ButtonRow () { title = "Калибровка матрицы" };
		dark.activated.connect (() => calibrate.begin ());
		sensor_group.add (dark);
		var p = new Adw.PreferencesPage ();
		p.add (group);
		p.add (video_group);
		p.add (sensor_group);
		var d = new Adw.PreferencesDialog () { title = "Настройки", content_height = 560 };
		d.add (p);
		d.present (this);
	}

	private async void calibrate () {
		var ask = new Adw.AlertDialog ("Закройте объектив", "Положите телефон камерой на мягкую ткань или плотно накройте объектив. Камера снимет чёрный кадр и запомнит светящиеся пиксели.");
		ask.add_response ("cancel", "Отмена");
		ask.add_response ("go", "Начать");
		ask.default_response = "go";
		ask.set_response_appearance ("go", SUGGESTED);
		if ((yield ask.choose (this, null)) != "go" || camera == null || mode == VIDEO)
			return;
		long_text = "Калибровка: не открывайте объектив";
		camera.calibrate ((text, error, seconds, used) => toasts.add_toast (new Adw.Toast (error ?? text)));
	}

	private Adw.SwitchRow switch_row (string title, string subtitle, string property) {
		var r = new Adw.SwitchRow () { title = title, subtitle = subtitle };
		settings.bind_property (property, r, "active", BIDIRECTIONAL | SYNC_CREATE);
		return r;
	}

	/* ---- camera ---- */
	private void start () {
		if (camera != null)
			return;
		try {
			camera = new Ppp.Camera (front, mode == VIDEO);
			camera.set_quick (show_quick);
			camera.set_drafted (drafted);
		} catch (Error e) {
			fail (e.message);
			return;
		}
		view.attach (camera);
		show_dials ();
		camera.set_steadiness (settings.steadiness);
		if (mode == VIDEO)
			shutter.add_css_class ("video");
		else
			shutter.remove_css_class ("video");
		torch.sensitive = !front;
		arrange ();
		turn ();
		stack.visible_child_name = "view";
		shutter.sensitive = true;
		seen = 0;
		if (tick == 0)
			tick = view.add_tick_callback (() => {
				if (camera != null)
					advance ();
				return Source.CONTINUE;
			});
	}

	private void advance () {
		var s = camera.get_sequence ();
		if (s == seen)
			return;
		seen = s;
		/* together with a picture, never between two: that took a frame of the window and of the compositor just for the ring */
		var pending = Ppp.pending ();
		if (pending > 0 || busy.visible) {
			busy.visible = pending > 0;
			busy.queue_draw ();
		}
		view.frame ();
		var p = camera.get_progress ();
		if (p >= 0 || exposing)
			long_shot (p);
		if (s % 8 > 1)
			return;
		var rec = camera.get_recorded ();
		if (rec >= 0) {
			details.visible = true;
			details.label = "● %d:%02d".printf ((int) rec / 60, (int) rec % 60);
			var trouble = camera.get_trouble ();
			if (trouble != null) {
				toasts.add_toast (new Adw.Toast (trouble));
				film ();
			}
		}
		if (landscape)
			turn ();
		if (settings.details && rec < 0)
			details.label = camera.describe ();
		var f = camera.get_failure ();
		if (f != null) {
			stop ();
			fail (f);
		}
	}

	/* While a long shot is exposed: what to do and for how long, the ring on the shutter, a buzz at the end. */
	private void long_shot (double p) {
		var now = get_monotonic_time ();
		shutter_ring.queue_draw ();
		if (p < 0) {
			exposing = false;
			shutter.sensitive = true;
			say ("");
			buzz ();
			return;
		}
		if (!exposing)
			exposed_from = now;
		exposing = true;
		shutter.sensitive = false;
		/* the engine tells the share that is done; the rest follows from the pace so far */
		var t = (now - exposed_from) / 1e6;
		var left = p > 0.1 && t > 0.7 ? (int) Math.ceil (t * (1 - p) / p) : 0;
		var rest = left >= 60 ? " · ещё %d:%02d".printf (left / 60, left % 60) : left > 0 ? " · ещё %d с".printf (left) : "";
		if (long_text != "")
			say (long_text + rest);
	}

	private void stop () {
		cancel_countdown ();
		torch.active = false;
		zoom.close ();
		bright.close ();
		exposing = false;
		say ("");
		if (camera == null)
			return;
		if (camera.get_recorded () >= 0)
			film ();
		view.release ();
		camera = null;
		busy.visible = false;
	}

	private void fail (string text) {
		warning ("camera: %s", text);
		problem.description = text;
		stack.visible_child_name = "problem";
		shutter.sensitive = false;
	}

	private void light (bool on) {
		var f = FileStream.open (TORCH, "w");
		if (f == null || f.puts (on ? "1" : "0") < 0) {
			if (on)
				toasts.add_toast (new Adw.Toast ("Нет доступа к вспышке") { timeout = 2 });
			torch.active = false;
		}
	}

	/* ---- taking pictures ---- */
	private void cancel_countdown () {
		if (count_source != 0)
			Source.remove (count_source);
		count_source = 0;
		view.countdown = 0;
	}

	private void press () {
		if (camera == null || !shutter.sensitive)
			return;
		if (count_source != 0) {
			cancel_countdown ();
			return;
		}
		if (settings.seconds () == 0) {
			shoot ();
			return;
		}
		view.countdown = settings.seconds ();
		count_source = Timeout.add_seconds (1, () => {
			if (--view.countdown > 0)
				return Source.CONTINUE;
			count_source = 0;
			shoot ();
			return Source.REMOVE;
		});
	}

	private void shoot () {
		if (camera == null)
			return;
		if (mode == VIDEO) {
			film ();
			return;
		}
		if (Ppp.pending () >= 8) {
			toasts.add_toast (new Adw.Toast ("Очередь снимков полна, подождите немного") { timeout = 2 });
			return;
		}
		buzz ();
		var dir = Path.build_filename (Environment.get_user_special_dir (UserDirectory.PICTURES) ?? Environment.get_home_dir (), "Camera-PPP");
		DirUtils.create_with_parents (dir, 0755);
		var now = new DateTime.now_local ();
		var path = Path.build_filename (dir, "IMG_" + now.format ("%Y%m%d_%H%M%S") + "_%03d.jpg".printf (now.get_microsecond () / 1000));
		if (mode == PHOTO)
			view.blink ();
		long_text = HINTS[mode];
		/* a minute without a touch would dim the screen, and that closes the camera */
		var slow = mode != PHOTO;
		if (slow && slow_shots++ == 0)
			slow_awake = application.inhibit (this, Gtk.ApplicationInhibitFlags.IDLE, "Идёт съёмка");
		camera.shoot (path, exif_orientation (), (Ppp.Mode) (mode - PHOTO), settings.raw, (p, error, seconds, used) => {
			if (slow && --slow_shots == 0 && slow_awake != 0) {
				application.uninhibit (slow_awake);
				slow_awake = 0;
			}
			if (error != null)
				toasts.add_toast (new Adw.Toast (error));
			if (FileUtils.test (p, FileTest.EXISTS)) /* after a failure: the draft */
				show_last.begin (p);
			else if (p == last_path) { /* deleted in the gallery before it was ready, or broken off before there was one */
				last_path = null;
				last.sensitive = false;
				thumb.custom_image = null;
				find_last.begin ();
			}
		});
	}

	/* from here on there is something to open */
	private void drafted (string path) {
		last_path = path;
		last.sensitive = true;
	}

	private void film () {
		if (camera.get_recorded () >= 0) {
			shutter.remove_css_class ("recording");
			if (awake != 0)
				application.uninhibit (awake);
			awake = 0;
			modes.sensitive = flip.sensitive = true;
			camera.stop_recording ((p, error, seconds, frames) => {
				if (error != null)
					toasts.add_toast (new Adw.Toast (error));
				else
					video_done (p);
			});
			steady ();
			details.visible = settings.details;
			return;
		}
		var dir = Path.build_filename (Environment.get_user_special_dir (UserDirectory.VIDEOS) ?? Environment.get_home_dir (), "Camera-PPP");
		DirUtils.create_with_parents (dir, 0755);
		try {
			camera.record (Path.build_filename (dir, "VID_" + new DateTime.now_local ().format ("%Y%m%d_%H%M%S") + ".mp4"), exif_orientation ());
		} catch (Error e) {
			toasts.add_toast (new Adw.Toast (e.message));
			return;
		}
		buzz ();
		awake = application.inhibit (this, Gtk.ApplicationInhibitFlags.IDLE, "Идёт запись видео");
		shutter.add_css_class ("recording");
		modes.sensitive = flip.sensitive = false;
	}

	private void video_done (string path) {
		thumb.custom_image = null;
		thumb.icon_name = "camera-video-symbolic";
		last_path = path;
		last.sensitive = true;
	}

	/* a rough picture at once; the real one replaces it when it is ready */
	private void show_quick (Bytes rgb, int w, int h, int orientation) {
		var pix = new Gdk.Pixbuf.from_bytes (rgb, Gdk.Colorspace.RGB, false, 8, w, h, w * 3);
		var turned = pix.rotate_simple (orientation == 6 ? Gdk.PixbufRotation.CLOCKWISE : orientation == 8 ? Gdk.PixbufRotation.COUNTERCLOCKWISE : orientation == 3 ? Gdk.PixbufRotation.UPSIDEDOWN : Gdk.PixbufRotation.NONE);
		thumb.custom_image = Gdk.Texture.for_pixbuf (turned);
	}

	private async void show_last (string path) {
		if (last_path != null && Path.get_dirname (path) == Path.get_dirname (last_path) && path < last_path)
			return; /* a newer one was taken meanwhile */
		try {
			var stream = yield File.new_for_path (path).read_async ();
			var pix = yield new Gdk.Pixbuf.from_stream_at_scale_async (stream, 216, 216, true, null);
			thumb.custom_image = Gdk.Texture.for_pixbuf (pix.apply_embedded_orientation ());
			last_path = path;
			last.sensitive = true;
		} catch (Error e) {
			warning ("thumbnail: %s", e.message);
		}
	}

	private async void find_last () {
		var dir = File.new_build_filename (Environment.get_user_special_dir (UserDirectory.PICTURES) ?? Environment.get_home_dir (), "Camera-PPP");
		string? best = null;
		try {
			var list = yield dir.enumerate_children_async ("standard::name", FileQueryInfoFlags.NONE);
			for (var some = yield list.next_files_async (64); some != null; some = yield list.next_files_async (64))
				foreach (var i in some)
					if (i.get_name ().has_suffix (".jpg") && (best == null || i.get_name () > best))
						best = i.get_name ();
		} catch (Error e) {
			return; /* no photos yet */
		}
		if (best != null)
			show_last.begin (dir.get_child (best).get_path ());
	}

	private void draw_shutter (Gtk.DrawingArea a, Cairo.Context cr, int w, int h) {
		var r = double.min (w, h) / 2.0 - 3;
		cr.set_line_width (4);
		cr.set_source_rgba (1, 1, 1, shutter.sensitive ? 1 : 0.3);
		cr.arc (w / 2.0, h / 2.0, r, 0, 2 * Math.PI);
		cr.stroke ();
		var p = camera != null ? camera.get_progress () : -1;
		if (p < 0)
			return;
		cr.set_source_rgb (1, 0.85, 0.35);
		cr.arc (w / 2.0, h / 2.0, r, -Math.PI / 2, -Math.PI / 2 + 2 * Math.PI * p);
		cr.stroke ();
	}

	private void draw_busy (Gtk.DrawingArea a, Cairo.Context cr, int w, int h) {
		if (Ppp.pending () == 0)
			return;
		var t = (get_monotonic_time () % 1200000) / 1200000.0 * 2 * Math.PI;
		cr.set_line_width (3);
		cr.set_line_cap (ROUND);
		cr.set_source_rgb (1, 1, 1);
		cr.arc (w / 2.0, h / 2.0, double.min (w, h) / 2.0 - 2, t, t + 1.6);
		cr.stroke ();
	}
}
