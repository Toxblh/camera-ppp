[DBus (name = "net.hadess.SensorProxy")]
interface CameraPpp.SensorProxy : DBusProxy {
	public abstract string accelerometer_orientation { owned get; }
	public abstract async void claim_accelerometer () throws Error;
}

[DBus (name = "org.sigxcpu.Feedback")]
interface CameraPpp.Feedback : DBusProxy {
	public abstract async uint32 trigger_feedback (string app, string event, HashTable<string, Variant> hints, int timeout) throws Error;
}

public class CameraPpp.Window : Adw.ApplicationWindow {
	private const int VIDEO = 0;
	private const int PHOTO = 1;
	private const string TORCH = "/sys/class/leds/white:flash/brightness";
	private const string[] MODES = { "Видео", "Фото", "Ночь", "Штатив", "Звёзды" };
	private const string[] HINTS = { "", "Темно, держите ровно", "Держите телефон ровно", "Не трогайте телефон", "Минута на неподвижной опоре" };

	private Ppp.Camera? camera;
	private Settings settings = new Settings ();
	private Viewfinder view;
	private Gtk.AspectFrame frame;
	private Gtk.Box page;
	private Gtk.CenterBox tools;
	private Gtk.Box modes;
	private Gtk.ToggleButton[] mode_buttons = {};
	private Gtk.ToggleButton[] zoom_buttons = {};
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
	private Gtk.Box zooms;
	private Gtk.Box levels;
	private Gtk.ToggleButton[] level_buttons = {};
	private uint seen;
	private uint tick;
	private uint count_source;
	private bool landscape;
	private uint awake;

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
		view.zoomed.connect (show_zoom);
		view.broken.connect ((text) => {
			stop ();
			fail (text);
		});

		details = new Gtk.Label ("") { halign = CENTER, valign = START, margin_top = 10 };
		details.add_css_class ("details");
		settings.bind_property ("details", details, "visible", SYNC_CREATE);
		hint = new Gtk.Label ("") { halign = CENTER, valign = CENTER, visible = false };
		hint.add_css_class ("hint");
		zooms = new Gtk.Box (HORIZONTAL, 4) { halign = CENTER, valign = END, margin_bottom = 12 };
		zooms.add_css_class ("zooms");
		foreach (var z in new int[] { 1, 2, 4 }) {
			var b = new Gtk.ToggleButton.with_label (z.to_string ()) { valign = CENTER, tooltip_text = "Зум %d×".printf (z) };
			b.clicked.connect (() => view.set_zoom (z));
			zoom_buttons += b;
			zooms.append (b);
		}
		levels = new Gtk.Box (HORIZONTAL, 4) { halign = CENTER, valign = END, margin_bottom = 12, visible = false };
		levels.add_css_class ("zooms");
		levels.add_css_class ("levels");
		string[] names = { "Без стаб.", "Стандарт", "Максимум" };
		for (int i = 0; i < names.length; i++) {
			var n = i;
			var b = new Gtk.ToggleButton.with_label (names[i]) { valign = CENTER, tooltip_text = "Стабилизация" };
			b.clicked.connect (() => {
				settings.steadiness = n;
				show_levels ();
			});
			level_buttons += b;
			levels.append (b);
		}
		show_levels ();
		var layers = new Gtk.Overlay () { child = view };
		layers.add_overlay (levels);
		layers.add_overlay (details);
		layers.add_overlay (hint);
		layers.add_overlay (zooms);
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

		torch = new Gtk.ToggleButton () { icon_name = "ppp-flash-symbolic", tooltip_text = "Подсветка" };
		torch.toggled.connect (() => light (torch.active));
		var menu = new Gtk.Button.from_icon_name ("emblem-system-symbolic") { tooltip_text = "Настройки" };
		menu.clicked.connect (open_settings);
		timer = new Gtk.Button () { tooltip_text = "Таймер" };
		tools = new Gtk.CenterBox () { start_widget = torch, center_widget = timer, end_widget = menu };
		tools.add_css_class ("tools");

