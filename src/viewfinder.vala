/* The live picture with everything drawn on it: focus ring, brightness, grid, countdown.
 * Touches: tap focuses, tap twice jumps between 1x and 2x, press and hold keeps focus and
 * exposure on the spot, up and down after a tap is brightness, sideways changes the mode,
 * two fingers zoom. */
public class CameraPpp.Viewfinder : Adw.Bin {
	public signal void swiped (int direction);
	public signal void zoomed (double zoom, bool by_pinch);
	public signal void tapped_twice ();
	public signal void broken (string message);

	public unowned Ppp.Camera? camera;
	public Settings settings { get; construct; }
	public int countdown { get; set; }
	public double ev { get; private set; }
	public bool locked { get; private set; }   /* focus and exposure stay on the spot */
	public int turned { get; set; }            /* degrees for the countdown: phone on its side, screen not rotated */

	/* The engine holds a tapped spot for 15 s and then goes back to the middle. With
	 * ppp_camera_set_lock in camera.h (meson defines PPP_LOCK) the hold has no end. */
	private const double ENGINE_HOLD = 15;

	private Gtk.GLArea area;
	private Sheet glass;
	private double tap_x = -1;
	private double tap_y;
	private int64 tap_time;
	private int64 lock_time;
	private int64 last_tap;
	private double last_x;
	private double last_y;
	private bool held;
	private double ev_start;
	private bool ev_drag;
	private bool pinching;
	private double zoom = 1;
	private double zoom_start = 1;
	private int64 blink_until;

	public Viewfinder (Settings settings) {
		Object (settings: settings);
	}

	construct {
		add_css_class ("viewfinder");
		overflow = HIDDEN;
		area = new Gtk.GLArea () { hexpand = true, vexpand = true, auto_render = false, allowed_apis = Gdk.GLAPI.GLES };
		area.render.connect (render);
		area.unrealize.connect (release);
		glass = new Sheet () { can_target = false };
		glass.paint = draw;
		var layers = new Gtk.Overlay () { child = area };
		layers.add_overlay (glass);
		child = layers;

		var drag = new Gtk.GestureDrag ();
		drag.drag_begin.connect (() => {
			ev_start = ev;
			ev_drag = false;
			held = false;
		});
		drag.drag_update.connect ((dx, dy) => {
			if (pinching || tap_x < 0 || camera == null)
				return;
			if (!ev_drag && Math.fabs (dy) > 14 && Math.fabs (dy) > Math.fabs (dx) * 1.5)
				ev_drag = true;
			if (!ev_drag)
				return;
			tap_time = get_monotonic_time ();
			set_stops (ev_start - dy / 90);
		});
		drag.drag_end.connect ((dx, dy) => {
			if (pinching || ev_drag || held)
				return;
			double x, y;
			drag.get_start_point (out x, out y);
			if (Math.hypot (dx, dy) < 14) {
				var now = get_monotonic_time ();
				var twice = now - last_tap < 320000 && Math.hypot (x - last_x, y - last_y) < 44;
				last_tap = twice ? 0 : now;
				last_x = x;
				last_y = y;
				if (twice)
					tapped_twice ();
				else
					focus_at (x, y);
			} else if (Math.fabs (dx) > 50 && Math.fabs (dx) > Math.fabs (dy) * 1.5)
				swiped (dx < 0 ? 1 : -1);
		});
		add_controller (drag);

		var press = new Gtk.GestureLongPress ();
		press.pressed.connect ((x, y) => {
			if (pinching || ev_drag || camera == null)
				return;
			held = true;
			hold_at (x, y);
		});
		add_controller (press);

		var pinch = new Gtk.GestureZoom ();
		pinch.begin.connect (() => {
			pinching = true;
			zoom_start = zoom;
		});
		pinch.scale_changed.connect ((s) => set_zoom (zoom_start * s, true));
		pinch.end.connect (() => Timeout.add (150, () => {
			pinching = false;
			return Source.REMOVE;
		}));
		add_controller (pinch);

		settings.notify["grid"].connect (redraw);
		notify["countdown"].connect (redraw);
		notify["turned"].connect (redraw);
	}

	/* x and y in widget pixels */
	public void focus_at (double x, double y) {
		if (camera == null)
			return;
		let_go ();
		tap_x = x;
		tap_y = y;
		tap_time = get_monotonic_time ();
		set_stops (0);
		camera.focus_at (x / get_width (), y / get_height ());
		redraw ();
	}

	/* focus and exposure stay here until the next tap */
	public void hold_at (double x, double y) {
		if (camera == null)
			return;
		focus_at (x, y);
		lock_time = tap_time;
		locked = true;
#if PPP_LOCK
		camera.set_lock (true);
#endif
	}

	public void let_go () {
		if (!locked)
			return;
		locked = false;
#if PPP_LOCK
		if (camera != null)
			camera.set_lock (false);
#endif
		tap_time = get_monotonic_time () - 2000000; /* the ring fades out from here */
		redraw ();
	}

	public void set_stops (double stops) {
		stops = stops.clamp (-2, 2);
		if (camera != null)
			camera.set_brightness (stops);
		if (stops != ev)
			ev = stops;
		redraw ();
	}

	public void set_zoom (double z, bool by_pinch = false) {
		zoom = z.clamp (1, 8);
		if (camera != null)
			camera.set_zoom (zoom);
		zoomed (zoom, by_pinch);
	}

	public double get_zoom () {
		return zoom;
	}