		modes = new Gtk.Box (HORIZONTAL, 4) { halign = CENTER, valign = CENTER };
		modes.add_css_class ("modes");
		for (int i = 0; i < MODES.length; i++) {
			var n = i;
			var b = new Gtk.ToggleButton.with_label (MODES[i]);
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
		last = new Gtk.Button () { child = thumb, halign = CENTER, valign = CENTER, sensitive = false, tooltip_text = "Открыть последний снимок" };
		last.add_css_class ("thumb");
		last.clicked.connect (() => {
			if (last_path != null)
				new Gtk.FileLauncher (File.new_for_path (last_path)).launch.begin (this, null);
		});
		busy = new Gtk.DrawingArea () { can_target = false };
		busy.set_draw_func (draw_busy);
		var last_box = new Gtk.Overlay () { child = last, halign = CENTER, valign = CENTER, width_request = 64, height_request = 64 };
		last_box.add_overlay (busy);

		timer.clicked.connect (() => settings.timer = (settings.timer + 1) % 3);
		settings.notify["timer"].connect (show_timer);
		show_timer ();
		flip = new Gtk.Button.from_icon_name ("camera-switch-symbolic") { halign = CENTER, valign = CENTER, width_request = 54, height_request = 54, tooltip_text = "Другая камера" };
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
		show_zoom (1);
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
			show_levels ();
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
		} catch (Error e) {
			message ("no orientation sensor: %s", e.message);
		}
	}

	private void buzz () {
		if (feedback != null)
			feedback.trigger_feedback.begin (application.application_id, "button-pressed", new HashTable<string, Variant> (str_hash, str_equal), -1);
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
		if (landscape)
			add_css_class ("landscape");
		else
			remove_css_class ("landscape");
		var wide = mode == VIDEO ? 16f / 9f : 4f / 3f;
		frame.ratio = landscape ? wide : 1 / wide;
		turn ();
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
		if (m != mode)
			buzz ();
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

	private void show_zoom (double z) {
		var active = z < 1.95 ? 0 : z < 3.95 ? 1 : 2;
		int[] steps = { 1, 2, 4 };
		for (int i = 0; i < 3; i++) {
			zoom_buttons[i].active = i == active;
			var whole = Math.fabs (z - Math.round (z)) < 0.05;
			zoom_buttons[i].label = i != active ? steps[i].to_string () : whole ? "%.0f×".printf (z) : "%.1f×".printf (z);
		}
	}

	private void show_levels () {
		for (int i = 0; i < level_buttons.length; i++)
			level_buttons[i].active = i == settings.steadiness;
		if (camera != null)
			camera.set_steadiness (settings.steadiness);
	}

	private void show_timer () {
		int s = settings.seconds ();
		if (s == 0)
			timer.icon_name = "ppp-timer-symbolic";
		else
			timer.label = "%d с".printf (s);
		if (s > 0)
			timer.add_css_class ("on");
		else
			timer.remove_css_class ("on");
	}

	private void open_settings () {
		var group = new Adw.PreferencesGroup ();
		group.add (switch_row ("Сетка", "Правило третей", "grid"));
		group.add (switch_row ("Параметры съёмки", "Выдержка, ISO и фокус на экране", "details"));
		group.add (switch_row ("Сохранять RAW", "Исходная серия рядом со снимком, 100–200 МБ", "raw"));
		var sensor_group = new Adw.PreferencesGroup ();
		var dark = new Adw.ButtonRow () { title = "Калибровка матрицы" };
		dark.activated.connect (() => calibrate.begin ());
		sensor_group.add (dark);
		var p = new Adw.PreferencesPage ();
		p.add (group);
		p.add (sensor_group);
		var d = new Adw.PreferencesDialog () { title = "Настройки", content_height = 420 };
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
		hint.label = "Калибровка";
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
		} catch (Error e) {
			fail (e.message);
			return;
		}
		view.attach (camera);
		zooms.visible = mode != VIDEO;
		levels.visible = mode == VIDEO;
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
		var pending = Ppp.pending ();
		if (pending > 0 || busy.visible) {
			busy.visible = pending > 0;
			busy.queue_draw ();
		}
		if (s == seen)
			return;
		seen = s;
		view.frame ();
		var p = camera.get_progress ();
		if (p >= 0 || !shutter.sensitive) {
			hint.visible = p >= 0 && hint.label != "";
			shutter.sensitive = p < 0;
			shutter_ring.queue_draw ();
		}
		if (s % 8 > 1)
			return;
		var rec = camera.get_recorded ();
		if (rec >= 0) {
			details.visible = true;
			details.label = "● %d:%02d".printf ((int) rec / 60, (int) rec % 60);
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

	private void stop () {
		cancel_countdown ();
		torch.active = false;
		if (camera == null)
			return;
		if (camera.get_recorded () >= 0)
			film ();
		view.release ();
		camera = null;
		busy.visible = false;
		hint.visible = false;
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
		hint.label = HINTS[mode];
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
			else
				show_last.begin (p);
		});
	}

	private void film () {
		if (camera.get_recorded () >= 0) {
			shutter.remove_css_class ("recording");
			if (awake != 0)
				application.uninhibit (awake);
			awake = 0;
			modes.sensitive = flip.sensitive = levels.sensitive = true;
			camera.stop_recording ((p, error, seconds, frames) => {
				if (error != null)
					toasts.add_toast (new Adw.Toast (error));
				else
					video_done (p);
			});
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
		modes.sensitive = flip.sensitive = levels.sensitive = false;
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