	public void blink () {
		blink_until = get_monotonic_time () + 90000;
		redraw ();
		Timeout.add (100, () => {
			redraw ();
			return Source.REMOVE;
		});
	}

	private void redraw () {
		glass.visible = true;
		glass.queue_draw ();
	}

	public void frame () {
		area.queue_render ();
		var now = get_monotonic_time ();
		/* as large as the picture: out of the way when nothing is on it */
		glass.visible = tap_x >= 0 || settings.grid || countdown > 0 || now < blink_until;
		if (tap_x < 0)
			return;
#if !PPP_LOCK
		if (locked && now - lock_time > ENGINE_HOLD * 1e6)
			let_go ();
#endif
		/* a held spot is a still drawing: no need to paint it thirty times a second */
		if (!locked || now - tap_time < 3300000)
			glass.queue_draw ();
	}

	public void attach (Ppp.Camera c) {
		camera = c;
		c.set_zoom (zoom);
		locked = false;
		ev = 0;
		tap_x = -1;
		redraw ();
	}

	/* textures refer to camera buffers: drop them first */
	public void release () {
		if (camera != null && area.get_realized ()) {
			area.make_current ();
			if (area.get_error () == null)
				camera.release_gl ();
		}
		camera = null;
	}

	private bool render () {
		if (camera == null)
			return true;
		try {
			camera.render (area.get_width () * area.scale_factor, area.get_height () * area.scale_factor);
		} catch (Error e) {
			var text = e.message;
			Idle.add (() => {
				broken (text);
				return Source.REMOVE;
			});
		}
		return true;
	}

	private void draw (Gtk.DrawingArea a, Cairo.Context cr, int w, int h) {
		if (settings.grid) {
			cr.set_source_rgba (1, 1, 1, 0.35);
			cr.set_line_width (1);
			for (int i = 1; i < 3; i++) {
				cr.move_to (Math.round (w * i / 3.0) + 0.5, 0);
				cr.rel_line_to (0, h);
				cr.move_to (0, Math.round (h * i / 3.0) + 0.5);
				cr.rel_line_to (w, 0);
			}
			cr.stroke ();
		}
		if (countdown > 0) {
			var l = create_pango_layout (countdown.to_string ());
			l.set_font_description (Pango.FontDescription.from_string ("Sans 72"));
			int lw, lh;
			l.get_pixel_size (out lw, out lh);
			cr.set_source_rgba (1, 1, 1, 0.9);
			cr.save ();
			cr.translate (w / 2.0, h / 2.0);
			cr.rotate (turned * Math.PI / 180);
			cr.move_to (-lw / 2.0, -lh / 2.0);
			Pango.cairo_show_layout (cr, l);
			cr.restore ();
		}
		draw_focus (cr, w, h);
		if (get_monotonic_time () < blink_until) {
			cr.set_source_rgba (0, 0, 0, 0.8);
			cr.paint ();
		}
	}

	private void draw_focus (Cairo.Context cr, int w, int h) {
		if (camera == null || tap_x < 0)
			return;
		var age = (get_monotonic_time () - tap_time) / 1e6;
		var state = camera.get_focus ();
		if (age > 3 && state != SEEKING && !locked) {
			tap_x = -1;
			return;
		}
		var alpha = (3 - age).clamp (0.3, 1);
		var r = 32 + 14 * Math.fmax (0, 1 - age * 5);
		if (state == FAILED)
			cr.set_source_rgba (1, 0.45, 0.4, locked ? 1 : alpha);
		else if (locked)
			cr.set_source_rgb (1, 0.85, 0.35);
		else
			cr.set_source_rgba (1, 1, 1, alpha);
		cr.set_line_width (state == SEEKING ? 1.5 : 2.5);
		if (locked) {
			/* held: a yellow frame with corners instead of the ring, and it does not fade */
			cr.new_sub_path ();
			cr.arc (tap_x + r - 10, tap_y - r + 10, 10, -Math.PI / 2, 0);
			cr.arc (tap_x + r - 10, tap_y + r - 10, 10, 0, Math.PI / 2);
			cr.arc (tap_x - r + 10, tap_y + r - 10, 10, Math.PI / 2, Math.PI);
			cr.arc (tap_x - r + 10, tap_y - r + 10, 10, Math.PI, 1.5 * Math.PI);
			cr.close_path ();
		} else
			cr.arc (tap_x, tap_y, r, 0, 2 * Math.PI);
		cr.stroke ();
		if (locked && age > 3 && ev == 0)
			return;
		if (locked)
			alpha = 1;

		/* brightness: a sun on a rail, on the side with more room */
		var x = tap_x < w - 80 ? tap_x + 58 : tap_x - 58;
		var y0 = tap_y.clamp (76, h - 76);
		var sun = y0 - ev * 30;
		cr.set_source_rgba (1, 0.85, 0.35, alpha);
		cr.set_line_width (1.5);
		cr.move_to (x, y0 - 64);
		cr.line_to (x, Math.fmax (y0 - 64, sun - 14));
		cr.move_to (x, Math.fmin (y0 + 64, sun + 14));
		cr.line_to (x, y0 + 64);
		cr.stroke ();
		cr.arc (x, sun, 4.5, 0, 2 * Math.PI);
		cr.fill ();
		for (int i = 0; i < 8; i++) {
			var t = i * Math.PI / 4;
			cr.move_to (x + 7 * Math.cos (t), sun + 7 * Math.sin (t));
			cr.line_to (x + 10 * Math.cos (t), sun + 10 * Math.sin (t));
		}
		cr.stroke ();
	}
}
